//! 回放用的后台解码：几个线程提前把 JPEG 解成 RGB24，界面线程按顺序取，
//! 或在放慢了时直接取最新的一帧。

use std::collections::BTreeMap;
use std::ops::Range;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, PoisonError};
use std::thread;

use crate::frame_store::FrameStore;
use crate::resize::resize_rgb;
use crate::{jpeg, worker_count};

/// 解码后的一帧
pub struct DecodedFrame {
    /// 在 FrameStore 里的序号
    pub index: usize,
    /// RGB24 像素数据，长度 = display_w * display_h * 3
    pub rgb: Vec<u8>,
    /// 原始帧在录制时间轴上的偏移 (ms)
    pub elapsed_ms: u32,
}

struct Queue {
    end: usize,
    /// 下一个要解的帧
    next_start: usize,
    /// 下一个要交出的帧，之前的都不再需要
    next_take: usize,
    /// 解完还没交出的帧；解不出或跳过的为空
    ready: BTreeMap<usize, Option<DecodedFrame>>,
    /// 正在解的和解完没交出的画面数
    held: usize,
    stopping: bool,
}

impl Queue {
    /// 不再需要 `index` 之前的帧
    fn take_up_to(&mut self, index: usize) {
        let later = self.ready.split_off(&index);
        let dropped = std::mem::replace(&mut self.ready, later);
        self.held -= dropped.values().flatten().count();
        self.next_take = self.next_take.max(index);
        self.next_start = self.next_start.max(index);
    }

    /// 越过开头解不出和跳过的帧
    fn pass_gaps(&mut self) {
        while matches!(self.ready.get(&self.next_take), Some(None)) {
            self.take_up_to(self.next_take + 1);
        }
    }

    fn take_if_ready(&mut self, index: usize) -> Option<DecodedFrame> {
        self.ready.contains_key(&index).then(|| self.take(index)).flatten()
    }

    fn take(&mut self, index: usize) -> Option<DecodedFrame> {
        let frame = self.ready.remove(&index).flatten();
        self.held -= usize::from(frame.is_some());
        self.take_up_to(index + 1);
        frame
    }
}

struct Shared {
    queue: Mutex<Queue>,
    /// 有空位可以再解一帧，或要停止
    room: Condvar,
    arrived: Condvar,
}

impl Shared {
    fn lock(&self) -> MutexGuard<'_, Queue> {
        self.queue.lock().unwrap_or_else(PoisonError::into_inner)
    }
}

/// 后台帧解码器
///
/// 停止时不等它的线程：它们可能正等着硬盘，手里只有共享的数据，读完就自己退出。
pub struct FrameDecoder {
    shared: Arc<Shared>,
    start_frame: usize,
}

impl FrameDecoder {
    /// 创建一个后台解码器
    ///
    /// * `store`      - 共享的 FrameStore (Arc)
    /// * `display_w`  - 输出宽度 (0 表示保持原始尺寸)
    /// * `display_h`  - 输出高度 (0 表示保持原始尺寸)
    /// * `prefetch`   - 最多提前解几帧 (推荐 4~8)
    /// * `frames`     - 要解的帧；超出末尾的部分不算
    pub fn start(
        store: Arc<FrameStore>,
        display_w: u32,
        display_h: u32,
        prefetch: usize,
        frames: Range<usize>,
    ) -> Self {
        let end = frames.end.min(store.frame_count());
        let start_frame = frames.start.min(end);
        let prefetch = prefetch.max(1);
        let shared = Arc::new(Shared {
            queue: Mutex::new(Queue {
                end, next_start: start_frame, next_take: start_frame,
                ready: BTreeMap::new(), held: 0, stopping: false,
            }),
            room: Condvar::new(),
            arrived: Condvar::new(),
        });
        for _ in 0..worker_count().min(prefetch).min(end - start_frame) {
            let (shared, store) = (shared.clone(), store.clone());
            thread::spawn(move || decode_loop(&shared, &store, display_w, display_h, prefetch));
        }
        Self { shared, start_frame }
    }

