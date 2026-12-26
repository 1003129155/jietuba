use std::{borrow::Cow, ffi::c_void, mem::size_of, ptr, slice, time::{Duration, Instant}};

use hdrcapture::hdr_capture::display::Rect;
use hdrcapture::hdr_capture::{Capture as DxgiSession, Error as HdrError, RegionTexture, ToneMapping};
use windows::{
    core::Interface,
    Win32::Graphics::{
        Direct3D11::{ID3D11Device, ID3D11DeviceContext},
        Gdi::{
            BitBlt, CreateCompatibleDC, CreateDIBSection, DeleteDC, DeleteObject, GdiFlush, GetDC,
            ReleaseDC, SelectObject, BITMAPINFO, BITMAPINFOHEADER, BI_RGB, CAPTUREBLT, DIB_RGB_COLORS,
            HBITMAP, HDC, HGDIOBJ, SRCCOPY,
        },
    },
};

/// 锁屏、切换分辨率或全屏独占程序会让 DXGI 暂时不可用；隔这么久再试，期间用 GDI。
const DXGI_RETRY: Duration = Duration::from_secs(1);
/// 会话一直建不起来多半是这台电脑用不了 DXGI，而每试一次都会让录制停顿一下，所以间隔逐次加倍到这么久。
const DXGI_REOPEN_LIMIT: Duration = Duration::from_secs(30);

pub struct Config {
    /// 虚拟桌面的物理像素坐标。
    pub region: Rect,
    pub fps: u32,
    /// 为 false 时只用 GDI。
    pub prefer_dxgi: bool,
    /// 提前建好的会话；为空时按需要自己建。
    pub session: Option<DxgiSession>,
    /// GDI 抓屏是否带 CAPTUREBLT；带上时屏幕上的指针可能闪烁。
    pub capture_blt: bool,
    /// 抓屏方式变化的原因：代号和说明。
    pub report: Box<dyn Fn(&str, &str)>,
}

/// 最近一次画面由哪种方式取得。
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Backend { Dxgi, Gdi }

/// [`RegionSource::picture`] 给出的画面，下一次抓取会覆盖它。
pub enum Picture<'a> {
    /// 在请求的设备上，可以直接复制。
    Texture(RegionTexture),
    /// 紧凑的 BGRA。
    Memory(Cow<'a, [u8]>),
    /// 屏幕暂时读不到（锁屏、权限确认框），沿用上一张。
    Unchanged,
}

/// 一块屏幕区域的画面：DXGI 优先，取不到时用 GDI 顶上，DXGI 恢复后自动切回。
///
/// DXGI 的画面本来就在显存里；开启 HDR 的显示器上它还经 hdrcapture 按固定映射转成 sRGB，
/// 而 GDI 会把超出桌面白的内容逐通道截断。SDR 内容两者逐像素一致，混用时看不出接缝。
///
/// DXGI 会话绑定在创建它的线程上，只能在录制线程里建、用、释放。
pub struct RegionSource {
    screen: HDC,
    memory: HDC,
    bitmap: HBITMAP,
    previous: HGDIOBJ,
    pixels: *mut c_void,
    region: Rect,
    raster: windows::Win32::Graphics::Gdi::ROP_CODE,
    dxgi: Option<DxgiSession>,
    dxgi_paused_until: Option<Instant>,
    /// 会话还没建成时，再失败一次要隔多久；不用 DXGI 时为空。
    reopen_wait: Option<Duration>,
    /// 调用方正在用的设备；后来才建成的会话也用它，画面才能留在显存。
    shared_device: Option<(ID3D11Device, ID3D11DeviceContext)>,
    /// 到点时屏幕还没更新就略等一下：否则这一帧重复上一张，下一帧又会跳过一张。
    texture_wait: u32,
    captured: bool,
    backend: Option<Backend>,
    report: Box<dyn Fn(&str, &str)>,
}

