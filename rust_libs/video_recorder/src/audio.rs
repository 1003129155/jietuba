//! 系统声音：`source` 在自己的线程里取包，`timeline` 接成连续的声音，这里扣掉暂停并写进录像。
mod source;
mod timeline;

use std::{collections::VecDeque, ptr, thread, time::{Duration, Instant}};
use windows::Win32::Media::MediaFoundation::{IMFMediaBuffer, IMFSample, MFCreateMemoryBuffer, MFCreateSample};

use crate::{diagnostic::diagnostic, error::{Failure, Result}, writer::Writer};
use source::{ticks_now, Source};
use timeline::Timeline;

pub const AUDIO_RATE: u32 = 48_000;
const CHUNK_FRAMES: i64 = 960;
const TICKS_PER_SECOND: i64 = 10_000_000;
/// 写到多久以前为止；更晚到的声音会丢。
const WRITE_DELAY: Duration = Duration::from_millis(250);
/// 停止后最多等这么久，收齐停止时刻之前的声音。
const FINISH_WAIT: Duration = Duration::from_millis(300);
/// 等待期间这么久没有新的包，就当作没有声音在播放。
const FINISH_IDLE: Duration = Duration::from_millis(60);

fn checked<T>(value: windows::core::Result<T>, context: &str) -> Result<T> {
    value.map_err(|error| Failure::new("audio", format!("{context}: {error}")))
}

fn pcm16(value: f32) -> i16 { (value.clamp(-1.0, 32_767.0 / 32_768.0) * 32_768.0).round() as i16 }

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

/// 时间线照实际时间走，暂停期间设备也不停；暂停的区间在写出时跳过。
struct Track {
    timeline: Timeline,
    pauses: VecDeque<(i64, Option<i64>)>,
    written: i64,
    chunk: Vec<i16>,
}

impl Track {
    fn new() -> Self {
        Self { timeline: Timeline::new(), pauses: VecDeque::new(), written: 0, chunk: Vec::with_capacity(CHUNK_FRAMES as usize * 2) }
    }

    fn pause(&mut self, at: i64) { self.pauses.push_back((at, None)); }

    fn resume(&mut self, at: i64) {
        if let Some(pause) = self.pauses.back_mut() { pause.1 = Some(at); }
    }

    /// 停止时要等到哪里：暂停中停止，只需要暂停之前的声音。
    fn needed(&self, end: i64) -> i64 {
        self.pauses.back().map_or(end, |&(from, to)| if to.is_none() { from.min(end) } else { end })
    }

    /// 把 `until` 之前还没写的声音交给 `sink`，参数是采样、起点和时长（100 ns）。
    fn write_until(&mut self, until: i64, sink: &mut impl FnMut(&[i16], i64, i64) -> Result<()>) -> Result<()> {
        while self.timeline.cursor() < until {
            let cursor = self.timeline.cursor();
            let mut limit = until;
            if let Some(&(from, to)) = self.pauses.front() {
                if cursor >= from {
                    let end = to.unwrap_or(until);
                    self.timeline.skip(end.min(until) - cursor);
                    if to.is_some_and(|to| to <= until) { self.pauses.pop_front(); }
                    continue;
                }
                limit = limit.min(from);
            }
            let count = (limit - cursor).min(CHUNK_FRAMES);
            self.chunk.clear();
            self.timeline.take(count, |[left, right]| self.chunk.extend([pcm16(left), pcm16(right)]));
            let ticks = |frame: i64| (i128::from(frame) * i128::from(TICKS_PER_SECOND) / i128::from(AUDIO_RATE)) as i64;
            let start = ticks(self.written);
            self.written += count;
            sink(&self.chunk, start, ticks(self.written) - start)?;
        }
        Ok(())
    }
}

pub struct AudioCapture {
    source: Option<Source>,
    track: Track,
    origin: Instant,
    origin_ticks: i64,
    max_queued_bytes: u64,
}

impl AudioCapture {
    /// 打不开播放设备时报错；打开之后设备再断开，由取包线程自己重连。
    pub fn new(enabled: bool) -> Result<Self> {
        Ok(Self { source: if enabled { Some(Source::open()?) } else { None }, track: Track::new(),
            origin: Instant::now(), origin_ticks: 0, max_queued_bytes: 0 })
    }

    /// 从 `now` 开始算第 0 个采样；换一种方式从头再录时可以再次调用。
    pub fn start(&mut self, now: Instant) {
        self.track = Track::new();
        self.origin = now;
        self.origin_ticks = ticks_now() - (now.elapsed().as_nanos() / 100) as i64;
    }

    fn frame_at(&self, at: Instant) -> i64 { frames_in(at.saturating_duration_since(self.origin)) }

    pub fn pause(&mut self, now: Instant) { let at = self.frame_at(now); self.track.pause(at); }
    pub fn resume(&mut self, now: Instant) { let at = self.frame_at(now); self.track.resume(at); }

