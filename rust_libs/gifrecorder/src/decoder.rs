//! 回放用的后台解码：几个线程提前把 JPEG 解成 RGB24，界面线程按顺序取，
//! 或在放慢了时直接取最新的一帧。

use std::collections::BTreeMap;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, PoisonError};
use std::thread::{self, JoinHandle};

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
pub struct FrameDecoder {
    shared: Arc<Shared>,
    threads: Vec<JoinHandle<()>>,
    start_frame: usize,
}

impl FrameDecoder {
    /// 创建一个后台解码器
    ///
    /// * `store`      - 共享的 FrameStore (Arc)
    /// * `display_w`  - 输出宽度 (0 表示保持原始尺寸)
    /// * `display_h`  - 输出高度 (0 表示保持原始尺寸)
    /// * `prefetch`   - 最多提前解几帧 (推荐 4~8)
    /// * `start_frame` - 首帧索引；超出范围时返回空解码器
    pub fn start(
        store: Arc<FrameStore>,
        display_w: u32,
        display_h: u32,
        prefetch: usize,
        start_frame: usize,
    ) -> Self {
        let end = store.frame_count();
        let start_frame = start_frame.min(end);
        let prefetch = prefetch.max(1);
        let shared = Arc::new(Shared {
            queue: Mutex::new(Queue {
                end, next_start: start_frame, next_take: start_frame,
                ready: BTreeMap::new(), held: 0, stopping: false,
            }),
            room: Condvar::new(),
            arrived: Condvar::new(),
        });
        let threads = (0..worker_count().min(prefetch)).map(|_| {
            let (shared, store) = (shared.clone(), store.clone());
            thread::spawn(move || decode_loop(&shared, &store, display_w, display_h, prefetch))
        }).collect();
        Self { shared, threads, start_frame }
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

    /// 停止后台解码线程
    pub fn stop(&mut self) {
        self.shared.lock().stopping = true;
        self.shared.room.notify_all();
        for thread in self.threads.drain(..) {
            let _ = thread.join();
        }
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
    let (data, elapsed_ms) = store.clone_jpeg(index)?;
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
        let mut decoder = FrameDecoder::start(store, 8, 8, 2, 2);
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
            let mut decoder = FrameDecoder::start(store(), 16, 16, 1, start);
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
        let mut decoder = FrameDecoder::start(store, 16, 16, 1, 0);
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
        let mut decoder = FrameDecoder::start(store, 16, 16, 4, 10);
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
        let mut decoder = FrameDecoder::start(store(), 16, 16, 4, 0);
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
    fn frames_decoded_by_several_threads_stay_in_order() {
        let store = Arc::new(FrameStore::new(320, 200, 60, RecordConfig::default()));
        for i in 0..80u32 {
            store.push_bgra(&vec![(i * 3) as u8; 320 * 200 * 4], i).unwrap();
        }
        let mut decoder = FrameDecoder::start(store, 0, 0, 6, 0);
        for i in 0..80 {
            let frame = decoder.next_frame().unwrap();
            assert_eq!(frame.index, i);
            assert!(frame.rgb[0].abs_diff(i as u8 * 3) <= 1);
        }
        assert!(decoder.is_finished());
    }
}
