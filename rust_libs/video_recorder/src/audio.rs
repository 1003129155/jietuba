//! 录像的声音：系统声音和麦克风各由 `source` 在自己的线程里取包、`timeline` 接成连续的声音，这里合成一路、扣掉暂停并写进录像。
mod source;
mod timeline;

use std::{collections::VecDeque, ptr, thread, time::{Duration, Instant}};
use windows::Win32::Media::MediaFoundation::{IMFMediaBuffer, IMFSample, MFCreateMemoryBuffer, MFCreateSample};

use crate::{diagnostic::diagnostic, error::{Failure, Result}, options::Options, writer::Writer};
pub use source::{microphones, probe};
use source::{ticks_now, Input, Source};
use timeline::{Frame, Timeline};

pub const AUDIO_RATE: u32 = 48_000;
const CHUNK_FRAMES: i64 = 960;
const TICKS_PER_SECOND: i64 = 10_000_000;
/// 写到多久以前为止；更晚到的声音会丢。
const WRITE_DELAY: Duration = Duration::from_millis(250);
/// 停止后最多等这么久，收齐停止时刻之前的声音。
const FINISH_WAIT: Duration = Duration::from_millis(300);
/// 等待期间这么久没有新的包，就当作没有声音在播放。
const FINISH_IDLE: Duration = Duration::from_millis(60);
/// 多久报一次麦克风的音量。
const REPORT: Duration = Duration::from_millis(100);
/// 合成后超过它的部分逐渐压平。
const KNEE: f32 = 0.9;

fn checked<T>(value: windows::core::Result<T>, context: &str) -> Result<T> {
    value.map_err(|error| Failure::new("audio", format!("{context}: {error}")))
}

fn pcm16(value: f32) -> i16 { (value.clamp(-1.0, 32_767.0 / 32_768.0) * 32_768.0).round() as i16 }

