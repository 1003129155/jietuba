//! 把一个个声音包接成连续的声音。包的时间戳有抖动，逐包照时间戳摆放会产生断点；
//! 所以默认首尾相接，时间戳只用来发现真正的断开和缓慢的时钟偏差。
use std::collections::VecDeque;

use super::AUDIO_RATE;
use crate::diagnostic::diagnostic;

const MS: f64 = AUDIO_RATE as f64 / 1000.0;
/// 偏差超过它才可能是断开。
const JUMP: f64 = 50.0 * MS;
/// 连续这么多包都偏离，才确认不是个别时间戳出错。
const CONFIRM: u32 = 5;
/// 平均偏差超过它开始纠正，回到 `SETTLED` 以内停止。
const DRIFT: f64 = 5.0 * MS;
const SETTLED: f64 = MS;
/// 求平均偏差用的包数，约 1 秒。
const WINDOW: usize = 100;
/// 纠正时每这么多采样增减 1 个，速度变化约 0.2%。
const CORRECTION_STEP: usize = 480;
/// 时间戳与到达时间相差更多就不可信。
const DISTRUST: f64 = 200.0 * MS;

pub type Frame = [f32; 2];

#[derive(Default, Debug)]
pub struct Counts {
    pub packets: u64,
    pub silence: u64,
    pub overwritten: u64,
    pub late: u64,
    pub realigned: u64,
    pub corrections: u64,
}

/// 包和前一个包的关系。
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Break {
    None,
    /// 系统标明中间丢了数据
    Gap,
    /// 设备刚打开，与之前的声音无关
    Reopened,
}

/// 位置都以采样为单位，0 是录制起点。
pub struct Timeline {
    /// 从 `cursor` 开始还没取走的声音
    buffer: VecDeque<Frame>,
    cursor: i64,
    /// 下一个包接在哪里
    next: Option<i64>,
    /// 最近各包的位置偏差，以及时间戳比到达时间早多少
    drifts: VecDeque<(f64, f64)>,
    strays: u32,
    distrusted: u32,
    by_arrival: bool,
    correcting: i64,
    since_correction: usize,
    stretched: Vec<Frame>,
    pub counts: Counts,
}

impl Timeline {
    pub fn new() -> Self {
        Self { buffer: VecDeque::new(), cursor: 0, next: None, drifts: VecDeque::with_capacity(WINDOW + 1), strays: 0,
            distrusted: 0, by_arrival: false, correcting: 0, since_correction: 0, stretched: Vec::new(), counts: Counts::default() }
    }

    pub fn cursor(&self) -> i64 { self.cursor }

    /// 已收到的声音到哪里为止。
    pub fn end(&self) -> i64 { self.next.unwrap_or(0) }

    /// `begin` 是包的时间戳，设备标明无效时为空；`arrived` 是按到达时间推算的起点。
    pub fn place(&mut self, pcm: &[Frame], begin: Option<f64>, arrived: f64, break_before: Break) {
        if pcm.is_empty() { return; }
        self.counts.packets += 1;
        if break_before == Break::Reopened {
            self.next = None;
            self.by_arrival = false;
            self.distrusted = 0;
        }
        let wanted = self.wanted(begin, arrived);
        let at = match (self.next, wanted) {
            (None, wanted) => self.realign(wanted.unwrap_or(arrived)),
            (Some(next), Some(wanted)) if self.broken(next, wanted, arrived, break_before) => self.realign(wanted),
            (Some(next), _) => next,
        };
        self.since_correction += pcm.len();
        let mut stretched = std::mem::take(&mut self.stretched);
        let pcm = if self.correcting != 0 && self.since_correction >= CORRECTION_STEP && pcm.len() > 2 {
            self.since_correction = 0;
            self.counts.corrections += 1;
            stretch(pcm, pcm.len().saturating_add_signed(self.correcting as isize), &mut stretched);
            &stretched[..]
        } else { pcm };
        self.store(at, pcm);
        self.next = Some(at + pcm.len() as i64);
        self.stretched = stretched;
    }

    /// 这个包应在的位置；时间戳不可信又不该改用到达时间时为空。
    fn wanted(&mut self, begin: Option<f64>, arrived: f64) -> Option<f64> {
        let trusted = begin.filter(|begin| (begin - arrived).abs() <= DISTRUST);
        if !self.by_arrival {
            self.distrusted = if trusted.is_some() { 0 } else { self.distrusted + 1 };
            if self.distrusted >= CONFIRM {
                diagnostic("audio_timestamps_ignored", &format!("begin={begin:?}, arrived={arrived}"));
                self.by_arrival = true;
                self.drifts.clear();
            }
        }
        if self.by_arrival { Some(arrived) } else { trusted }
    }

