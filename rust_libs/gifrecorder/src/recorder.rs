//! 录制会话 — 在独立 Rust 线程中执行截屏循环
//!
//! 录制线程只抓屏，压缩交给 encoders 里的线程；宿主只调用 prepare/begin/pause/resume/stop，不碰像素。
//! 每帧的时间戳是抓取那一刻的录制时长，回放和导出都以它为准，抓慢了跳过的帧不补。

use std::sync::atomic::{AtomicBool, AtomicU8, Ordering};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex, PoisonError};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

use screen_source::FrameClock;

use crate::encoders::Encoders;
use crate::frame_source::{self, FrameSource, Notes, Prepared};
use crate::frame_store::FrameStore;

/// 录制会话状态
const SESSION_IDLE: u8 = 0;
const SESSION_RECORDING: u8 = 1;
const SESSION_PAUSED: u8 = 2;
const SESSION_STOPPED: u8 = 3;

/// 共享控制标志
struct SessionControl {
    /// 当前状态 (0=idle, 1=recording, 2=paused, 3=stopped)
    state: AtomicU8,
    /// 停止标志
    stop: AtomicBool,
    /// 暂停标志
    paused: AtomicBool,
    /// 最近一帧的截取路径 (0=尚无, 1=DXGI, 2=GDI)
    backend: AtomicU8,
    /// 录制线程已定好截取来源（DXGI 会话建好或已放弃），此后 begin 即刻开始截取
    ready: AtomicBool,
    /// 录制的时钟，每帧的时间戳出自它；还没开始抓时为空
    clock: Mutex<Option<FrameClock>>,
}

impl SessionControl {
    fn with_clock<T>(&self, act: impl FnOnce(&mut Option<FrameClock>) -> T) -> T {
        act(&mut self.clock.lock().unwrap_or_else(PoisonError::into_inner))
    }
}

/// 暂停时的兜底轮询间隔：resume()/stop() 会 unpark，正常用不到它。
/// 测试构建里调长，才分得清线程是被叫醒的还是等到了兜底。
const PAUSE_POLL: Duration = Duration::from_millis(if cfg!(test) { 1000 } else { 50 });

/// [`RecordSession::begin`] 交给录制线程的参数
struct Begin {
    store: Arc<FrameStore>,
    left: i32,
    top: i32,
    width: i32,
    height: i32,
    fps: u32,
}

/// 录制会话
pub struct RecordSession {
    control: Arc<SessionControl>,
    handle: Option<JoinHandle<()>>,
    begin: Option<Sender<Begin>>,
    store: Option<Arc<FrameStore>>,
    notes: Notes,
}

impl RecordSession {
    /// 预备录制：立即起录制线程并在其中建好 DXGI 会话，[`Self::begin`] 之后才开始截取。
    ///
    /// 建 DXGI 会话要几十到上百毫秒；录制界面一打开就预备，点录制时画面即刻开始。
    /// `prefer_dxgi` 为 false 时只用 GDI。
    pub fn prepare(prefer_dxgi: bool) -> Self {
        let control = Arc::new(SessionControl {
            state: AtomicU8::new(SESSION_IDLE),
            stop: AtomicBool::new(false),
            paused: AtomicBool::new(false),
            backend: AtomicU8::new(0),
            ready: AtomicBool::new(false),
            clock: Mutex::new(None),
        });
        let (sender, receiver) = mpsc::channel();
        let ctrl = control.clone();
        let notes = Notes::default();
        let log = notes.clone();
        let handle = thread::spawn(move || session_thread(receiver, ctrl, prefer_dxgi, log));

        Self {
            control,
            handle: Some(handle),
            begin: Some(sender),
            store: None,
            notes,
        }
    }

    /// 开始截取，每个会话只能调用一次
    ///
    /// * `store`  — 帧存储（共享 Arc）
    /// * `left`, `top` — 屏幕截取起点
    /// * `width`, `height` — 截取区域大小
    /// * `fps` — 目标帧率
    pub fn begin(
        &mut self,
        store: Arc<FrameStore>,
        left: i32,
        top: i32,
        width: i32,
        height: i32,
        fps: u32,
    ) -> Result<(), String> {
        if !frame_source::available() {
            return Err("screen recording is not available on this system".into());
        }
        let sender = self.begin.take().ok_or("recording has already begun")?;
        self.control.state.store(SESSION_RECORDING, Ordering::Release);
        sender
            .send(Begin { store: store.clone(), left, top, width, height, fps })
            .map_err(|_| "recording thread has exited".to_string())?;
        self.store = Some(store);
        Ok(())
    }

