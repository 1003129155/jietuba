//! 录制时的压缩线程：压缩一帧比抓一帧慢得多，分给几个线程做，压完按抓取的先后存入 FrameStore。

use std::collections::BTreeMap;
use std::sync::{Arc, Mutex, PoisonError};
use std::thread::{self, JoinHandle, Thread};

use crossbeam_channel::{unbounded, Sender};

use crate::frame_store::FrameStore;
use crate::worker_count;

/// 一帧画面，紧凑的 BGRA。
type Pixels = Arc<Vec<u8>>;

struct Job {
    order: u64,
    elapsed_ms: u32,
    pixels: Pixels,
}

/// 压完的一帧
enum Encoded {
    Jpeg(Vec<u8>),
    /// 与前一帧相同
    Repeat,
    Failed,
}

/// 把乱序压完的帧按先后存入
struct Shelf {
    store: Arc<FrameStore>,
    next: u64,
    waiting: BTreeMap<u64, (Encoded, u32)>,
}

impl Shelf {
    fn put(&mut self, order: u64, encoded: Encoded, elapsed_ms: u32) {
        self.waiting.insert(order, (encoded, elapsed_ms));
        while let Some((encoded, elapsed_ms)) = self.waiting.remove(&self.next) {
            match encoded {
                Encoded::Jpeg(data) => { self.store.push_jpeg(data, elapsed_ms); }
                Encoded::Repeat => self.store.push_repeat(elapsed_ms),
                Encoded::Failed => {}
            }
            self.next += 1;
        }
    }
}

fn put(shelf: &Mutex<Shelf>, order: u64, encoded: Encoded, elapsed_ms: u32) {
    shelf.lock().unwrap_or_else(PoisonError::into_inner).put(order, encoded, elapsed_ms);
}

pub(crate) struct Encoders {
    jobs: Option<Sender<Job>>,
    threads: Vec<JoinHandle<()>>,
    shelf: Arc<Mutex<Shelf>>,
    /// 循环使用的画面缓冲；数量固定，压缩跟不上时抓屏等一个空出来，内存不会越积越多。
    buffers: Vec<Pixels>,
    last: Option<Pixels>,
    next: u64,
}

impl Encoders {
    /// 每有一个缓冲空出来就叫醒 `capture` 线程。
    pub fn new(store: Arc<FrameStore>, capture: Thread) -> Self {
        let count = worker_count();
        let length = store.width() as usize * store.height() as usize * 4;
        let shelf = Arc::new(Mutex::new(Shelf { store: store.clone(), next: 0, waiting: BTreeMap::new() }));
        let (jobs, incoming) = unbounded::<Job>();
        let threads = (0..count).map(|_| {
            let (incoming, store, shelf, capture) = (incoming.clone(), store.clone(), shelf.clone(), capture.clone());
            thread::spawn(move || {
                for Job { order, elapsed_ms, pixels } in incoming {
                    let encoded = store.encode(&pixels).map_or(Encoded::Failed, Encoded::Jpeg);
                    put(&shelf, order, encoded, elapsed_ms);
                    drop(pixels);
                    capture.unpark();
                }
            })
        }).collect();
        // 每个线程手里一个，一个用来抓，一个留着上一帧作比较。
        let buffers = (0..count + 2).map(|_| Arc::new(vec![0; length])).collect();
        Self { jobs: Some(jobs), threads, shelf, buffers, last: None, next: 0 }
    }

    /// 取一个空的缓冲；都在用时为空。
    pub fn take_buffer(&mut self) -> Option<Pixels> {
        let free = self.buffers.iter().position(|buffer| Arc::strong_count(buffer) == 1)?;
        Some(self.buffers.swap_remove(free))
    }

    /// 没用上的缓冲还回来。
    pub fn return_buffer(&mut self, pixels: Pixels) {
        self.buffers.push(pixels);
    }