    /// 记下偏差，返回是不是真的断开了。
    fn broken(&mut self, next: i64, wanted: f64, arrived: f64, break_before: Break) -> bool {
        let drift = wanted - next as f64;
        let lead = wanted - arrived;
        if break_before == Break::Gap && drift.abs() >= SETTLED { return true; }
        if drift.abs() > JUMP {
            self.strays += 1;
            // 没有声音播放时系统不给包，到达时间会跟着空出一样长；只有时间戳自己跳变时不会。
            let count = self.drifts.len().max(1) as f64;
            let usual = self.drifts.iter().map(|(_, lead)| lead).sum::<f64>() / count;
            let paused = drift > 0.0 && !self.drifts.is_empty() && (lead - usual).abs() < drift / 2.0;
            return paused || self.strays >= CONFIRM;
        }
        self.strays = 0;
        self.drifts.push_back((drift, lead));
        if self.drifts.len() > WINDOW { self.drifts.pop_front(); }
        let mean = self.drifts.iter().map(|(drift, _)| drift).sum::<f64>() / self.drifts.len() as f64;
        if self.correcting == 0 && self.drifts.len() == WINDOW && mean.abs() > DRIFT {
            self.correcting = mean.signum() as i64;
        } else if self.correcting != 0 && mean * (self.correcting as f64) < SETTLED {
            self.correcting = 0;
        }
        false
    }

    fn realign(&mut self, to: f64) -> i64 {
        if self.next.is_some() { self.counts.realigned += 1; }
        self.drifts.clear();
        self.strays = 0;
        self.correcting = 0;
        to.round() as i64
    }

    fn store(&mut self, at: i64, pcm: &[Frame]) {
        let late = (self.cursor - at).clamp(0, pcm.len() as i64) as usize;
        // 起点之前的声音本来就不要，不算迟到。
        if self.cursor > 0 { self.counts.late += late as u64; }
        let pcm = &pcm[late..];
        if pcm.is_empty() { return; }
        let from = (at + late as i64 - self.cursor) as usize;
        if from > self.buffer.len() {
            self.counts.silence += (from - self.buffer.len()) as u64;
            self.buffer.resize(from, [0.0; 2]);
        }
        let overlap = (self.buffer.len() - from).min(pcm.len());
        self.counts.overwritten += overlap as u64;
        for (old, new) in self.buffer.range_mut(from..from + overlap).zip(pcm) { *old = *new; }
        self.buffer.extend(&pcm[overlap..]);
    }

    /// 取走接下来 `count` 个采样，没收到的部分是静音。
    pub fn take(&mut self, count: i64, mut each: impl FnMut(Frame)) {
        let ready = self.buffer.len().min(count as usize);
        self.buffer.drain(..ready).for_each(&mut each);
        let missing = count as usize - ready;
        self.counts.silence += missing as u64;
        (0..missing).for_each(|_| each([0.0; 2]));
        self.cursor += count;
    }

    pub fn skip(&mut self, count: i64) {
        self.buffer.drain(..self.buffer.len().min(count as usize));
        self.cursor += count;
    }
}

/// 三次插值，把 `pcm` 匀到 `count` 个采样，首尾不变。
fn stretch(pcm: &[Frame], count: usize, output: &mut Vec<Frame>) {
    output.clear();
    let step = (pcm.len() - 1) as f64 / (count - 1) as f64;
    let last = pcm.len() as isize - 1;
    output.extend((0..count).map(|index| {
        let position = index as f64 * step;
        let base = (position as usize).min(pcm.len() - 1);
        let t = (position - base as f64) as f32;
        let at = |offset: isize| pcm[(base as isize + offset).clamp(0, last) as usize];
        let (before, a, b, after) = (at(-1), at(0), at(1), at(2));
        std::array::from_fn(|side| {
            let (p, a, b, n) = (before[side], a[side], b[side], after[side]);
            a + 0.5 * t * (b - p + t * (2.0 * p - 5.0 * a + 4.0 * b - n + t * (3.0 * (a - b) + n - p)))
        })
    }));
}

#[cfg(test)]
mod tests {
    use super::*;

    const PACKET: usize = 480;

