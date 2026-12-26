use std::time::{Duration, Instant};

/// 录制的节拍：算出下一帧何时该抓、已经录了多久，暂停的时间不计入。
///
/// 当前时间都由调用方传入。
#[derive(Clone, Debug)]
pub struct FrameClock {
    interval: Duration,
    start: Instant,
    deadline: Instant,
    paused: Duration,
    pause_start: Option<Instant>,
}

impl FrameClock {
    /// 从 `now` 开始计时，第一帧立即到点。
    pub fn new(fps: u32, now: Instant) -> Self {
        let interval = Duration::from_nanos(1_000_000_000 / u64::from(fps.max(1)));
        Self { interval, start: now, deadline: now, paused: Duration::ZERO, pause_start: None }
    }

    /// 已经暂停时返回 false。
    pub fn pause(&mut self, now: Instant) -> bool {
        if self.pause_start.is_some() { return false; }
        self.pause_start = Some(now);
        true
    }

    /// 没有暂停时返回 false。
    pub fn resume(&mut self, now: Instant) -> bool {
        let Some(since) = self.pause_start.take() else { return false };
        let duration = now.saturating_duration_since(since);
        self.paused += duration;
        self.deadline += duration;
        true
    }

    pub fn is_paused(&self) -> bool { self.pause_start.is_some() }

    /// 之前各次暂停的总时长，不含正在进行的这一次。
    pub fn paused_total(&self) -> Duration { self.paused }

    /// 不含暂停的录制时长；暂停期间停在暂停那一刻。
    pub fn elapsed(&self, now: Instant) -> Duration {
        self.pause_start.unwrap_or(now).saturating_duration_since(self.start).saturating_sub(self.paused)
    }

    /// 离下一帧还有多久；到点或已过点时为空。
    pub fn remaining(&self, now: Instant) -> Option<Duration> {
        self.deadline.checked_duration_since(now).filter(|left| !left.is_zero())
    }

    /// 一帧处理完后排好下一帧，返回跳过了几个已经错过的时间点。
    pub fn advance(&mut self, now: Instant) -> u64 {
        self.deadline += self.interval;
        let mut skipped = 0;
        while self.deadline + self.interval < now {
            self.deadline += self.interval;
            skipped += 1;
        }
        skipped
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const MS: Duration = Duration::from_millis(1);

    #[test]
    fn frames_are_due_at_even_intervals_from_the_start() {
        let start = Instant::now();
        let mut clock = FrameClock::new(10, start);
        assert_eq!(clock.remaining(start), None);
        assert_eq!(clock.advance(start + 30 * MS), 0);
        assert_eq!(clock.remaining(start + 30 * MS), Some(70 * MS));
        assert_eq!(clock.remaining(start + 100 * MS), None);
        // 晚了不到一拍：下一帧仍排在原来的时间点，马上到点。
        assert_eq!(clock.advance(start + 250 * MS), 0);
        assert_eq!(clock.remaining(start + 250 * MS), None);
    }

    #[test]
    fn missed_frames_are_skipped_instead_of_caught_up() {
        let start = Instant::now();
        let mut clock = FrameClock::new(10, start);
        assert_eq!(clock.advance(start + 560 * MS), 4);
        // 最多补一帧，之后回到原来的时间点上。
        assert_eq!(clock.remaining(start + 560 * MS), None);
        assert_eq!(clock.advance(start + 565 * MS), 0);
        assert_eq!(clock.remaining(start + 565 * MS), Some(35 * MS));
    }

    #[test]
    fn paused_time_counts_neither_as_recorded_nor_as_late() {
        let start = Instant::now();
        let mut clock = FrameClock::new(10, start);
        clock.advance(start);
        assert!(!clock.resume(start + 20 * MS));
        assert!(clock.pause(start + 40 * MS));
        assert!(!clock.pause(start + 50 * MS));
        assert!(clock.is_paused());
        assert_eq!(clock.elapsed(start + 900 * MS), 40 * MS);
        assert!(clock.resume(start + 1040 * MS));
        assert_eq!(clock.paused_total(), 1000 * MS);
        assert_eq!(clock.elapsed(start + 1050 * MS), 50 * MS);
        assert_eq!(clock.remaining(start + 1050 * MS), Some(50 * MS));
        assert_eq!(clock.advance(start + 1100 * MS), 0);
    }
}
