//! 把录像里的几路声音各自接成连续的（`timeline`），再合成一路、扣掉暂停；录完之后改变它的速度（`tempo`）。
pub mod tempo;
mod timeline;

use std::collections::VecDeque;
pub use timeline::{Break, Counts, Frame, Timeline};

pub const AUDIO_RATE: u32 = 48_000;
/// 每次最多合成这么多采样。
pub const CHUNK_FRAMES: i64 = 960;
/// 合成后超过它的部分逐渐压平。
const KNEE: f32 = 0.9;

fn pcm16(value: f32) -> i16 { (value.clamp(-1.0, 32_767.0 / 32_768.0) * 32_768.0).round() as i16 }

/// 0.9 以内不变，以上越来越平，永远到不了满刻度。
fn soften(value: f32) -> f32 {
    let over = value.abs() - KNEE;
    if over <= 0.0 { value } else { value.signum() * (KNEE + (1.0 - KNEE) * (over / (1.0 - KNEE)).tanh()) }
}

/// 一路声音，`gain` 为 1 时音量不变。
pub struct Lane { pub timeline: Timeline, pub gain: f32 }

/// 时间线照实际时间走，暂停期间设备也不停；暂停的区间在写出时跳过。
pub struct Track {
    pub lanes: Vec<Lane>,
    pauses: VecDeque<(i64, Option<i64>)>,
    cursor: i64,
    /// 已写出多少个采样，不含暂停
    pub written: i64,
    mixed: Vec<Frame>,
    chunk: Vec<i16>,
}

impl Track {
    pub fn new(gains: &[f32]) -> Self {
        Self { lanes: gains.iter().map(|&gain| Lane { timeline: Timeline::new(), gain }).collect(), pauses: VecDeque::new(), cursor: 0,
            written: 0, mixed: Vec::with_capacity(CHUNK_FRAMES as usize), chunk: Vec::with_capacity(CHUNK_FRAMES as usize * 2) }
    }

    pub fn pause(&mut self, at: i64) { self.pauses.push_back((at, None)); }

    pub fn resume(&mut self, at: i64) {
        if let Some(pause) = self.pauses.back_mut() { pause.1 = Some(at); }
    }

    /// 停止时要等到哪里：暂停中停止，只需要暂停之前的声音。
    pub fn needed(&self, end: i64) -> i64 {
        self.pauses.back().map_or(end, |&(from, to)| if to.is_none() { from.min(end) } else { end })
    }

    /// `until` 之前还没写的下一段声音和它的起点，一次最多 `CHUNK_FRAMES` 个采样；写完了为空。
    pub fn next(&mut self, until: i64) -> Option<(&[i16], i64)> {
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
            let start = self.written;
            self.written += count;
            return Some((&self.chunk, start));
        }
        None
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

#[cfg(test)]
mod tests {
    use super::*;

    /// 第 n 个采样的值就是 n，写到 `seconds` 秒为止。
    fn numbered(track: &mut Track, seconds: i64) {
        for start in (0..seconds * 48_000).step_by(480) {
            let pcm: Vec<Frame> = (start..start + 480).map(|at| [((at % 30_000) as f32) / 32_768.0; 2]).collect();
            track.lanes[0].timeline.place(&pcm, Some(start as f64), start as f64, Break::None);
        }
    }

    fn collect(track: &mut Track, until: i64, output: &mut Vec<i16>) {
        while let Some((pcm, start)) = track.next(until) {
            assert_eq!(start, output.len() as i64 / 2, "each part must follow what was written");
            assert!(!pcm.is_empty() && pcm.len() <= CHUNK_FRAMES as usize * 2);
            output.extend(pcm);
        }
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