    /// 可重复的伪随机数，范围 -1..1。
    struct Noise(u64);
    impl Noise {
        fn next(&mut self) -> f64 {
            self.0 = self.0.wrapping_mul(6_364_136_223_846_793_005).wrapping_add(1_442_695_040_888_963_407);
            (self.0 >> 33) as f64 / (1u64 << 30) as f64 - 1.0
        }
    }

    /// 从 1 开始的编号；f32 能准确表示到 1600 万。
    fn numbered(first: usize) -> Vec<Frame> { (first..first + PACKET).map(|at| [at as f32 + 1.0, -(at as f32) - 1.0]).collect() }

    fn take(line: &mut Timeline, count: i64) -> Vec<f32> {
        let mut output = Vec::new();
        line.take(count, |frame| { assert_eq!(frame[0], -frame[1]); output.push(frame[0]); });
        output
    }

    fn take_all(line: &mut Timeline) -> Vec<f32> { let count = line.end() - line.cursor(); take(line, count) }

    /// 连续 `count` 个准时的包，时间戳比到达时间早 `lead`。
    fn steady(line: &mut Timeline, count: usize, lead: f64) {
        for index in 0..count {
            let at = (index * PACKET) as f64;
            line.place(&numbered(index * PACKET), Some(at), at - lead, Break::None);
        }
    }

    #[test]
    fn jittered_timestamps_leave_no_hole_and_no_overlap() {
        for jitter in [0.005, 0.02, 1.0, 5.0] {
            let (mut line, mut noise) = (Timeline::new(), Noise(7));
            for index in 0..3_000 {
                let at = (index * PACKET) as f64;
                let begin = if index == 0 { at } else { at + noise.next() * jitter * MS };
                line.place(&numbered(index * PACKET), Some(begin), at - 30.0 * MS + noise.next() * 20.0 * MS, Break::None);
            }
            let output = take(&mut line, 3_000 * PACKET as i64);
            assert!(output.iter().enumerate().all(|(at, value)| *value == at as f32 + 1.0), "jitter {jitter} ms");
            assert_eq!((line.counts.silence, line.counts.overwritten, line.counts.corrections), (0, 0, 0), "jitter {jitter} ms");
        }
    }

    #[test]
    fn a_fast_or_slow_device_clock_never_drifts_far() {
        for ppm in [100.0, -100.0] {
            let (mut line, mut noise, pcm) = (Timeline::new(), Noise(3), [[0.25; 2]; PACKET]);
            let mut worst = 0.0f64;
            // 20 分钟：不纠正的话会偏 120 毫秒。
            for index in 0..120_000 {
                let at = (index * PACKET) as f64 / (1.0 + ppm / 1e6);
                line.place(&pcm, Some(at + noise.next() * MS), at, Break::None);
                worst = worst.max((line.end() as f64 - PACKET as f64 - at).abs());
                line.skip(line.end() - line.cursor());
            }
            assert!(worst < 10.0 * MS, "{ppm} ppm drifted {:.2} ms", worst / MS);
            assert!(line.counts.corrections > 0 && line.counts.realigned == 0 && line.counts.silence == 0, "{:?}", line.counts);
        }
    }

    #[test]
    fn sound_after_a_quiet_stretch_lands_where_it_was_played() {
        // 没有声音播放时系统不给包，也不标明断开；到达时间有 40 毫秒的参差。
        for (gap, arrival) in [(60.0, 0.0), (100.0, 40.0), (2_000.0, 40.0), (2_000.0, -40.0)] {
            let mut line = Timeline::new();
            steady(&mut line, 200, 30.0 * MS);
            let start = (200 * PACKET) as f64 + gap * MS;
            line.place(&numbered(0), Some(start), start - 30.0 * MS + arrival * MS, Break::None);
            assert_eq!(line.end(), start as i64 + PACKET as i64, "gap {gap} ms");
            assert_eq!(line.counts.silence, (gap * MS) as u64);
            let output = take_all(&mut line);
            assert_eq!((output[200 * PACKET - 1], output[200 * PACKET], output[start as usize]), ((200 * PACKET) as f32, 0.0, 1.0));
        }
    }

    #[test]
    fn a_single_wrong_timestamp_is_ignored() {
        for wrong in [80.0, -80.0, 190.0, 5_000.0, -5_000.0] {
            let mut line = Timeline::new();
            steady(&mut line, 200, 30.0 * MS);
            for index in 200..400 {
                let at = (index * PACKET) as f64;
                let begin = if index % 50 == 0 { at + wrong * MS } else { at };
                line.place(&numbered(index * PACKET), Some(begin), at - 30.0 * MS, Break::None);
            }
            assert_eq!((line.end(), line.counts.realigned, line.counts.silence, line.counts.overwritten), (400 * PACKET as i64, 0, 0, 0), "{wrong} ms");
        }
    }