    /// 把已经到的包放上时间线，返回有没有新的包。
    fn receive(&mut self) -> bool {
        let Some(source) = &self.source else { return false };
        let position = |ticks: i64| (ticks - self.origin_ticks) as f64 * f64::from(AUDIO_RATE) / TICKS_PER_SECOND as f64;
        let mut any = false;
        for packet in source.packets() {
            self.track.timeline.place(&packet.pcm, packet.begin.map(position), position(packet.arrived), packet.break_before);
            any = true;
        }
        any
    }

    fn write_to(&mut self, writer: &Writer, until: i64) -> Result<()> {
        let max_queued = &mut self.max_queued_bytes;
        self.track.write_until(until, &mut |pcm, start, duration| {
            *max_queued = (*max_queued).max(writer.write_audio(&audio_sample(pcm, start, duration)?)?);
            Ok(())
        })
    }

    pub fn write(&mut self, writer: &Writer, now: Instant) -> Result<()> {
        if self.source.is_none() { return Ok(()); }
        self.receive();
        self.write_to(writer, self.frame_at(now) - frames_in(WRITE_DELAY))
    }

    /// 写完 `end` 之前的全部声音。
    pub fn finish(&mut self, writer: &Writer, end: Instant) -> Result<()> {
        if self.source.is_none() { return Ok(()); }
        let end = self.frame_at(end);
        self.collect(end);
        self.write_to(writer, end)?;
        self.log();
        Ok(())
    }

    fn collect(&mut self, end: i64) {
        let needed = self.track.needed(end);
        let started = Instant::now();
        let mut heard = started;
        loop {
            if self.receive() { heard = Instant::now(); }
            if self.track.timeline.end() >= needed || started.elapsed() >= FINISH_WAIT || heard.elapsed() >= FINISH_IDLE { return; }
            thread::sleep(Duration::from_millis(5));
        }
    }

    fn log(&self) {
        let counts = &self.track.timeline.counts;
        diagnostic("audio_stopped", &format!(
            "\"source\":\"system\",\"rate\":{AUDIO_RATE},\"submitted_frames\":{},\"packets\":{},\"dropped_packets\":{},\"missing_frames_filled_silence\":{},\"overwritten_frames\":{},\"late_frames_discarded\":{},\"realigned\":{},\"clock_corrections\":{},\"max_audio_writer_queued_bytes\":{}",
            self.track.written, counts.packets, self.source.as_ref().map_or(0, Source::dropped), counts.silence, counts.overwritten,
            counts.late, counts.realigned, counts.corrections, self.max_queued_bytes));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use timeline::{Break, Frame};

    /// 第 n 个采样的值就是 n，写到 `seconds` 秒为止。
    fn numbered(track: &mut Track, seconds: i64) {
        for start in (0..seconds * 48_000).step_by(480) {
            let pcm: Vec<Frame> = (start..start + 480).map(|at| [((at % 30_000) as f32) / 32_768.0; 2]).collect();
            track.timeline.place(&pcm, Some(start as f64), start as f64, Break::None);
        }
    }

    fn collect(track: &mut Track, until: i64, output: &mut Vec<i16>) {
        track.write_until(until, &mut |pcm, start, duration| {
            assert_eq!(start, (output.len() as i64 / 2) * 10_000_000 / 48_000, "timestamps must follow what was written");
            assert!(duration > 0 && pcm.len() <= 1920);
            output.extend(pcm);
            Ok(())
        }).unwrap();
    }

    fn left(output: &[i16]) -> Vec<i64> { output.chunks(2).map(|frame| i64::from(frame[0])).collect() }

    #[test]
    fn pauses_are_cut_out_at_the_exact_sample() {
        let mut track = Track::new();
        numbered(&mut track, 1);
        track.pause(1_001);
        let mut output = Vec::new();
        // 暂停期间照常写，写到暂停那一刻为止。
        collect(&mut track, 700, &mut output);
        collect(&mut track, 9_000, &mut output);
        track.resume(10_003);
        track.pause(12_000);
        track.resume(12_100);
        collect(&mut track, 20_000, &mut output);
        let expected: Vec<i64> = (0..1_001).chain(10_003..12_000).chain(12_100..20_000).collect();
        assert_eq!(left(&output), expected);
    }

    #[test]
    fn stopping_while_paused_keeps_everything_up_to_the_pause() {
        let mut track = Track::new();
        numbered(&mut track, 1);
        track.pause(5_000);
        assert_eq!(track.needed(40_000), 5_000);
        let mut output = Vec::new();
        collect(&mut track, 40_000, &mut output);
        assert_eq!(left(&output), (0..5_000).collect::<Vec<_>>());
        track.resume(41_000);
        assert_eq!(track.needed(42_000), 42_000);
    }

    #[test]
    fn samples_beyond_full_scale_are_clipped() {
        assert_eq!([pcm16(2.0), pcm16(1.0), pcm16(-1.0), pcm16(-2.0), pcm16(0.5)], [i16::MAX, i16::MAX, i16::MIN, i16::MIN, 16_384]);
    }

    #[test]
    fn a_disabled_track_opens_no_device() {
        let audio = AudioCapture::new(false).unwrap();
        assert!(audio.source.is_none());
    }
}