    /// 预备并立即开始录制
    pub fn start(
        store: Arc<FrameStore>,
        left: i32,
        top: i32,
        width: i32,
        height: i32,
        fps: u32,
        prefer_dxgi: bool,
    ) -> Result<Self, String> {
        let mut session = Self::prepare(prefer_dxgi);
        session.begin(store, left, top, width, height, fps)?;
        Ok(session)
    }

    /// 暂停录制
    pub fn pause(&self) {
        self.control.paused.store(true, Ordering::Release);
        self.control.state.store(SESSION_PAUSED, Ordering::Release);
        self.wake();
    }

    /// 恢复录制
    pub fn resume(&self) {
        self.control.paused.store(false, Ordering::Release);
        self.control.state.store(SESSION_RECORDING, Ordering::Release);
        self.wake();
    }

    /// 停止录制（阻塞等待线程退出）
    pub fn stop(&mut self) {
        self.control.stop.store(true, Ordering::Release);
        self.control.paused.store(false, Ordering::Release); // 解除暂停
        // 还没 begin 的线程在等参数，关掉通道让它退出
        self.begin = None;
        if let Some(h) = self.handle.take() {
            h.thread().unpark();
            let _ = h.join();
        }
        self.control.state.store(SESSION_STOPPED, Ordering::Release);
    }

    /// 录制线程在帧间和暂停时 park，状态变化后叫醒它，不必等满一个间隔
    fn wake(&self) {
        if let Some(h) = &self.handle {
            h.thread().unpark();
        }
    }

    /// 当前状态
    pub fn state(&self) -> u8 {
        self.control.state.load(Ordering::Acquire)
    }

    /// 是否正在录制
    pub fn is_recording(&self) -> bool {
        self.state() == SESSION_RECORDING
    }

    /// 是否暂停
    pub fn is_paused(&self) -> bool {
        self.state() == SESSION_PAUSED
    }

    /// 是否已停止
    pub fn is_stopped(&self) -> bool {
        let s = self.state();
        s == SESSION_STOPPED || s == SESSION_IDLE
    }

    /// 最近一帧的截取路径："dxgi"、"gdi"，尚未截到帧时为 None
    pub fn backend(&self) -> Option<&'static str> {
        match self.control.backend.load(Ordering::Acquire) {
            1 => Some("dxgi"),
            2 => Some("gdi"),
            _ => None,
        }
    }

    /// 不含暂停的录制时长，与帧的时间戳同一个时钟；还没开始抓时为 0
    pub fn elapsed(&self) -> Duration {
        self.control.with_clock(|clock| clock.as_ref().map_or(Duration::ZERO, |clock| clock.elapsed(Instant::now())))
    }

    /// 录制中抓屏方式变化的原因，每条一行；没有变化时为空
    pub fn diagnostics(&self) -> String {
        self.notes.lock().unwrap_or_else(PoisonError::into_inner).join("\n")
    }

    /// 获取 FrameStore 引用；begin 之前为 None
    pub fn store(&self) -> Option<&Arc<FrameStore>> {
        self.store.as_ref()
    }

    /// 录制线程是否已定好截取来源；之前调用 begin，第一帧要等 DXGI 会话建完
    pub fn is_ready(&self) -> bool {
        self.control.ready.load(Ordering::Acquire)
    }
}

impl Drop for RecordSession {
    fn drop(&mut self) {
        self.stop();
    }
}

/// 录制线程：先建 DXGI 会话（它绑定在创建它的线程上），再等 begin 的参数
fn session_thread(begin: Receiver<Begin>, ctrl: Arc<SessionControl>, prefer_dxgi: bool, notes: Notes) {
    let prepared = Prepared::new(prefer_dxgi);
    ctrl.ready.store(true, Ordering::Release);
    // 通道关闭说明还没开始录制就被停止了
    let Ok(Begin { store, left, top, width, height, fps }) = begin.recv() else {
        return;
    };
    match FrameSource::new(prepared, left, top, width, height, fps, notes) {
        Ok(source) => capture_loop(store, &ctrl, source, fps),
        Err(e) => {
            eprintln!("[gifrecorder] FrameSource 创建失败: {e}");
            ctrl.state.store(SESSION_STOPPED, Ordering::Release);
        }
    }
}