/// 0.9 以内不变，以上越来越平，永远到不了满刻度。
fn soften(value: f32) -> f32 {
    let over = value.abs() - KNEE;
    if over <= 0.0 { value } else { value.signum() * (KNEE + (1.0 - KNEE) * (over / (1.0 - KNEE)).tanh()) }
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

struct Lane { timeline: Timeline, gain: f32 }

/// 时间线照实际时间走，暂停期间设备也不停；暂停的区间在写出时跳过。
struct Track {
    lanes: Vec<Lane>,
    pauses: VecDeque<(i64, Option<i64>)>,
    cursor: i64,
    written: i64,
    mixed: Vec<Frame>,
    chunk: Vec<i16>,
}

impl Track {
    fn new(gains: &[f32]) -> Self {
        Self { lanes: gains.iter().map(|&gain| Lane { timeline: Timeline::new(), gain }).collect(), pauses: VecDeque::new(), cursor: 0,
            written: 0, mixed: Vec::with_capacity(CHUNK_FRAMES as usize), chunk: Vec::with_capacity(CHUNK_FRAMES as usize * 2) }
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
        while self.cursor < until {
            let cursor = self.cursor;
            let mut limit = until;
            if let Some(&(from, to)) = self.pauses.front() {
                if cursor >= from {
                    let end = to.unwrap_or(until);
                    let count = end.min(until) - cursor;
                    for lane in &mut self.lanes { lane.timeline.skip(count); }
                    self.cursor += count;
                    if to.is_some_and(|to| to <= until) { self.pauses.pop_front(); }
                    continue;
                }
                limit = limit.min(from);
            }
            let count = (limit - cursor).min(CHUNK_FRAMES);
            self.mix(count);
            let ticks = |frame: i64| (i128::from(frame) * i128::from(TICKS_PER_SECOND) / i128::from(AUDIO_RATE)) as i64;
            let start = ticks(self.written);
            self.written += count;
            sink(&self.chunk, start, ticks(self.written) - start)?;
        }
        Ok(())
    }

    /// 取出各路接下来的 `count` 个采样，合成到 `chunk`。
    fn mix(&mut self, count: i64) {
        self.mixed.clear();
        self.mixed.resize(count as usize, [0.0; 2]);
        for lane in &mut self.lanes {
            let (mut mixed, gain) = (self.mixed.iter_mut(), lane.gain);
            lane.timeline.take(count, |[left, right]| if let Some(sum) = mixed.next() {
                sum[0] += left * gain;
                sum[1] += right * gain;
            });
        }
        // 只有一路又没放大时不会超过满刻度，原样写入。
        let shape = if self.lanes.len() > 1 || self.lanes.iter().any(|lane| lane.gain > 1.0) { soften } else { |value| value };
        self.chunk.clear();
        self.chunk.extend(self.mixed.iter().flatten().map(|&value| pcm16(shape(value))));
        self.cursor += count;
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
        let max_queued = &mut self.max_queued_bytes;
        self.track.write_until(until, &mut |pcm, start, duration| {
            *max_queued = (*max_queued).max(writer.write_audio(&audio_sample(pcm, start, duration)?)?);
            Ok(())
        })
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
    use timeline::Break;

    /// 第 n 个采样的值就是 n，写到 `seconds` 秒为止。
    fn numbered(track: &mut Track, seconds: i64) {
        for start in (0..seconds * 48_000).step_by(480) {
            let pcm: Vec<Frame> = (start..start + 480).map(|at| [((at % 30_000) as f32) / 32_768.0; 2]).collect();
            track.lanes[0].timeline.place(&pcm, Some(start as f64), start as f64, Break::None);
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
        let mut track = Track::new(&[1.0]);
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
        let mut track = Track::new(&[1.0]);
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
        let mut audio = AudioCapture::new(&Options { audio: false, ..Options::default() }).unwrap();
        assert!(audio.sources.is_empty() && audio.microphone(Instant::now()).is_none());
    }

    /// 两路各放一个固定的值，返回合成后的左声道。
    fn mixed(first: (f32, f32), second: (f32, f32)) -> Vec<i64> {
        let mut track = Track::new(&[first.1, second.1]);
        for (lane, value) in track.lanes.iter_mut().zip([first.0, second.0]) { lane.timeline.place(&[[value; 2]; 480], Some(0.0), 0.0, Break::None); }
        let mut output = Vec::new();
        collect(&mut track, 480, &mut output);
        left(&output)
    }

    #[test]
    fn both_sounds_are_added_with_their_own_volume() {
        assert_eq!(mixed((0.25, 1.0), (0.125, 2.0)), vec![16_384; 480]);
        assert_eq!(mixed((0.25, 0.0), (0.5, 0.5)), vec![8_192; 480]);
    }

    #[test]
    fn two_sounds_at_full_volume_do_not_clip() {
        // 0.9 + 0.1 * tanh(1.1 / 0.1) 约等于 1，但波形各点仍有区别，不会削平成一条直线。
        assert!(mixed((1.0, 1.0), (1.0, 1.0)).iter().all(|&value| value >= 32_700));
        // 32768 * (0.9 + 0.1 * tanh(1)) = 31986.8；不压平时是满刻度。
        assert!(mixed((0.5, 1.0), (0.5, 1.0)).iter().all(|value| (31_986..=31_987).contains(value)));
        let peaks = [0.89, 0.95, 1.0, 1.1, 1.2].map(soften);
        assert_eq!(peaks[0], 0.89);
        assert!(peaks.windows(2).all(|pair| pair[1] > pair[0]) && peaks[4] < 1.0, "{peaks:?}");
        assert_eq!(soften(-1.0), -soften(1.0));
    }

    #[test]
    fn a_sound_that_has_not_arrived_does_not_shift_the_other() {
        let mut track = Track::new(&[1.0, 1.0]);
        numbered(&mut track, 1);
        // 第二路从第 1000 个采样才开始有声音，中间还隔着一次暂停。
        track.lanes[1].timeline.place(&vec![[0.25; 2]; 4_000], Some(1_000.0), 1_000.0, Break::Reopened);
        track.pause(2_000);
        track.resume(3_000);
        let mut output = Vec::new();
        collect(&mut track, 6_000, &mut output);
        let expected: Vec<i64> = (0..2_000).chain(3_000..6_000).map(|at| at + if (1_000..5_000).contains(&at) { 8_192 } else { 0 }).collect();
        assert_eq!(left(&output), expected);
    }
}
