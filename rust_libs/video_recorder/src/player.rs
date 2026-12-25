//! 播放录好的 MP4：系统媒体引擎负责解码、声音同步、跳转和变速，
//! 画面放进一个别的进程也能显示的合成表面，不经过内存。

use std::{path::Path, sync::{atomic::{AtomicU32, Ordering::SeqCst}, Arc, Condvar, Mutex}, thread, time::{Duration, Instant}};

use windows::{
    core::{implement, Interface, BSTR, IUnknown},
    Win32::{
        Foundation::{CloseHandle, HANDLE, HMODULE, RECT, S_OK},
        Graphics::{
            Direct3D::D3D_DRIVER_TYPE_WARP, Direct3D10::ID3D10Multithread, Direct3D11::*,
            DirectComposition::DCompositionCreateSurfaceHandle,
            Dxgi::{Common::*, *},
        },
        Media::MediaFoundation::*,
        System::Com::{CoCreateInstance, CLSCTX_ALL},
    },
};

use crate::{diagnostic::diagnostic, error::{Failure, Result}, writer::{create_device, MfRuntime}};

const OPEN_TIMEOUT: Duration = Duration::from_secs(10);
/// 跳到同一张画面时引擎不一定再给出画面，报告跳转完成后最多等这么久。
const FRAME_AFTER_SEEK: Duration = Duration::from_millis(100);
/// 停着跳转后这么久还没有画面，就不会自己来了；解得慢的画面要等它到。
const FRAME_LOST: Duration = Duration::from_millis(500);
/// 跳转给出的画面不晚于目标；留 1 毫秒给时间换算的误差。
const LATE: i64 = 10_000;
const SEEK_TIMEOUT: Duration = Duration::from_secs(2);
/// 引擎只在被询问时推进播放和跳转。
const ACTIVE_INTERVAL: Duration = Duration::from_millis(2);
const IDLE_INTERVAL: Duration = Duration::from_millis(200);
/// COMPOSITIONOBJECT_ALL_ACCESS
const SURFACE_ACCESS: u32 = 3;
const TICKS: f64 = 10_000_000.0;

fn check<T>(result: windows::core::Result<T>, operation: &str) -> Result<T> {
    result.map_err(|error| Failure::new("playback", format!("{operation}: 0x{:08x}", error.code().0 as u32)))
}

fn created<T>(value: Option<T>, operation: &str) -> Result<T> {
    value.ok_or_else(|| Failure::new("playback", format!("{operation}: nothing created")))
}

/// 只保存最新的意图；来不及处理的跳转由后一次顶替。时间单位都是 100 纳秒。
#[derive(Default)]
struct Wishes {
    playing: Option<bool>,
    seek: Option<i64>,
    range: Option<(i64, i64)>,
    rate: Option<f64>,
    muted: Option<bool>,
    close: bool,
}

#[derive(Default)]
pub struct PlayerControls { wishes: Mutex<Wishes>, changed: Condvar }

impl PlayerControls {
    fn wish(&self, change: impl FnOnce(&mut Wishes)) {
        change(&mut self.wishes.lock().unwrap_or_else(|poisoned| poisoned.into_inner()));
        self.changed.notify_all();
    }
    pub fn play(&self) { self.wish(|wishes| wishes.playing = Some(true)); }
    pub fn pause(&self) { self.wish(|wishes| wishes.playing = Some(false)); }
    pub fn seek(&self, time: i64) { self.wish(|wishes| wishes.seek = Some(time)); }
    /// 只播放 `start` 到 `end` 之间（不含 `end`）的画面。
    pub fn set_range(&self, start: i64, end: i64) { self.wish(|wishes| wishes.range = Some((start, end))); }
    pub fn set_rate(&self, rate: f64) { self.wish(|wishes| wishes.rate = Some(rate)); }
    pub fn set_muted(&self, muted: bool) { self.wish(|wishes| wishes.muted = Some(muted)); }
    pub fn close(&self) { self.wish(|wishes| wishes.close = true); }

    fn take(&self) -> Wishes { std::mem::take(&mut *self.wishes.lock().unwrap_or_else(|poisoned| poisoned.into_inner())) }