impl RegionSource {
    pub fn new(config: Config) -> Result<Self, String> {
        let Rect { width, height, .. } = config.region;
        if width == 0 || height == 0 { return Err(format!("invalid capture size: {width}x{height}")); }
        let mut source = Self {
            screen: HDC::default(), memory: HDC::default(), bitmap: HBITMAP::default(),
            previous: HGDIOBJ::default(), pixels: ptr::null_mut(), region: config.region,
            raster: if config.capture_blt { SRCCOPY | CAPTUREBLT } else { SRCCOPY },
            dxgi: config.session.filter(|_| config.prefer_dxgi), dxgi_paused_until: None,
            reopen_wait: config.prefer_dxgi.then_some(DXGI_RETRY), shared_device: None,
            texture_wait: (1000 / config.fps.max(1) / 4).min(8), captured: false, backend: None, report: config.report,
        };
        if source.dxgi.is_none() { source.open_dxgi(); }
        unsafe {
            source.screen = GetDC(None);
            if source.screen.0.is_null() { return Err("GetDC failed".into()); }
            source.memory = CreateCompatibleDC(Some(source.screen));
            if source.memory.0.is_null() { return Err("CreateCompatibleDC failed".into()); }
            let info = BITMAPINFO {
                bmiHeader: BITMAPINFOHEADER {
                    biSize: size_of::<BITMAPINFOHEADER>() as u32,
                    biWidth: width as i32, biHeight: -(height as i32),
                    biPlanes: 1, biBitCount: 32, biCompression: BI_RGB.0,
                    ..Default::default()
                },
                ..Default::default()
            };
            source.bitmap = CreateDIBSection(Some(source.screen), &info, DIB_RGB_COLORS, &mut source.pixels, None, 0)
                .map_err(|error| format!("CreateDIBSection: {error}"))?;
            if source.pixels.is_null() { return Err("GDI allocation failed".into()); }
            let previous = SelectObject(source.memory, HGDIOBJ(source.bitmap.0));
            if previous.0.is_null() || previous.0 as isize == -1 { return Err("GDI SelectObject failed".into()); }
            source.previous = previous;
        }
        Ok(source)
    }

    pub fn backend(&self) -> Option<Backend> { self.backend }

    /// 抓屏所在的显卡设备；编码器用同一个设备，画面才不必离开显存。
    pub fn device(&self) -> Option<(ID3D11Device, ID3D11DeviceContext)> {
        self.dxgi.as_ref()?.video_device(self.region)
            .map_err(|error| (self.report)("dxgi_device", &error.to_string())).ok()
    }

    pub fn share_device(&mut self, device: ID3D11Device, context: ID3D11DeviceContext) {
        self.shared_device = Some((device, context));
    }

    /// 把画面读回内存，紧凑的 BGRA；屏幕暂时读不到而之前有过画面时为空，那一张仍在 [`Self::pixels`]。
    pub fn read(&mut self) -> Result<Option<&mut [u8]>, String> {
        let region = self.region;
        match self.try_dxgi(|dxgi| dxgi.grab_region(region, 0, ToneMapping::Static)) {
            Some(frame) if frame.bgra().len() == self.length() => {
                self.pixels().copy_from_slice(frame.bgra());
                self.backend = Some(Backend::Dxgi);
            }
            _ => match self.grab_gdi() {
                Ok(()) => {}
                Err(_) if self.captured => return Ok(None),
                Err(error) => return Err(error),
            },
        }
        self.captured = true;
        Ok(Some(self.pixels()))
    }

    /// 最近一次 [`Self::read`] 得到的画面。
    pub fn pixels(&mut self) -> &mut [u8] {
        unsafe { slice::from_raw_parts_mut(self.pixels.cast::<u8>(), self.length()) }
    }