    /// 取下一帧 (阻塞直到有帧可用)
    ///
    /// 返回 None 表示所有帧已解码完毕 / 已停止
    pub fn next_frame(&mut self) -> Option<DecodedFrame> {
        let mut queue = self.shared.lock();
        loop {
            queue.pass_gaps();
            let next = queue.next_take;
            if queue.stopping || next >= queue.end {
                return None;
            }
            if queue.ready.contains_key(&next) {
                let frame = queue.take(next);
                self.shared.room.notify_all();
                return frame;
            }
            queue = self.shared.arrived.wait(queue).unwrap_or_else(PoisonError::into_inner);
        }
    }

    /// 非阻塞尝试取下一帧
    pub fn try_next_frame(&mut self) -> Option<DecodedFrame> {
        let mut queue = self.shared.lock();
        queue.pass_gaps();
        let next = queue.next_take;
        let frame = queue.take_if_ready(next);
        self.shared.room.notify_all();
        frame
    }

    /// 取已经解完的、不晚于 `wanted` 的最新一帧，比它旧的都丢掉；没有解完的时为空。
    ///
    /// `wanted` 是此刻该显示的帧：它之前还没开始解的也不再解，放得慢时是均匀地少放几帧，
    /// 而不是越落越远。
    pub fn newest_frame(&mut self, wanted: usize) -> Option<DecodedFrame> {
        let mut queue = self.shared.lock();
        let wanted = wanted.min(queue.end.saturating_sub(1));
        for skipped in queue.next_start..wanted {
            queue.ready.insert(skipped, None);
        }
        queue.next_start = queue.next_start.max(wanted);
        let newest = queue.ready.range(..=wanted).rev().find(|(_, frame)| frame.is_some()).map(|(index, _)| *index);
        let frame = newest.and_then(|index| queue.take(index));
        queue.pass_gaps();
        self.shared.room.notify_all();
        frame
    }

    /// 当前缓冲区中等待消费的帧数
    pub fn buffered_count(&self) -> usize {
        self.shared.lock().ready.values().flatten().count()
    }

    /// 是否已经取完所有帧
    pub fn is_finished(&self) -> bool {
        let queue = self.shared.lock();
        queue.next_take >= queue.end
    }

    /// 总帧数
    pub fn total_frames(&self) -> usize {
        self.shared.lock().end - self.start_frame
    }

    /// 已经取出或跳过的帧数
    pub fn fetched_count(&self) -> usize {
        self.shared.lock().next_take - self.start_frame
    }

    /// 让后台线程停下，不等它们
    pub fn stop(&mut self) {
        self.shared.lock().stopping = true;
        self.shared.room.notify_all();
    }
}

impl Drop for FrameDecoder {
    fn drop(&mut self) {
        self.stop();
    }
}

fn decode_loop(shared: &Shared, store: &FrameStore, display_w: u32, display_h: u32, prefetch: usize) {
    loop {
        let index = {
            let mut queue = shared.lock();
            while !queue.stopping && queue.next_start < queue.end && queue.held >= prefetch {
                queue = shared.room.wait(queue).unwrap_or_else(PoisonError::into_inner);
            }
            if queue.stopping || queue.next_start >= queue.end {
                return;
            }
            queue.next_start += 1;
            queue.held += 1;
            queue.next_start - 1
        };
        let frame = catch_unwind(AssertUnwindSafe(|| decode(store, index, display_w, display_h))).ok().flatten();
        let mut queue = shared.lock();
        // 解的期间可能已经放到后面去了
        let needed = index >= queue.next_take;
        if frame.is_none() || !needed {
            queue.held -= 1;
        }
        if needed {
            queue.ready.insert(index, frame);
        }
        drop(queue);
        shared.arrived.notify_all();
        shared.room.notify_all();
    }
}