    fn wait(&self) {
        let wishes = self.wishes.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
        let nothing = |wishes: &mut Wishes| !wishes.close && wishes.playing.is_none() && wishes.seek.is_none()
            && wishes.range.is_none() && wishes.rate.is_none() && wishes.muted.is_none();
        drop(self.changed.wait_timeout_while(wishes, IDLE_INTERVAL, nothing));
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum PlayerEvent {
    /// 开头的画面已经在表面上。`surface` 是本进程里的句柄值，显示它的进程要先复制过去。
    Ready { surface: usize, width: u32, height: u32, duration: i64, audio: bool },
    /// 刚放到表面上的画面的时间。
    Frame(i64),
    /// 播到了范围末尾，已经停住。
    Finished,
}

#[derive(Default)]
struct Notices { ready: AtomicU32, seeked: AtomicU32, ended: AtomicU32, failed: AtomicU32 }

#[implement(IMFMediaEngineNotify)]
struct Listener(Arc<Notices>);

impl IMFMediaEngineNotify_Impl for Listener_Impl {
    fn EventNotify(&self, event: u32, _first: usize, _second: u32) -> windows::core::Result<()> {
        let count = match MF_MEDIA_ENGINE_EVENT(event as i32) {
            MF_MEDIA_ENGINE_EVENT_CANPLAY => &self.0.ready,
            MF_MEDIA_ENGINE_EVENT_SEEKED => &self.0.seeked,
            MF_MEDIA_ENGINE_EVENT_ENDED => &self.0.ended,
            MF_MEDIA_ENGINE_EVENT_ERROR => &self.0.failed,
            _ => return Ok(()),
        };
        count.fetch_add(1, SeqCst);
        Ok(())
    }
}

/// 表面句柄要在交换链之后关闭。
struct Surface(HANDLE);
impl Drop for Surface { fn drop(&mut self) { unsafe { let _ = CloseHandle(self.0); } } }

struct Engine(IMFMediaEngineEx);
impl Drop for Engine { fn drop(&mut self) { unsafe { let _ = self.0.Shutdown(); } } }

struct Seeking { started: Instant, notices: u32, done: Option<Instant> }

/// 停着跳转要的画面，到重新播放为止。
struct Wanted { time: i64, since: Instant, stepped: bool, shown: bool }

pub struct Player {
    engine: Engine,
    notices: Arc<Notices>,
    chain: IDXGISwapChain1,
    surface: Surface,
    #[cfg(test)]
    context: ID3D11DeviceContext,
    width: u32,
    height: u32,
    duration: i64,
    audio: bool,
    range: (i64, i64),
    playing: bool,
    /// 停在范围末尾。
    finished: bool,
    ended: u32,
    seeking: Option<Seeking>,
    next_seek: Option<i64>,
    wanted: Option<Wanted>,
    #[cfg(test)]
    slow: tests::SlowDecoder,
    _runtime: MfRuntime,
}

fn software_device() -> Result<(ID3D11Device, ID3D11DeviceContext)> {
    let (mut device, mut context) = (None, None);
    check(unsafe { D3D11CreateDevice(None, D3D_DRIVER_TYPE_WARP, HMODULE::default(), D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        None, D3D11_SDK_VERSION, Some(&mut device), None, Some(&mut context)) }, "Software device")?;
    created(device.zip(context), "Software device")
}

impl Player {
    pub fn open(path: &Path) -> Result<Self> {
        let hardware = create_device().map_err(|error| diagnostic("gpu_unavailable", &error.message)).ok();
        if let Some(device) = hardware {
            match Self::open_on(path, device) {
                Ok(player) => return Ok(player),
                Err(error) => diagnostic("software_playback", &error.message),
            }
        }
        Self::open_on(path, software_device()?)
    }

    fn open_on(path: &Path, (device, context): (ID3D11Device, ID3D11DeviceContext)) -> Result<Self> {
        let runtime = MfRuntime::new()?;
        let source = path.to_str().ok_or_else(|| Failure::new("arguments", "Path is not valid Unicode"))?;
        unsafe {
            let _ = check(context.cast::<ID3D10Multithread>(), "Multithread protection")?.SetMultithreadProtected(true);
            let (mut token, mut manager) = (0, None);
            check(MFCreateDXGIDeviceManager(&mut token, &mut manager), "Device manager")?;
            let manager = created(manager, "Device manager")?;
            check(manager.ResetDevice(&device, token), "ResetDevice")?;
            // 没有播放设备时带声音打不开，改为不接声音再试一次。
            let opened = Self::start_engine(source, &manager, MF_MEDIA_ENGINE_CREATEFLAGS(0)).or_else(|error| {
                diagnostic("playback_without_sound", &error.message);
                Self::start_engine(source, &manager, MF_MEDIA_ENGINE_FORCEMUTE)
            });
            let (engine, notices) = opened?;
            let (mut width, mut height) = (0, 0);
            check(engine.0.GetNativeVideoSize(Some(&mut width), Some(&mut height)), "Video size")?;
            let duration = (engine.0.GetDuration() * TICKS).round();
            if width == 0 || height == 0 || !duration.is_finite() || duration <= 0.0 {
                return Err(Failure::new("playback", "The file has no playable video"));
            }
            let duration = duration as i64;
            let surface = Surface(check(DCompositionCreateSurfaceHandle(SURFACE_ACCESS, None), "Surface handle")?);
            let adapter = check(check(device.cast::<IDXGIDevice>(), "DXGI device")?.GetAdapter(), "Adapter")?;
            let factory: IDXGIFactoryMedia = check(adapter.GetParent(), "Media factory")?;
            let desc = DXGI_SWAP_CHAIN_DESC1 {
                Width: width, Height: height, Format: DXGI_FORMAT_B8G8R8A8_UNORM,
                SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 }, BufferUsage: DXGI_USAGE_RENDER_TARGET_OUTPUT,
                BufferCount: 2, Scaling: DXGI_SCALING_STRETCH, SwapEffect: DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
                AlphaMode: DXGI_ALPHA_MODE_IGNORE, ..Default::default()
            };
            let chain = check(factory.CreateSwapChainForCompositionSurfaceHandle(&device, Some(surface.0), &desc, None), "Swap chain")?;
            let audio = engine.0.HasAudio().as_bool();
            let player = Self {
                engine, notices, chain, surface, width, height, duration, audio, range: (0, duration),
                #[cfg(test)]
                context,
                #[cfg(test)]
                slow: Default::default(),
                playing: false, finished: false, ended: 0, seeking: None, next_seek: None, wanted: None, _runtime: runtime,
            };
            // 开头的画面先放上去；它晚到的话会被当成第一次跳转的结果。
            let started = Instant::now();
            while player.new_frame().is_none() {
                if started.elapsed() > OPEN_TIMEOUT { return Err(Failure::new("playback", "The first picture did not arrive")); }
                thread::sleep(ACTIVE_INTERVAL);
            }
            player.transfer()?;
            player.present()?;
            Ok(player)
        }
    }

    unsafe fn start_engine(source: &str, manager: &IMFDXGIDeviceManager, flags: MF_MEDIA_ENGINE_CREATEFLAGS) -> Result<(Engine, Arc<Notices>)> {
        let notices = Arc::new(Notices::default());
        let listener: IMFMediaEngineNotify = Listener(notices.clone()).into();
        let mut attributes = None;
        check(MFCreateAttributes(&mut attributes, 3), "Engine attributes")?;
        let attributes = created(attributes, "Engine attributes")?;
        check(attributes.SetUnknown(&MF_MEDIA_ENGINE_DXGI_MANAGER, &check(manager.cast::<IUnknown>(), "Device manager")?), "Engine device")?;
        check(attributes.SetUnknown(&MF_MEDIA_ENGINE_CALLBACK, &check(listener.cast::<IUnknown>(), "Engine listener")?), "Engine listener")?;
        check(attributes.SetUINT32(&MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM.0 as u32), "Engine format")?;
        let factory: IMFMediaEngineClassFactory = check(CoCreateInstance(&CLSID_MFMediaEngineClassFactory, None, CLSCTX_ALL), "Media engine")?;
        let engine = check(factory.CreateInstance(flags.0 as u32, &attributes), "Media engine")?;
        let engine = Engine(check(engine.cast::<IMFMediaEngineEx>(), "Media engine")?);
        check(engine.0.SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC), "Preload")?;
        check(engine.0.SetSource(&BSTR::from(source)), "Open the video")?;
        let started = Instant::now();
        while notices.ready.load(SeqCst) == 0 {
            if notices.failed.load(SeqCst) > 0 {
                let code = engine.0.GetError().map(|error| (error.GetErrorCode(), error.GetExtendedErrorCode()));
                return Err(Failure::new("playback", format!("Cannot open the video: {code:?}")));
            }
            if started.elapsed() > OPEN_TIMEOUT { return Err(Failure::new("playback", "Opening the video timed out")); }
            thread::sleep(ACTIVE_INTERVAL);
        }
        Ok((engine, notices))
    }