/// 截屏循环（在录制线程运行）
fn capture_loop(store: Arc<FrameStore>, ctrl: &SessionControl, mut source: FrameSource, fps: u32) {
    let mut encoders = Encoders::new(store, thread::current());
    ctrl.with_clock(|clock| *clock = Some(FrameClock::new(fps, Instant::now())));

    while !ctrl.stop.load(Ordering::Acquire) {
        let now = Instant::now();
        let paused = ctrl.paused.load(Ordering::Acquire);
        let (left, elapsed) = ctrl.with_clock(|clock| {
            let clock = clock.get_or_insert_with(|| FrameClock::new(fps, now));
            if paused { clock.pause(now); } else { clock.resume(now); }
            (clock.remaining(now), clock.elapsed(now))
        });
        if paused {
            thread::park_timeout(PAUSE_POLL);
            continue;
        }

        // park 而不是 sleep：stop()/pause() 会 unpark，停止不必等满一个帧间隔。
        // park 可能提前返回，所以醒来后回到循环顶部重新检查。
        if let Some(left) = left.filter(|left| *left > Duration::from_micros(500)) {
            thread::park_timeout(left);
            continue;
        }
        // 压缩跟不上时等一个缓冲空出来，空出来会 unpark
        let Some(mut pixels) = encoders.take_buffer() else {
            thread::park_timeout(Duration::from_millis(5));
            continue;
        };
        let grabbed = Arc::get_mut(&mut pixels).is_some_and(|bgra| source.grab(bgra));
        if grabbed {
            ctrl.backend.store(source.backend(), Ordering::Release);
            encoders.submit(pixels, elapsed.as_millis() as u32);
        } else {
            encoders.return_buffer(pixels);
        }
        ctrl.with_clock(|clock| clock.as_mut().map(|clock| clock.advance(Instant::now())));
    }
}

#[cfg(all(test, not(windows)))]
mod host_source_tests {
    use super::*;
    use crate::frame_source::{set_screen, ScreenGrabber};
    use crate::frame_store::RecordConfig;
    use std::sync::atomic::AtomicUsize;
    use std::sync::{Mutex, MutexGuard, PoisonError};

    // 画面来源是全局的，用到它的测试一个一个跑
    static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());

    fn alone() -> MutexGuard<'static, ()> {
        ONE_AT_A_TIME.lock().unwrap_or_else(PoisonError::into_inner)
    }

    /// 每隔一次才给出画面，放掉时记一笔
    struct EveryOther {
        calls: usize,
        closed: Arc<AtomicUsize>,
    }

    impl ScreenGrabber for EveryOther {
        fn grab(&mut self, bgra: &mut [u8]) -> bool {
            self.calls += 1;
            bgra.fill(200);
            self.calls % 2 == 1
        }
    }

    impl Drop for EveryOther {
        fn drop(&mut self) {
            self.closed.fetch_add(1, Ordering::SeqCst);
        }
    }

    fn store() -> Arc<FrameStore> {
        Arc::new(FrameStore::new(64, 48, 100, RecordConfig::default()))
    }

    #[test]
    fn recording_without_a_screen_source_fails_at_begin() {
        let _alone = alone();
        set_screen(None);
        let mut session = RecordSession::prepare(true);
        let store = store();
        assert!(session.begin(store.clone(), 0, 0, 64, 48, 10).is_err());
        assert!(session.is_stopped());
        session.stop();
        assert_eq!(store.frame_count(), 0);
    }

    #[test]
    fn frames_come_from_the_region_asked_for_until_stopped() {
        let _alone = alone();
        let closed = Arc::new(AtomicUsize::new(0));
        let asked = Arc::new(Mutex::new(None));
        let (count, region) = (closed.clone(), asked.clone());
        set_screen(Some(Arc::new(move |left, top, width, height, fps| {
            *region.lock().unwrap() = Some((left, top, width, height, fps));
            Ok(Box::new(EveryOther { calls: 0, closed: count.clone() }))
        })));
        let store = store();
        let mut session = RecordSession::prepare(false);
        session.begin(store.clone(), -30, 20, 64, 48, 100).unwrap();
        let start = Instant::now();
        while store.frame_count() < 5 && start.elapsed() < Duration::from_secs(60) {
            thread::sleep(Duration::from_millis(1));
        }
        assert_eq!(closed.load(Ordering::SeqCst), 0);
        session.stop();
        set_screen(None);

        assert_eq!(*asked.lock().unwrap(), Some((-30, 20, 64, 48, 100)));
        assert_eq!(closed.load(Ordering::SeqCst), 1);
        // 没有画面的那一拍跳过，间隔是两拍
        let times = store.frame_timestamps();
        assert!(times.len() >= 5);
        assert!(times[4] - times[0] >= 60, "{times:?}");
    }

    #[test]
    fn a_source_that_does_not_open_ends_the_recording() {
        let _alone = alone();
        set_screen(Some(Arc::new(|_, _, _, _, _| Err("no display".into()))));
        let store = store();
        let mut session = RecordSession::prepare(false);
        session.begin(store.clone(), 0, 0, 64, 48, 100).unwrap();
        let start = Instant::now();
        while !session.is_stopped() && start.elapsed() < Duration::from_secs(60) {
            thread::sleep(Duration::from_millis(1));
        }
        assert!(session.is_stopped());
        session.stop();
        set_screen(None);
        assert_eq!(store.frame_count(), 0);
    }
}