fn decode(store: &FrameStore, index: usize, display_w: u32, display_h: u32) -> Option<DecodedFrame> {
    let (data, elapsed_ms) = store.clone_jpeg(index).ok()?;
    let decoded = jpeg::decode_to_rgb(&data).ok()?;
    let same_size = (display_w, display_h) == (decoded.width, decoded.height);
    let rgb = if display_w == 0 || display_h == 0 || same_size {
        decoded.rgb
    } else {
        match resize_rgb(&decoded.rgb, decoded.width, decoded.height, display_w, display_h) {
            Ok(rgb) => rgb,
            Err(_) => decoded.rgb,
        }
    };
    Some(DecodedFrame { index, rgb, elapsed_ms })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::frame_store::RecordConfig;
    use crate::spill::tests::gated;

    fn store() -> Arc<FrameStore> {
        let store = Arc::new(FrameStore::new(16, 16, 10, RecordConfig::default()));
        for i in 0..4 {
            store.push_bgra(&vec![40 + i * 40; 16 * 16 * 4], u32::from(i) * 100).unwrap();
        }
        store
    }

    #[test]
    fn starts_at_requested_frame_and_finishes_after_remaining_frames() {
        let store = store();
        let expected = store.get_frame_rgb(2, 8, 8).unwrap();
        let mut decoder = FrameDecoder::start(store, 8, 8, 2, 2..usize::MAX);
        assert_eq!(decoder.total_frames(), 2);
        assert_eq!(decoder.fetched_count(), 0);
        assert!(!decoder.is_finished());
        let first = decoder.next_frame().unwrap();
        assert_eq!(first.rgb, expected);
        assert_eq!(first.elapsed_ms, 200);
        assert_eq!(decoder.next_frame().unwrap().elapsed_ms, 300);
        assert!(decoder.next_frame().is_none());
        assert_eq!(decoder.fetched_count(), 2);
        assert!(decoder.is_finished());
        decoder.stop();
    }

    #[test]
    fn zero_last_and_out_of_range_starts() {
        for (start, remaining) in [(0, 4), (3, 1), (4, 0), (usize::MAX, 0)] {
            let mut decoder = FrameDecoder::start(store(), 16, 16, 1, start..usize::MAX);
            assert_eq!(decoder.total_frames(), remaining);
            for i in 0..remaining {
                assert_eq!(decoder.next_frame().unwrap().elapsed_ms, ((start + i) * 100) as u32);
            }
            assert!(decoder.next_frame().is_none());
            assert!(decoder.is_finished());
            decoder.stop();
            decoder.stop();
        }
    }

    #[test]
    fn empty_store_finishes_immediately() {
        let store = Arc::new(FrameStore::new(16, 16, 10, RecordConfig::default()));
        let mut decoder = FrameDecoder::start(store, 16, 16, 1, 0..usize::MAX);
        assert!(decoder.is_finished());
        assert!(decoder.next_frame().is_none());
        decoder.stop();
    }

    /// 反复取到放到 `wanted` 为止，返回依次显示的帧
    fn shown_until(decoder: &mut FrameDecoder, wanted: usize) -> Vec<usize> {
        let mut shown = Vec::new();
        let start = std::time::Instant::now();
        while shown.last() != Some(&wanted) {
            assert!(start.elapsed().as_secs() < 5, "{shown:?}");
            match decoder.newest_frame(wanted) {
                Some(frame) => shown.push(frame.index),
                None => thread::sleep(std::time::Duration::from_millis(1)),
            }
        }
        shown
    }

    #[test]
    fn a_late_playback_skips_to_the_wanted_frame_without_decoding_the_ones_between() {
        let store = Arc::new(FrameStore::new(16, 16, 60, RecordConfig::default()));
        for i in 0..200u32 {
            store.push_bgra(&[90; 16 * 16 * 4], i * 10).unwrap();
        }
        let mut decoder = FrameDecoder::start(store, 16, 16, 4, 10..usize::MAX);
        assert_eq!(shown_until(&mut decoder, 10), [10]);
        let shown = shown_until(&mut decoder, 150);
        assert!(shown.len() <= 2 && shown.is_sorted(), "{shown:?}");
        // 之后仍按顺序，一帧不少。
        for index in 151..160 {
            let frame = decoder.next_frame().unwrap();
            assert_eq!((frame.index, frame.elapsed_ms), (index, index as u32 * 10));
        }
        assert!(!decoder.is_finished());
        // 超出末尾就取最后一帧。
        let start = std::time::Instant::now();
        let mut last = None;
        while !decoder.is_finished() && start.elapsed().as_secs() < 5 {
            last = decoder.newest_frame(usize::MAX).map(|frame| frame.index).or(last);
        }
        assert_eq!(last, Some(199));
        assert!(decoder.newest_frame(usize::MAX).is_none());
    }

    #[test]
    fn a_frame_is_not_handed_out_before_it_is_wanted() {
        let mut decoder = FrameDecoder::start(store(), 16, 16, 4, 0..usize::MAX);
        while decoder.buffered_count() < 4 {
            thread::sleep(std::time::Duration::from_millis(1));
        }
        assert_eq!(decoder.newest_frame(1).unwrap().index, 1);
        assert!(decoder.newest_frame(1).is_none());
        assert_eq!(decoder.newest_frame(2).unwrap().index, 2);
        assert_eq!(decoder.fetched_count(), 3);
        assert_eq!(decoder.next_frame().unwrap().index, 3);
    }

    #[test]
    fn a_single_frame_is_all_that_is_decoded() {
        let mut decoder = FrameDecoder::start(store(), 16, 16, 1, 2..3);
        assert_eq!(decoder.total_frames(), 1);
        assert_eq!(decoder.next_frame().unwrap().index, 2);
        assert!(decoder.is_finished());
        assert!(decoder.next_frame().is_none());
    }

    #[test]
    fn stopping_does_not_wait_for_a_stuck_disk() {
        let (gate, spill) = gated(0, u64::MAX);
        let store = Arc::new(FrameStore::with_spill(16, 16, 10, RecordConfig::default(), spill));
        for i in 0..8u8 { store.push_bgra(&vec![i * 20; 16 * 16 * 4], 0).unwrap(); }
        store.spill.wait_until_written();
        gate.set_stuck(true);
        let mut decoder = FrameDecoder::start(store.clone(), 16, 16, 4, 0..usize::MAX);
        gate.wait_for_stuck(1);
        let start = std::time::Instant::now();
        assert!(decoder.newest_frame(3).is_none());
        decoder.stop();
        drop(decoder);
        // 整段录制也不要了：最后放掉它的是解码线程
        drop(store);
        assert!(start.elapsed().as_millis() < 500);
        gate.set_stuck(false);
        gate.wait_for_close();
    }

    /// 每次有一帧还在等硬盘，就已经放到了它后面
    #[test]
    fn frames_that_arrive_too_late_give_their_place_back() {
        // 双数帧太大，都在硬盘上；单数帧放得进内存
        let (gate, spill) = gated(8000, u64::MAX);
        let store = Arc::new(FrameStore::with_spill(64, 64, 10, RecordConfig::default(), spill));
        for i in 0..20u32 {
            let noise = |p: u32| ((p + i).wrapping_mul(2_654_435_761) >> 24) as u8;
            let picture: Vec<u8> = (0..64 * 64 * 4).map(|p| if i % 2 == 0 { noise(p) } else { i as u8 * 10 }).collect();
            store.push_bgra(&picture, i * 100).unwrap();
        }
        store.spill.wait_until_written();
        gate.set_stuck(true);
        let mut decoder = FrameDecoder::start(store.clone(), 64, 64, 2, 0..usize::MAX);
        // 核心少的机器上只有一个解码线程，那样不会有帧来晚
        let shared = decoder.shared.clone();
        thread::spawn(move || decode_loop(&shared, &store, 64, 64, 2));
        for late in [0, 4, 8, 12] {
            decoder.newest_frame(late);
            gate.wait_for_stuck(1);
            assert_eq!(shown_until(&mut decoder, late + 1), [late + 1]);
            gate.set_stuck(false);
            // 又能提前解满两帧
            let start = std::time::Instant::now();
            while decoder.buffered_count() < 2 {
                assert!(start.elapsed().as_secs() < 5, "after frame {late}");
                thread::sleep(std::time::Duration::from_millis(1));
            }
            gate.set_stuck(true);
        }
        gate.set_stuck(false);
        for index in 14..20 {
            assert_eq!(decoder.next_frame().unwrap().index, index);
        }
        assert!(decoder.is_finished());
    }

    #[test]
    fn frames_decoded_by_several_threads_stay_in_order() {
        let store = Arc::new(FrameStore::new(320, 200, 60, RecordConfig::default()));
        for i in 0..80u32 {
            store.push_bgra(&vec![(i * 3) as u8; 320 * 200 * 4], i).unwrap();
        }
        let mut decoder = FrameDecoder::start(store, 0, 0, 6, 0..usize::MAX);
        for i in 0..80 {
            let frame = decoder.next_frame().unwrap();
            assert_eq!(frame.index, i);
            assert!(frame.rgb[0].abs_diff(i as u8 * 3) <= 1);
        }
        assert!(decoder.is_finished());
    }
}