    /// 在当前线程播放到要求关闭为止；`emit` 出错时结束。
    pub fn run(&mut self, controls: &PlayerControls, emit: &mut dyn FnMut(PlayerEvent) -> Result<()>) -> Result<()> {
        emit(PlayerEvent::Ready { surface: self.surface.0.0 as usize, width: self.width, height: self.height,
            duration: self.duration, audio: self.audio })?;
        while self.step(controls, emit)? {
            if self.playing || self.seeking.is_some() || self.waiting() { thread::sleep(ACTIVE_INTERVAL); } else { controls.wait(); }
        }
        Ok(())
    }

    /// 要求关闭时返回 false。
    fn step(&mut self, controls: &PlayerControls, emit: &mut dyn FnMut(PlayerEvent) -> Result<()>) -> Result<bool> {
        let wishes = controls.take();
        if wishes.close { return Ok(false); }
        self.follow(wishes)?;
        self.advance(emit)?;
        if self.notices.failed.load(SeqCst) > 0 { return Err(Failure::new("playback", "The video cannot be played any further")); }
        Ok(true)
    }

    fn follow(&mut self, wishes: Wishes) -> Result<()> {
        let engine = &self.engine.0;
        unsafe {
            if let Some(muted) = wishes.muted { check(engine.SetMuted(muted), "Mute")?; }
            if let Some(rate) = wishes.rate {
                // 每次开始播放都回到默认速度。
                check(engine.SetDefaultPlaybackRate(rate), "Default speed")?;
                check(engine.SetPlaybackRate(rate), "Speed")?;
            }
        }
        if let Some((start, end)) = wishes.range {
            let start = start.clamp(0, self.duration - 1);
            self.range = (start, end.clamp(start + 1, self.duration));
        }
        if let Some(time) = wishes.seek { self.next_seek = Some(time.clamp(self.range.0, self.range.1 - 1)); }
        match wishes.playing {
            Some(true) if !self.playing => {
                if self.next_seek.is_none() && self.seeking.is_none() && self.finished { self.next_seek = Some(self.range.0); }
                self.ended = self.notices.ended.load(SeqCst);
                self.playing = true;
                if self.next_seek.is_none() && self.seeking.is_none() {
                    self.wanted = None;
                    check(unsafe { self.engine.0.Play() }, "Play")?;
                }
            }
            Some(false) if self.playing => {
                self.playing = false;
                check(unsafe { self.engine.0.Pause() }, "Pause")?;
            }
            _ => {}
        }
        if self.seeking.is_none() { self.begin_seek()?; }
        Ok(())
    }

