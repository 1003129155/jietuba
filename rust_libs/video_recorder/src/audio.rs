//! 录像的声音：系统声音和麦克风各由 `source` 在自己的线程里取包、`sound_mixer` 接成连续的声音、合成一路并扣掉暂停，这里写进录像。
mod source;

use std::{ptr, thread, time::{Duration, Instant}};
use windows::Win32::Media::MediaFoundation::{IMFMediaBuffer, IMFSample, MFCreateMemoryBuffer, MFCreateSample};

use crate::{diagnostic::diagnostic, error::{Failure, Result}, options::Options, writer::Writer};
pub use sound_mixer::AUDIO_RATE;
pub use source::{microphones, probe};
use source::{ticks_now, Input, Source};
use sound_mixer::Track;

const TICKS_PER_SECOND: i64 = 10_000_000;
/// 写到多久以前为止；更晚到的声音会丢。
const WRITE_DELAY: Duration = Duration::from_millis(250);
/// 停止后最多等这么久，收齐停止时刻之前的声音。
const FINISH_WAIT: Duration = Duration::from_millis(300);
/// 等待期间这么久没有新的包，就当作没有声音在播放。
const FINISH_IDLE: Duration = Duration::from_millis(60);
/// 多久报一次麦克风的音量。
const REPORT: Duration = Duration::from_millis(100);

fn checked<T>(value: windows::core::Result<T>, context: &str) -> Result<T> {
    value.map_err(|error| Failure::new("audio", format!("{context}: {error}")))
}

fn frames_in(duration: Duration) -> i64 { (duration.as_secs_f64() * f64::from(AUDIO_RATE)) as i64 }

struct LockedBuffer<'a>(&'a IMFMediaBuffer);

impl Drop for LockedBuffer<'_> {
    fn drop(&mut self) { unsafe { let _ = self.0.Unlock(); } }
}

pub(crate) fn audio_sample(pcm: &[i16], timestamp: i64, duration: i64) -> Result<IMFSample> {
    unsafe {
        let bytes = std::mem::size_of_val(pcm) as u32;
        let buffer = checked(MFCreateMemoryBuffer(bytes), "Audio buffer allocation")?;
        let mut destination = ptr::null_mut();
        checked(buffer.Lock(&mut destination, None, None), "Audio buffer Lock")?;
        let locked = LockedBuffer(&buffer);
        if destination.is_null() {
            return Err(Failure::new("audio", "Audio buffer Lock returned a null pointer"));
        }
        ptr::copy_nonoverlapping(pcm.as_ptr().cast::<u8>(), destination, bytes as usize);
        drop(locked);
        checked(buffer.SetCurrentLength(bytes), "Audio buffer length")?;
        let sample = checked(MFCreateSample(), "Audio sample")?;
        checked(sample.AddBuffer(&buffer), "Audio sample buffer")?;
        checked(sample.SetSampleTime(timestamp), "Audio time")?;
        checked(sample.SetSampleDuration(duration), "Audio duration")?;
        Ok(sample)
    }
}

/// 麦克风给界面看的状态。
struct Meter { source: usize, level: f32, lost: Duration, seen: Instant, reported: Instant }

pub struct AudioCapture {
    /// 与 `gains` 和 `track.lanes` 一一对应
    sources: Vec<Source>,
    gains: Vec<f32>,
    track: Track,
    meter: Option<Meter>,
    paused: bool,
    origin: Instant,
    origin_ticks: i64,
    max_queued_bytes: u64,
}

impl AudioCapture {
    /// 打不开麦克风或播放设备时报错；打开之后设备再断开，由取包线程自己重连。
    pub fn new(options: &Options) -> Result<Self> {
        let mut inputs = Vec::new();
        if options.audio { inputs.push((Input::System, options.audio_gain)); }
        if let Some(microphone) = &options.microphone { inputs.push((Input::Microphone(microphone.clone()), options.microphone_gain)); }
        let (now, gains) = (Instant::now(), inputs.iter().map(|input| input.1).collect::<Vec<_>>());
        let meter = options.microphone.as_ref().map(|_| Meter { source: inputs.len() - 1, level: 0.0, lost: Duration::ZERO, seen: now, reported: now });
        let sources = inputs.into_iter().map(|(input, _)| Source::open(input)).collect::<Result<Vec<_>>>()?;
        Ok(Self { sources, track: Track::new(&gains), gains, meter, paused: false, origin: now, origin_ticks: 0, max_queued_bytes: 0 })
    }

    /// 从 `now` 开始算第 0 个采样；换一种方式从头再录时可以再次调用。
    pub fn start(&mut self, now: Instant) {
        self.track = Track::new(&self.gains);
        self.paused = false;
        self.origin = now;
        self.origin_ticks = ticks_now() - (now.elapsed().as_nanos() / 100) as i64;
        if let Some(meter) = &mut self.meter { (meter.lost, meter.seen) = (Duration::ZERO, now); }
    }