    #[test]
    fn a_lasting_shift_is_followed_after_a_few_packets() {
        let mut line = Timeline::new();
        steady(&mut line, 200, 30.0 * MS);
        for index in 200..210 {
            let at = (index * PACKET) as f64;
            line.place(&numbered(index * PACKET), Some(at - 100.0 * MS), at - 30.0 * MS, Break::None);
        }
        assert_eq!(line.end(), 210 * PACKET as i64 - (100.0 * MS) as i64);
        assert_eq!(line.counts.realigned, 1);
    }

    #[test]
    fn a_gap_reported_by_the_system_is_kept_as_silence() {
        let mut line = Timeline::new();
        steady(&mut line, 10, 30.0 * MS);
        let after = (10 * PACKET) as f64 + 20.0 * MS;
        line.place(&numbered(0), Some(after), after, Break::Gap);
        assert_eq!((line.end(), line.counts.silence), (after as i64 + PACKET as i64, 960));
        // 标了断开但位置对得上时仍然相接。
        line.place(&numbered(0), Some(after + PACKET as f64 + 5.0), after, Break::Gap);
        assert_eq!((line.end(), line.counts.realigned), (after as i64 + 2 * PACKET as i64, 1));
    }

    #[test]
    fn a_reopened_device_continues_at_the_right_time() {
        let mut line = Timeline::new();
        steady(&mut line, 100, 30.0 * MS);
        let back = 6.0 * f64::from(AUDIO_RATE);
        line.place(&numbered(0), Some(back), back, Break::Reopened);
        line.place(&numbered(PACKET), Some(back + PACKET as f64), back, Break::None);
        let output = take_all(&mut line);
        assert_eq!(output.len(), back as usize + 2 * PACKET);
        assert!(output[100 * PACKET..back as usize].iter().all(|value| *value == 0.0));
        assert_eq!(output[back as usize..], (1..=2 * PACKET).map(|value| value as f32).collect::<Vec<_>>());
    }

    #[test]
    fn useless_timestamps_fall_back_to_the_arrival_time() {
        for begin in [None, Some(-1e12), Some(1e12)] {
            let (mut line, mut noise) = (Timeline::new(), Noise(5));
            for index in 0..1_000 {
                let at = 4_800.0 + (index * PACKET) as f64;
                line.place(&numbered(index * PACKET), begin, at + if index == 0 { 0.0 } else { noise.next() * 10.0 * MS }, Break::None);
            }
            assert_eq!(line.counts.overwritten, 0);
            let output = take_all(&mut line);
            assert!(output[..4_800].iter().all(|value| *value == 0.0));
            assert!(output[4_800..].iter().enumerate().all(|(at, value)| *value == at as f32 + 1.0), "{begin:?}");
        }
    }

    #[test]
    fn sound_before_the_start_and_sound_already_written_are_left_out() {
        let mut line = Timeline::new();
        line.place(&numbered(0), Some(-200.0), -200.0, Break::None);
        assert_eq!((take(&mut line, 300), line.counts.late), ((201..=480).map(|value| value as f32).chain([0.0; 20]).collect(), 0));
        line.place(&numbered(0), Some(100.0), 100.0, Break::Reopened);
        assert_eq!((take(&mut line, 280)[0], line.counts.late), (201.0, 200));
    }

    #[test]
    fn stretching_follows_the_waveform() {
        let wave = |at: f64| (at * 1000.0 / f64::from(AUDIO_RATE) * std::f64::consts::TAU).sin() as f32;
        let pcm: Vec<Frame> = (0..PACKET).map(|at| [wave(at as f64); 2]).collect();
        let mut output = Vec::new();
        for count in [PACKET - 1, PACKET + 1] {
            stretch(&pcm, count, &mut output);
            assert_eq!((output.len(), output[0], output[count - 1]), (count, pcm[0], pcm[PACKET - 1]));
            for (at, value) in output.iter().enumerate() {
                let expected = wave(at as f64 * (PACKET - 1) as f64 / (count - 1) as f64);
                assert!((value[0] - expected).abs() < 0.001, "{count} at {at}: {} {expected}", value[0]);
            }
        }
    }
}