    fn begin_seek(&mut self) -> Result<()> {
        let Some(time) = self.next_seek.take() else { return Ok(()); };
        self.finished = false;
        unsafe {
            // 引擎一直报告同一张新画面，直到它被取走；留着会被当成跳转后的画面。
            if self.new_frame().is_some() { self.transfer()?; }
            // 跳转期间不放，免得先出一段声音。
            check(self.engine.0.Pause(), "Pause")?;
            let notices = self.notices.seeked.load(SeqCst);
            check(self.engine.0.SetCurrentTimeEx(time as f64 / TICKS, MF_MEDIA_ENGINE_SEEK_MODE_NORMAL), "Seek")?;
            self.seeking = Some(Seeking { started: Instant::now(), notices, done: None });
            self.wanted = Some(Wanted { time, since: Instant::now(), stepped: false, shown: false });
        }
        Ok(())
    }

    fn waiting(&self) -> bool { self.wanted.as_ref().is_some_and(|wanted| !wanted.shown) }

    fn advance(&mut self, emit: &mut dyn FnMut(PlayerEvent) -> Result<()>) -> Result<()> {
        if let Some(time) = self.new_frame() {
            self.transfer()?;
            if self.playing && self.seeking.is_none() && time >= self.range.1 { return self.finish(emit); }
            if let Some(wanted) = &mut self.wanted {
                // 停下前解出的画面可能晚到，走一帧也可能走过头，都不是要的那张。
                let late = time > wanted.time + LATE;
                wanted.shown |= !late || wanted.stepped;
                if late { return Ok(()); }
            }
            self.present()?;
            emit(PlayerEvent::Frame(time))?;
        }
        let arrived = !self.waiting();
        if let Some(seeking) = &mut self.seeking {
            if seeking.done.is_none() && self.notices.seeked.load(SeqCst) != seeking.notices { seeking.done = Some(Instant::now()); }
            let settled = seeking.done.is_some_and(|done| arrived || done.elapsed() > FRAME_AFTER_SEEK);
            if settled || seeking.started.elapsed() > SEEK_TIMEOUT {
                self.seeking = None;
                if self.next_seek.is_some() { return self.begin_seek(); }
                if self.playing {
                    self.wanted = None;
                    self.ended = self.notices.ended.load(SeqCst);
                    check(unsafe { self.engine.0.Play() }, "Play")?;
                }
            }
        } else if self.playing && self.notices.ended.load(SeqCst) != self.ended {
            return self.finish(emit);
        } else if let Some(wanted) = self.wanted.as_mut().filter(|wanted| !wanted.shown && wanted.since.elapsed() > FRAME_LOST) {
            if wanted.stepped { wanted.shown = true; return Ok(()); }
            // 慢的机器上停着跳转后引擎有时一直不给画面，走一帧才拿得到。播放中不能走：之后画面会跳过一段。
            (wanted.stepped, wanted.since) = (true, Instant::now());
            check(unsafe { self.engine.0.FrameStep(true) }, "Step")?;
        }
        Ok(())
    }