    pub fn submit(&mut self, pixels: Pixels, elapsed_ms: u32) {
        let order = self.next;
        self.next += 1;
        if self.last.as_ref().is_some_and(|last| *last == pixels) {
            put(&self.shelf, order, Encoded::Repeat, elapsed_ms);
        } else {
            self.last = Some(pixels.clone());
            if let Some(jobs) = &self.jobs {
                let _ = jobs.send(Job { order, elapsed_ms, pixels: pixels.clone() });
            }
        }
        self.buffers.push(pixels);
    }
}

impl Drop for Encoders {
    /// 等已经交出去的帧都压完、存好。
    fn drop(&mut self) {
        self.jobs = None;
        for thread in self.threads.drain(..) {
            let _ = thread.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::frame_store::RecordConfig;

    fn store(width: u32, height: u32) -> Arc<FrameStore> {
        Arc::new(FrameStore::new(width, height, 30, RecordConfig::default()))
    }

    fn submit(encoders: &mut Encoders, value: u8, elapsed_ms: u32) {
        let mut pixels = loop {
            if let Some(pixels) = encoders.take_buffer() { break pixels; }
            thread::park_timeout(std::time::Duration::from_millis(5));
        };
        Arc::get_mut(&mut pixels).unwrap().fill(value);
        encoders.submit(pixels, elapsed_ms);
    }

    #[test]
    fn frames_are_stored_in_the_order_they_were_captured() {
        let store = store(320, 200);
        let mut encoders = Encoders::new(store.clone(), thread::current());
        for at in 0..60 { submit(&mut encoders, at * 4, u32::from(at) * 10); }
        drop(encoders);
        assert_eq!(store.frame_timestamps(), (0..60).map(|at| at * 10).collect::<Vec<u32>>());
        for at in [0usize, 1, 30, 59] {
            let pixel = store.get_frame_rgb(at, 0, 0).unwrap()[0];
            assert!(pixel.abs_diff(at as u8 * 4) <= 1, "frame {at} is {pixel}");
        }
    }

    #[test]
    fn finished_frames_wait_for_the_ones_before_them() {
        let store = store(16, 16);
        let mut shelf = Shelf { store: store.clone(), next: 0, waiting: BTreeMap::new() };
        let jpeg = || Encoded::Jpeg(store.encode(&[9; 16 * 16 * 4]).unwrap());
        shelf.put(2, Encoded::Repeat, 20);
        shelf.put(1, Encoded::Failed, 10);
        assert_eq!(store.frame_count(), 0);
        shelf.put(0, jpeg(), 0);
        assert_eq!(store.frame_timestamps(), [0, 20]);
        shelf.put(3, jpeg(), 30);
        assert_eq!(store.frame_timestamps(), [0, 20, 30]);
        assert!(shelf.waiting.is_empty());
    }

    #[test]
    fn a_still_picture_is_stored_once() {
        let store = store(64, 48);
        let mut encoders = Encoders::new(store.clone(), thread::current());
        submit(&mut encoders, 80, 0);
        submit(&mut encoders, 160, 10);
        for at in 2..20 { submit(&mut encoders, 160, at * 10); }
        submit(&mut encoders, 80, 200);
        drop(encoders);
        assert_eq!(store.frame_count(), 21);
        let one = store.encode(&[80; 64 * 48 * 4]).unwrap().len() as u64;
        assert!(store.memory_usage_bytes() < one * 4, "{} bytes", store.memory_usage_bytes());
        assert!(store.get_frame_rgb(19, 0, 0).unwrap()[0].abs_diff(160) <= 1);
        assert!(store.get_frame_rgb(20, 0, 0).unwrap()[0].abs_diff(80) <= 1);
    }

    #[test]
    fn capture_runs_out_of_buffers_instead_of_piling_up_pictures() {
        let store = store(16, 16);
        let mut encoders = Encoders::new(store, thread::current());
        let mut held = Vec::new();
        while let Some(pixels) = encoders.take_buffer() { held.push(pixels); }
        assert!((3..=6).contains(&held.len()));
        encoders.return_buffer(held.pop().unwrap());
        assert!(encoders.take_buffer().is_some());
    }
}