    /// 能留在 `device` 的显存里就留着，否则经内存给出。
    pub fn picture(&mut self, device: &ID3D11Device) -> Result<Picture<'_>, String> {
        let picture = self.dxgi_picture(device);
        if picture.is_some() {
            self.backend = Some(Backend::Dxgi);
        } else if let Err(error) = self.grab_gdi() {
            return if self.captured { Ok(Picture::Unchanged) } else { Err(error) };
        }
        self.captured = true;
        Ok(match picture {
            Some(picture) => picture,
            None => Picture::Memory(Cow::Borrowed(self.pixels())),
        })
    }

    fn length(&self) -> usize { self.region.width as usize * self.region.height as usize * 4 }

    fn grab_gdi(&mut self) -> Result<(), String> {
        unsafe {
            BitBlt(self.memory, 0, 0, self.region.width as i32, self.region.height as i32,
                Some(self.screen), self.region.x, self.region.y, self.raster)
                .map_err(|error| format!("BitBlt: {error}"))?;
            if !GdiFlush().as_bool() { return Err("GdiFlush failed".into()); }
        }
        self.backend = Some(Backend::Gdi);
        Ok(())
    }

    fn dxgi_picture(&mut self, device: &ID3D11Device) -> Option<Picture<'static>> {
        let (region, wait) = (self.region, self.texture_wait);
        // 显示器换到别的显卡、或选区横跨两块显卡时，画面不在请求的设备上，经内存转一次。
        let same_device = |other: ID3D11Device| other.as_raw() == device.as_raw();
        if self.dxgi.as_ref().is_some_and(|dxgi| dxgi.video_device(region).is_ok_and(|(other, _)| same_device(other))) {
            let area = self.try_dxgi(|dxgi| match dxgi.region_texture(region, wait, ToneMapping::Static) {
                Err(HdrError::CrossAdapterRegion) => Ok(None),
                result => result.map(Some),
            })?;
            // 取帧途中可能刚重建过会话，以纹理自己的设备为准。
            if let Some(area) = area.filter(|area| unsafe { area.texture.GetDevice() }.is_ok_and(same_device)) {
                return Some(Picture::Texture(area));
            }
        }
        self.try_dxgi(|dxgi| dxgi.grab_region(region, 0, ToneMapping::Static)).map(|frame| Picture::Memory(Cow::Owned(frame.bgra)))
    }

    /// 建立会话；建不起来就排好下次再建的时间。
    fn open_dxgi(&mut self) {
        let Some(wait) = self.reopen_wait else { return };
        match DxgiSession::for_video(self.region, self.shared_device.clone()) {
            Ok(session) => self.dxgi = Some(session),
            Err(error) => {
                if self.dxgi_paused_until.is_none() { (self.report)("dxgi_unavailable", &error.to_string()); }
                self.dxgi_paused_until = Some(Instant::now() + wait);
                self.reopen_wait = Some((wait * 2).min(DXGI_REOPEN_LIMIT));
            }
        }
    }

    /// 桌面没有新的 present 就说明画面没变，会话返回的缓存帧正是当前画面。
    fn try_dxgi<T>(&mut self, grab: impl FnOnce(&mut DxgiSession) -> Result<T, HdrError>) -> Option<T> {
        if self.dxgi_paused_until.is_some_and(|until| Instant::now() < until) { return None; }
        if self.dxgi.is_none() { self.open_dxgi(); }
        match grab(self.dxgi.as_mut()?) {
            Ok(frame) => {
                if self.dxgi_paused_until.take().is_some() { (self.report)("dxgi_recovered", ""); }
                Some(frame)
            }
            // 新会话在第一次真实桌面 present 之前没有帧；这一帧用 GDI，下一帧继续试。
            Err(HdrError::InitialFrameTimeout { .. }) => None,
            Err(error) => {
                if self.dxgi_paused_until.is_none() { (self.report)("dxgi_failed", &error.to_string()); }
                self.dxgi_paused_until = Some(Instant::now() + DXGI_RETRY);
                None
            }
        }
    }
}