    fn finish(&mut self, emit: &mut dyn FnMut(PlayerEvent) -> Result<()>) -> Result<()> {
        self.playing = false;
        self.finished = true;
        check(unsafe { self.engine.0.Pause() }, "Pause")?;
        emit(PlayerEvent::Finished)
    }

    /// 有还没取走的画面时返回它的时间；没有新画面是 S_FALSE，包装后的函数分不出来。
    fn new_frame(&self) -> Option<i64> {
        let mut time = 0;
        let result = unsafe { (Interface::vtable(&self.engine.0).base__.OnVideoStreamTick)(Interface::as_raw(&self.engine.0), &mut time) };
        let time = (result == S_OK).then_some(time);
        #[cfg(test)]
        let time = self.slow.deliver(time);
        time
    }

    fn present(&self) -> Result<()> { check(unsafe { self.chain.Present(0, DXGI_PRESENT(0)) }.ok(), "Present") }

    fn transfer(&self) -> Result<()> {
        let area = RECT { left: 0, top: 0, right: self.width as i32, bottom: self.height as i32 };
        unsafe {
            let buffer: ID3D11Texture2D = check(self.chain.GetBuffer(0), "Back buffer")?;
            check(self.engine.0.TransferVideoFrame(&buffer, None, &area, None), "Take a frame")
        }
    }
}

#[cfg(test)]
mod tests {
    use std::{cell::RefCell, collections::VecDeque};
    use super::*;
    use crate::test_video::{frame_time, read_picture, write, TestFile, HEIGHT, WIDTH};