#[cfg(all(test, windows))]
mod tests {
    use super::*;
    use crate::frame_store::RecordConfig;
    use crate::spill::tests::gated;

    fn small_store(fps: u32) -> Arc<FrameStore> {
        Arc::new(FrameStore::new(64, 48, fps, RecordConfig { jpeg_quality: 80 }))
    }

    fn wait_for_frames(store: &FrameStore, count: usize) -> Duration {
        let start = Instant::now();
        while store.frame_count() < count {
            assert!(start.elapsed() < Duration::from_secs(60), "{} of {count} frames", store.frame_count());
            thread::sleep(Duration::from_millis(1));
        }
        start.elapsed()
    }

    /// 几次里最快的一次：机器忙时单独一次可能很慢，真要等的话每次都慢。
    fn quickest(enough: Duration, mut attempt: impl FnMut() -> Duration) -> Duration {
        let mut best = Duration::MAX;
        for _ in 0..5 {
            best = best.min(attempt());
            if best < enough { break; }
        }
        best
    }

    #[test]
    fn prepared_session_captures_as_soon_as_it_begins() {
        let mut session = RecordSession::prepare(true);
        // 建 DXGI 会话的耗时看机器：没有显卡的 CI 上要一秒多，没有 DXGI 的环境会放弃改用 GDI
        let setup = Instant::now();
        while !session.is_ready() && setup.elapsed() < Duration::from_secs(60) {
            thread::sleep(Duration::from_millis(5));
        }
        assert!(session.is_ready());
        assert!(!session.is_recording());

        // 1fps：开始后若没有立即截取，第一帧要等将近一整个帧间隔。看帧上记的时间，抓得慢也不影响
        let store = small_store(1);
        session.begin(store.clone(), 0, 0, 64, 48, 1).unwrap();
        wait_for_frames(&store, 1);
        session.stop();
        assert!(store.frame_timestamps()[0] < 500, "{:?}", store.frame_timestamps());
    }

    #[test]
    fn stop_does_not_wait_for_the_next_frame() {
        // 1fps 时下一帧要等将近 1 秒，stop() 应当叫醒线程而不是等它
        let enough = Duration::from_millis(300);
        let took = quickest(enough, || {
            let store = small_store(1);
            let mut session = RecordSession::start(store.clone(), 0, 0, 64, 48, 1, false).unwrap();
            wait_for_frames(&store, 1);
            let start = Instant::now();
            session.stop();
            start.elapsed()
        });
        assert!(took < enough, "stop took {took:?}");
    }

    #[test]
    fn resume_does_not_wait_for_the_pause_poll() {
        // 恢复后下一帧仍按原节拍排期；帧间隔取 10ms，测试构建的兜底轮询是 PAUSE_POLL（1s），
        // 截一帧再慢也用不了它的一半，这样测到的就是 resume() 有没有叫醒线程。
        let store = small_store(100);
        let mut session = RecordSession::start(store.clone(), 0, 0, 64, 48, 100, false).unwrap();
        wait_for_frames(&store, 1);
        let next_frame = quickest(PAUSE_POLL / 2, || {
            session.pause();
            thread::sleep(Duration::from_millis(120));
            let paused_count = store.frame_count();
            session.resume();
            wait_for_frames(&store, paused_count + 1)
        });
        session.stop();
        assert!(next_frame < PAUSE_POLL / 2, "first frame after resume took {next_frame:?}");
    }

    #[test]
    fn the_session_clock_stops_while_paused_and_dates_the_frames() {
        let store = small_store(20);
        let mut session = RecordSession::prepare(false);
        assert_eq!(session.elapsed(), Duration::ZERO);
        session.begin(store.clone(), 0, 0, 64, 48, 20).unwrap();
        wait_for_frames(&store, 3);
        session.pause();
        // 录制线程看到暂停才停表，忙的机器上不止几十毫秒。
        thread::sleep(Duration::from_millis(500));
        let held = session.elapsed();
        assert!(held > Duration::ZERO);
        thread::sleep(Duration::from_millis(300));
        assert_eq!(session.elapsed(), held);
        let before = store.frame_count();
        session.resume();
        wait_for_frames(&store, before + 2);
        session.stop();
        let times = store.frame_timestamps();
        assert!(times.windows(2).all(|pair| pair[0] < pair[1]), "{times:?}");
        // 暂停的 800 毫秒不在时间戳里。
        assert!(u128::from(times[before]) < held.as_millis() + 400, "{times:?}, held {held:?}");
    }