    fn frame_at(&self, at: Instant) -> i64 { frames_in(at.saturating_duration_since(self.origin)) }

    pub fn pause(&mut self, now: Instant) { self.paused = true; let at = self.frame_at(now); self.track.pause(at); }
    pub fn resume(&mut self, now: Instant) { self.paused = false; let at = self.frame_at(now); self.track.resume(at); }

    /// 把第 `index` 路已经到的包放上时间线，返回有没有新的包。
    fn receive(&mut self, index: usize) -> bool {
        let position = |ticks: i64| (ticks - self.origin_ticks) as f64 * f64::from(AUDIO_RATE) / TICKS_PER_SECOND as f64;
        let timeline = &mut self.track.lanes[index].timeline;
        let mut meter = self.meter.as_mut().filter(|meter| meter.source == index);
        let mut any = false;
        for packet in self.sources[index].packets() {
            if let Some(meter) = &mut meter { meter.level = packet.pcm.iter().fold(meter.level, |level, frame| level.max(frame[0].abs())); }
            timeline.place(&packet.pcm, packet.begin.map(position), position(packet.arrived), packet.break_before);
            any = true;
        }
        any
    }

    /// 到了该报的时候，返回麦克风的音量、是否接着、断开期间共有多久没录到。
    pub fn microphone(&mut self, now: Instant) -> Option<(f32, bool, Duration)> {
        let meter = self.meter.as_mut()?;
        let connected = self.sources[meter.source].connected();
        if !connected && !self.paused { meter.lost += now.saturating_duration_since(meter.seen); }
        meter.seen = now;
        if now.saturating_duration_since(meter.reported) < REPORT { return None; }
        meter.reported = now;
        let gain = self.gains[meter.source];
        // 暂停时不录，图标也不该随声音起伏。
        let level = std::mem::take(&mut meter.level) * if self.paused { 0.0 } else { gain };
        Some((level.min(1.0), connected, meter.lost))
    }

    fn write_to(&mut self, writer: &Writer, until: i64) -> Result<()> {
        let ticks = |frame: i64| (i128::from(frame) * i128::from(TICKS_PER_SECOND) / i128::from(AUDIO_RATE)) as i64;
        while let Some((pcm, begin)) = self.track.next(until) {
            let (start, end) = (ticks(begin), ticks(begin + pcm.len() as i64 / 2));
            self.max_queued_bytes = self.max_queued_bytes.max(writer.write_audio(&audio_sample(pcm, start, end - start)?)?);
        }
        Ok(())
    }

    pub fn write(&mut self, writer: &Writer, now: Instant) -> Result<()> {
        if self.sources.is_empty() { return Ok(()); }
        for index in 0..self.sources.len() { self.receive(index); }
        self.write_to(writer, self.frame_at(now) - frames_in(WRITE_DELAY))
    }

    /// 写完 `end` 之前的全部声音。
    pub fn finish(&mut self, writer: &Writer, end: Instant) -> Result<()> {
        if self.sources.is_empty() { return Ok(()); }
        let end = self.frame_at(end);
        self.collect(end);
        self.write_to(writer, end)?;
        self.log();
        Ok(())
    }

    fn collect(&mut self, end: i64) {
        let needed = self.track.needed(end);
        let started = Instant::now();
        let mut heard = vec![started; self.sources.len()];
        loop {
            let mut complete = true;
            for (index, heard) in heard.iter_mut().enumerate() {
                if self.receive(index) { *heard = Instant::now(); }
                complete &= self.track.lanes[index].timeline.end() >= needed || heard.elapsed() >= FINISH_IDLE;
            }
            if complete || started.elapsed() >= FINISH_WAIT { return; }
            thread::sleep(Duration::from_millis(5));
        }
    }

    fn log(&self) {
        for (source, lane) in self.sources.iter().zip(&self.track.lanes) {
            let counts = &lane.timeline.counts;
            diagnostic("audio_stopped", &format!(
                "\"source\":\"{}\",\"rate\":{AUDIO_RATE},\"gain\":{},\"submitted_frames\":{},\"packets\":{},\"dropped_packets\":{},\"missing_frames_filled_silence\":{},\"overwritten_frames\":{},\"late_frames_discarded\":{},\"realigned\":{},\"clock_corrections\":{},\"max_audio_writer_queued_bytes\":{}",
                source.name(), lane.gain, self.track.written, counts.packets, source.dropped(), counts.silence, counts.overwritten,
                counts.late, counts.realigned, counts.corrections, self.max_queued_bytes));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_disabled_track_opens_no_device() {
        let mut audio = AudioCapture::new(&Options { audio: false, ..Options::default() }).unwrap();
        assert!(audio.sources.is_empty() && audio.microphone(Instant::now()).is_none());
    }
}