impl Drop for RegionSource {
    fn drop(&mut self) {
        unsafe {
            if !self.previous.0.is_null() { SelectObject(self.memory, self.previous); }
            if !self.bitmap.0.is_null() { let _ = DeleteObject(HGDIOBJ(self.bitmap.0)); }
            if !self.memory.0.is_null() { let _ = DeleteDC(self.memory); }
            if !self.screen.0.is_null() { ReleaseDC(None, self.screen); }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{cell::RefCell, rc::Rc, sync::{Mutex, MutexGuard, PoisonError}};

    const LENGTH: usize = 64 * 48 * 4;

    /// 同一进程里每块显示器只能有一个 DXGI 会话，用到它的测试轮流跑。
    fn turn() -> MutexGuard<'static, ()> {
        static DXGI: Mutex<()> = Mutex::new(());
        DXGI.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn region() -> Rect { Rect::new(0, 0, 64, 48) }

    fn source(prefer_dxgi: bool) -> RegionSource {
        RegionSource::new(Config { region: region(), fps: 30, prefer_dxgi, session: None, capture_blt: false,
            report: Box::new(|_, _| {}) }).unwrap()
    }

    /// 任何能用的设备；没有显卡的电脑上由系统的软件实现顶上。
    fn device() -> ID3D11Device {
        use windows::Win32::{Foundation::HMODULE, Graphics::Direct3D11::*, Graphics::Direct3D::*};
        [D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP].into_iter().find_map(|kind| {
            let mut device = None;
            unsafe { D3D11CreateDevice(None, kind, HMODULE::default(), D3D11_CREATE_DEVICE_BGRA_SUPPORT, None,
                D3D11_SDK_VERSION, Some(&mut device), None, None) }.ok()?;
            device
        }).unwrap()
    }

    #[test]
    fn an_empty_region_is_refused() {
        assert!(RegionSource::new(Config { region: Rect::new(0, 0, 0, 48), fps: 30, prefer_dxgi: false, session: None,
            capture_blt: false, report: Box::new(|_, _| {}) }).is_err());
    }

    #[test]
    fn gdi_alone_never_opens_a_session() {
        let mut source = source(false);
        assert_eq!(source.backend(), None);
        assert_eq!(source.read().unwrap().unwrap().len(), LENGTH);
        assert!(source.dxgi.is_none());
        assert_eq!(source.backend(), Some(Backend::Gdi));
    }

    #[test]
    fn pictures_have_the_requested_size_whichever_way_they_come() {
        let _turn = turn();
        let mut source = source(true);
        let own = source.device().map(|(device, _)| device);
        for device in own.into_iter().chain([device()]) {
            for _ in 0..3 {
                assert_eq!(source.read().unwrap().unwrap().len(), LENGTH);
                match source.picture(&device).unwrap() {
                    Picture::Texture(area) => assert_eq!(unsafe { area.texture.GetDevice() }.unwrap().as_raw(), device.as_raw()),
                    Picture::Memory(pixels) => assert_eq!(pixels.len(), LENGTH),
                    Picture::Unchanged => panic!("the screen can be read"),
                }
            }
        }
    }

    #[test]
    fn a_session_opened_beforehand_is_used() {
        let _turn = turn();
        let Ok(session) = DxgiSession::with_timeout(0) else { return };
        // 会话占着显示器，这时另建一个必然失败，所以能用上的只有它。
        let mut source = RegionSource::new(Config { region: region(), fps: 30, prefer_dxgi: true, session: Some(session),
            capture_blt: false, report: Box::new(|code, detail| panic!("{code}: {detail}")) }).unwrap();
        assert_eq!(source.read().unwrap().unwrap().len(), LENGTH);
        assert!(source.dxgi.is_some());
    }

    #[test]
    fn a_screen_that_cannot_be_read_leaves_the_last_picture() {
        let device = device();
        let mut source = source(false);
        let screen = std::mem::take(&mut source.screen);
        // 一张都没取到过就是真的录不了。
        assert!(source.read().is_err());
        assert!(source.picture(&device).is_err());
        source.screen = screen;
        source.read().unwrap().unwrap().fill(7);
        let screen = std::mem::take(&mut source.screen);
        assert!(source.read().unwrap().is_none());
        assert!(source.pixels().iter().all(|value| *value == 7));
        assert!(matches!(source.picture(&device), Ok(Picture::Unchanged)));
        source.screen = screen;
        assert!(source.read().unwrap().is_some());
    }

    #[test]
    fn a_failed_dxgi_frame_pauses_dxgi_instead_of_ending_it() {
        let _turn = turn();
        let reported = Rc::new(RefCell::new(Vec::new()));
        let mut source = source(true);
        if source.dxgi.is_none() { return; }
        let log = reported.clone();
        source.report = Box::new(move |code, _| log.borrow_mut().push(code.to_string()));
        assert!(source.try_dxgi(|_| Err::<(), _>(HdrError::NoDisplays)).is_none());
        assert!(source.try_dxgi(|_| -> Result<(), HdrError> { panic!("still paused") }).is_none());
        assert_eq!(source.read().unwrap().unwrap().len(), LENGTH);
        assert_eq!(source.backend(), Some(Backend::Gdi));
        source.dxgi_paused_until = Some(Instant::now());
        // 恢复前再失败不重复报告。
        assert!(source.try_dxgi(|_| Err::<(), _>(HdrError::NoDisplays)).is_none());
        source.dxgi_paused_until = Some(Instant::now());
        assert_eq!(source.try_dxgi(|_| Ok(7)), Some(7));
        assert!(source.dxgi_paused_until.is_none());
        assert_eq!(*reported.borrow(), ["dxgi_failed", "dxgi_recovered"]);
    }

    #[test]
    fn a_session_that_cannot_open_at_first_is_opened_later_on_the_shared_device() {
        let _turn = turn();
        // 占住这块显示器，后来的会话就真的建不起来。
        let Ok(held) = DxgiSession::for_video(region(), None) else { return };
        let (device, context) = held.video_device(region()).unwrap();
        let mut source = source(true);
        source.share_device(device.clone(), context);
        assert_eq!(source.read().unwrap().unwrap().len(), LENGTH);

        let mut waits = Vec::new();
        for _ in 0..6 {
            source.dxgi_paused_until = Some(Instant::now());
            assert!(source.try_dxgi(|_| -> Result<(), HdrError> { panic!("not open") }).is_none());
            waits.push(source.dxgi_paused_until.unwrap().duration_since(Instant::now()).as_secs_f64().round() as u64);
        }
        assert_eq!(waits, [2, 4, 8, 16, 30, 30]);

        drop(held);
        // 没到时间不去碰它。
        assert!(source.try_dxgi(|_| Ok(())).is_none());
        source.dxgi_paused_until = Some(Instant::now());
        assert_eq!(source.try_dxgi(|_| Ok(7)), Some(7));
        assert!(source.dxgi_paused_until.is_none());
        assert_eq!(source.device().unwrap().0.as_raw(), device.as_raw());
    }
}