    impl Player {
        /// 刚送去显示的画面。
        fn shown(&self) -> Vec<u8> {
            unsafe {
                let front: ID3D11Texture2D = self.chain.GetBuffer(1).unwrap();
                let device = self.context.GetDevice().unwrap();
                let (mut desc, mut copy) = (D3D11_TEXTURE2D_DESC::default(), None);
                front.GetDesc(&mut desc);
                desc = D3D11_TEXTURE2D_DESC { Usage: D3D11_USAGE_STAGING, BindFlags: 0, MiscFlags: 0,
                    CPUAccessFlags: D3D11_CPU_ACCESS_READ.0 as u32, ..desc };
                device.CreateTexture2D(&desc, None, Some(&mut copy)).unwrap();
                let copy = copy.unwrap();
                self.context.CopyResource(&copy, &front);
                let mut mapped = D3D11_MAPPED_SUBRESOURCE::default();
                self.context.Map(&copy, 0, D3D11_MAP_READ, 0, Some(&mut mapped)).unwrap();
                let pixels = (0..HEIGHT).flat_map(|row| std::slice::from_raw_parts(
                    mapped.pData.cast::<u8>().add((row * mapped.RowPitch) as usize), WIDTH as usize * 4).to_vec()).collect();
                self.context.Unmap(&copy, 0);
                pixels
            }
        }
    }

    /// 每张画面都晚到 `delay`。
    #[derive(Default)]
    pub struct SlowDecoder { delay: Duration, kept: RefCell<VecDeque<(Instant, i64)>> }
    impl SlowDecoder {
        pub fn deliver(&self, time: Option<i64>) -> Option<i64> {
            let mut kept = self.kept.borrow_mut();
            kept.extend(time.map(|time| (Instant::now(), time)));
            let due = kept.front().is_some_and(|(arrived, _)| arrived.elapsed() >= self.delay);
            if due { kept.pop_front().map(|(_, time)| time) } else { None }
        }
    }

    struct Played { frames: Vec<(i64, Instant)>, finished: bool }

    /// 推进到 `until` 说够了为止，每张画面都核对编号和时间对得上。
    fn play(player: &mut Player, controls: &PlayerControls, until: impl Fn(&Played, &Player) -> bool) -> Played {
        let (mut seen, started) = (Played { frames: vec![], finished: false }, Instant::now());
        loop {
            assert!(started.elapsed() < Duration::from_secs(20), "{:?}", seen.frames);
            let before = seen.frames.len();
            assert!(player.step(controls, &mut |event| {
                match event {
                    PlayerEvent::Frame(time) => seen.frames.push((time, Instant::now())),
                    PlayerEvent::Finished => seen.finished = true,
                    PlayerEvent::Ready { .. } => panic!("ready twice"),
                }
                Ok(())
            }).unwrap());
            if seen.frames.len() > before {
                let time = seen.frames.last().unwrap().0;
                let (number, worst) = read_picture(&player.shown());
                assert!((time - frame_time(number)).abs() < 2000 && worst < 12, "{time} shows {number}, colour off by {worst}");
            }
            if until(&seen, player) { return seen; }
            thread::sleep(ACTIVE_INTERVAL);
        }
    }

    fn opened(name: &str, frames: u32, audio: bool) -> (TestFile, Player) {
        let runtime = MfRuntime::new().unwrap();
        let file = TestFile::new(name);
        write(file.path(), frames, audio);
        let player = Player::open(file.path()).unwrap();
        drop(runtime);
        (file, player)
    }

    fn settled(player: &Player) -> bool { player.seeking.is_none() && player.next_seek.is_none() && !player.waiting() }

    #[test]
    fn it_plays_the_range_to_its_end_and_starts_over() {
        let (_file, mut player) = opened("play-range", 60, true);
        assert_eq!((player.width, player.height, player.audio), (WIDTH, HEIGHT, true));
        assert!((player.duration - frame_time(60)).abs() < 500_000, "{}", player.duration);
        let controls = PlayerControls::default();
        controls.set_muted(true);
        controls.set_range(frame_time(10), frame_time(40));
        // 慢的机器上开头那张可能来不及给出。
        let starts = |seen: &Played| (frame_time(10)..=frame_time(11)).contains(&seen.frames[0].0);
        for _ in 0..2 {
            controls.seek(0);
            controls.play();
            let seen = play(&mut player, &controls, |seen, _| seen.finished);
            assert!(starts(&seen), "{:?}", seen.frames);
            assert!(seen.frames.iter().all(|(time, _)| *time < frame_time(40)));
            assert!(seen.frames.len() >= 25 && seen.frames.last().unwrap().0 >= frame_time(38), "{:?}", seen.frames);
        }
        // 停在末尾时直接按播放，从范围开头重来。
        controls.play();
        let again = play(&mut player, &controls, |seen, _| !seen.frames.is_empty());
        assert!(starts(&again), "{:?}", again.frames);
    }