    #[test]
    fn pausing_while_the_disk_hangs_loses_nothing() {
        let (gate, spill) = gated(2000, u64::MAX);
        let store = Arc::new(FrameStore::with_spill(64, 48, 50, RecordConfig::default(), spill));
        let picture = |value: usize| vec![(value * 7) as u8; 64 * 48 * 4];
        let mut session = RecordSession::prepare(false);
        session.begin(store.clone(), 0, 0, 64, 48, 50).unwrap();
        wait_for_frames(&store, 2);
        // 屏幕上的画面可能一直不变，另存几帧各不相同的，让内存放不下
        for i in 0..8 { store.push_bgra(&picture(i), u32::MAX).unwrap(); }
        gate.set_stuck(true);
        store.push_bgra(&picture(8), u32::MAX).unwrap();
        gate.wait_for_stuck(1);
        session.pause();
        thread::sleep(Duration::from_millis(60));
        let paused = store.frame_count();
        session.resume();
        wait_for_frames(&store, paused + 3);
        session.pause();
        gate.set_stuck(false);
        session.resume();
        let resumed = store.frame_count();
        wait_for_frames(&store, resumed + 3);
        session.stop();
        store.spill.wait_until_written();
        assert!(store.frame_count() >= paused + 6 && store.trouble().is_none());
        let times: Vec<u32> = store.frame_timestamps().into_iter().filter(|time| *time != u32::MAX).collect();
        assert!(times.windows(2).all(|pair| pair[0] < pair[1]), "{times:?}");
        for i in 0..store.frame_count() {
            assert_eq!(store.get_frame_rgb(i, 0, 0).unwrap().len(), 64 * 48 * 3);
        }
    }

    #[test]
    fn stopping_a_prepared_session_before_it_begins_records_nothing() {
        let mut session = RecordSession::prepare(false);
        session.stop();
        assert!(session.is_stopped());
        assert!(session.store().is_none());
        assert!(session.backend().is_none());
    }

    #[test]
    fn a_session_begins_only_once() {
        let mut session = RecordSession::prepare(false);
        session.begin(small_store(10), 0, 0, 64, 48, 10).unwrap();
        assert!(session.begin(small_store(10), 0, 0, 64, 48, 10).is_err());
        session.stop();
    }

    #[test]
    fn record_session_basic() {
        let store = Arc::new(FrameStore::new(64, 48, 10, RecordConfig { jpeg_quality: 80 }));

        let mut session = RecordSession::start(
            store.clone(), 0, 0, 64, 48, 10, true,
        ).unwrap();

        assert!(session.is_recording());

        // 截取在 DXGI 会话建好或放弃之后才开始，没有显卡的 CI 上要一秒多，从第一帧起计时
        wait_for_frames(&store, 1);
        thread::sleep(Duration::from_millis(300));

        session.stop();
        assert!(session.is_stopped());

        let count = store.frame_count();
        // 第一帧加 10fps × 0.3s ≈ 4 帧
        assert!(count >= 1, "frame_count = {count}");
        assert!(count <= 6, "frame_count = {count}");
    }

    #[test]
    fn record_session_pause_resume() {
        let store = Arc::new(FrameStore::new(64, 48, 10, RecordConfig { jpeg_quality: 80 }));

        let mut session = RecordSession::start(
            store.clone(), 0, 0, 64, 48, 10, true,
        ).unwrap();

        // 从第一帧起录制 200ms，理由同 record_session_basic
        wait_for_frames(&store, 1);
        thread::sleep(Duration::from_millis(200));
        let count1 = store.frame_count();

        // 暂停 300ms
        session.pause();
        assert!(session.is_paused());
        thread::sleep(Duration::from_millis(300));
        let count_during_pause = store.frame_count();
        // 暂停信号有极短的竞争窗口，可能多抓 1 帧
        assert!(count_during_pause <= count1 + 1, "暂停期间帧数异常增长");

        // 恢复 200ms
        session.resume();
        assert!(session.is_recording());
        thread::sleep(Duration::from_millis(200));

        session.stop();
        let count_final = store.frame_count();
        assert!(count_final > count1, "恢复后应有新帧");
    }
}