    #[test]
    fn seeking_lands_on_the_picture_and_the_last_wish_wins() {
        let (_file, mut player) = opened("play-seek", 90, false);
        assert_eq!(read_picture(&player.shown()).0, 0);
        let controls = PlayerControls::default();
        for number in [50, 3, 89, 88, 0, 45, 45] {
            controls.seek(frame_time(number));
            play(&mut player, &controls, |_, player| settled(player));
            assert_eq!(read_picture(&player.shown()).0, number);
        }
        for number in 10..80 {
            controls.seek(frame_time(number));
            player.step(&controls, &mut |_| Ok(())).unwrap();
        }
        play(&mut player, &controls, |_, player| settled(player));
        assert_eq!(read_picture(&player.shown()).0, 79);
        // 停着时不会自己走。
        let idle = Instant::now();
        assert!(play(&mut player, &controls, |_, _| idle.elapsed() > Duration::from_millis(200)).frames.is_empty());
    }

    #[test]
    fn the_speed_holds_through_pauses_and_seeks() {
        let (_file, mut player) = opened("play-speed", 150, false);
        let controls = PlayerControls::default();
        let measured = |seen: &Played| {
            let (first, last) = (seen.frames[2], seen.frames[seen.frames.len() - 1]);
            (last.0 - first.0) as f64 / TICKS / (last.1 - first.1).as_secs_f64()
        };
        for rate in [2.0, 0.5] {
            controls.set_rate(rate);
            controls.seek(frame_time(20));
            controls.play();
            let from = Instant::now();
            let seen = play(&mut player, &controls, |_, _| from.elapsed() > Duration::from_millis(900));
            assert!((measured(&seen) / rate - 1.0).abs() < 0.2, "{rate}: {}", measured(&seen));
            controls.pause();
            play(&mut player, &controls, |_, player| !player.playing);
        }
    }

    #[test]
    fn a_picture_that_comes_late_still_lands() {
        let (_file, mut player) = opened("play-late", 90, false);
        player.slow.delay = Duration::from_millis(250);
        let controls = PlayerControls::default();
        for number in [50, 3, 89, 88, 0] {
            controls.seek(frame_time(number));
            play(&mut player, &controls, |_, player| settled(player));
            assert_eq!(read_picture(&player.shown()).0, number);
        }
    }

    #[test]
    fn it_plays_without_a_graphics_card() {
        let _runtime = MfRuntime::new().unwrap();
        let file = TestFile::new("play-software");
        write(file.path(), 30, true);
        let mut player = Player::open_on(file.path(), software_device().unwrap()).unwrap();
        let controls = PlayerControls::default();
        controls.set_muted(true);
        controls.play();
        assert!(play(&mut player, &controls, |seen, _| seen.finished).frames.len() > 10);
        controls.seek(frame_time(12));
        play(&mut player, &controls, |_, player| settled(player));
        assert_eq!(read_picture(&player.shown()).0, 12);
    }

    #[test]
    fn closing_ends_a_run_and_a_bad_file_does_not_open() {
        let (_file, mut player) = opened("play-close", 30, false);
        let controls = Arc::new(PlayerControls::default());
        let mut sizes = vec![];
        player.run(&controls, &mut |event| {
            match event {
                PlayerEvent::Ready { surface, width, height, .. } => { assert!(surface != 0); sizes.push((width, height)); controls.play(); }
                _ => {
                    let controls = controls.clone();
                    thread::spawn(move || controls.close());
                }
            }
            Ok(())
        }).unwrap();
        assert_eq!(sizes, [(WIDTH, HEIGHT)]);
        let _runtime = MfRuntime::new().unwrap();
        let broken = TestFile::new("play-broken");
        std::fs::write(broken.path(), b"not a video").unwrap();
        assert_eq!(Player::open(broken.path()).err().unwrap().code, "playback");
    }
}
