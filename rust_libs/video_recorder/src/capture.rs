use std::{ffi::c_void, mem::size_of, ptr, slice, time::{Duration, Instant}};

use hdrcapture::hdr_capture::display::Rect;
use hdrcapture::hdr_capture::{Capture as DxgiSession, Error as HdrError, ToneMapping};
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

use crate::{canvas::Canvas, cursor::{visible_cursor, CursorImage}, diagnostic::diagnostic,
    error::{Failure, Result}, options::Options};

/// 锁屏、切换分辨率或全屏独占程序会让 DXGI 暂时不可用；隔这么久再试，期间用 GDI。
const DXGI_RETRY: Duration = Duration::from_secs(1);
/// 会话一直建不起来多半是这台电脑用不了 DXGI，而每试一次都会让录制停顿一下，所以间隔逐次加倍到这么久。
const DXGI_REOPEN_LIMIT: Duration = Duration::from_secs(30);

/// 抓取录制区域，画面留在显存（`grab_to`）或读回一张可复用的 BGRA DIB（`grab`）。
///
/// DXGI 的画面本来就在显存里；开启 HDR 的显示器上它还经 hdrcapture 按固定映射转成 sRGB，
/// 而 GDI 会把超出桌面白的内容逐通道截断。SDR 内容两者逐像素一致，混用时看不出接缝。
pub struct Capture {
    screen: HDC,
    memory: HDC,
    bitmap: HBITMAP,
    previous: HGDIOBJ,
    pixels: *mut c_void,
    width: u32,
    height: u32,
    /// DXGI 会话绑定在创建它的线程上，只能在录制线程里建、用、释放。
    dxgi: Option<DxgiSession>,
    dxgi_paused_until: Option<Instant>,
    /// 会话还没建成时，再失败一次要隔多久；不用 DXGI 时为空。
    reopen_wait: Option<Duration>,
    /// 画布的设备；后来才建成的会话也用它，画面才能留在显存。
    canvas_device: Option<(ID3D11Device, ID3D11DeviceContext)>,
    region: Rect,
    fps: u32,
    /// 已经取到过画面；锁屏和权限确认框期间两种抓屏都会失败，这时沿用上一张。
    captured: bool,
}

impl Capture {
    pub fn new(options: &Options) -> Result<Self> {
        let mut capture = Self {
            screen: HDC::default(), memory: HDC::default(), bitmap: HBITMAP::default(),
            previous: HGDIOBJ::default(), pixels: ptr::null_mut(),
            width: options.width, height: options.height,
            dxgi: None, dxgi_paused_until: None, canvas_device: None,
            reopen_wait: (options.prefer_dxgi && !options.synthetic).then_some(DXGI_RETRY),
            region: Rect::new(options.x, options.y, options.width, options.height), fps: options.fps, captured: false,
        };
        capture.open_dxgi();
        unsafe {
            capture.screen = GetDC(None);
            if capture.screen.0.is_null() {
                return Err(Failure::new("capture", "GetDC failed"));
            }
            capture.memory = CreateCompatibleDC(Some(capture.screen));
            if capture.memory.0.is_null() {
                return Err(Failure::new("capture", "CreateCompatibleDC failed"));
            }
            let info = BITMAPINFO {
                bmiHeader: BITMAPINFOHEADER {
                    biSize: size_of::<BITMAPINFOHEADER>() as u32,
                    biWidth: options.width as i32, biHeight: -(options.height as i32),
                    biPlanes: 1, biBitCount: 32, biCompression: BI_RGB.0,
                    ..Default::default()
                },
                ..Default::default()
            };
            capture.bitmap = CreateDIBSection(Some(capture.screen), &info, DIB_RGB_COLORS,
                &mut capture.pixels, None, 0)
                .map_err(|error| Failure::new("capture", format!("CreateDIBSection: {error}")))?;
            if capture.pixels.is_null() {
                return Err(Failure::new("capture", "GDI allocation failed"));
            }
            let previous = SelectObject(capture.memory, HGDIOBJ(capture.bitmap.0));
            if previous.0.is_null() || previous.0 as isize == -1 {
                return Err(Failure::new("capture", "GDI SelectObject failed"));
            }
            capture.previous = previous;
        }
        Ok(capture)
    }

    /// 抓屏所在的显卡设备；画布和编码器用同一个设备，画面才不必离开显存。
    pub fn device(&self) -> Option<(ID3D11Device, ID3D11DeviceContext)> {
        self.dxgi.as_ref()?.video_device(self.region)
            .map_err(|error| diagnostic("dxgi_device", &error.to_string())).ok()
    }

    pub fn share_device(&mut self, device: ID3D11Device, context: ID3D11DeviceContext) {
        self.canvas_device = Some((device, context));
    }

    /// 把当前画面连同指针放进显存里的画布。
    pub fn grab_to(&mut self, canvas: &mut Canvas, options: &Options, frame: u64) -> Result<()> {
        self.check_size(options)?;
        if options.synthetic {
            canvas.upload(self.synthetic(options, frame))?;
        } else {
            if !self.copy_dxgi(canvas)? {
                let captured = self.captured;
                match self.grab_gdi(options) {
                    Ok(pixels) => canvas.upload(pixels)?,
                    Err(_) if captured => return Ok(()),
                    Err(error) => return Err(error),
                }
            }
            self.captured = true;
            if options.cursor {
                if let Some((image, x, y)) = visible_cursor() { canvas.draw_cursor(image, x - options.x, y - options.y)?; }
            }
        }
        Ok(())
    }

    /// 把当前画面连同指针读回内存，供软件编码使用。
    pub fn grab(&mut self, options: &Options, frame: u64) -> Result<&[u8]> {
        self.check_size(options)?;
        if options.synthetic { return Ok(self.synthetic(options, frame)); }
        let region = self.region;
        match self.try_dxgi(|dxgi| dxgi.grab_region(region, 0, ToneMapping::Static)) {
            Some(frame) if frame.bgra().len() == self.length() => self.pixels_mut().copy_from_slice(frame.bgra()),
            _ => {
                let result = self.grab_gdi(options).map(|_| ());
                if result.is_err() && self.captured { return Ok(self.pixels_mut()); }
                result?;
            }
        }
        self.captured = true;
        if options.cursor {
            if let Some((image, x, y)) = visible_cursor() {
                let width = self.width;
                blend_cursor(self.pixels_mut(), width, &image, x - options.x, y - options.y);
            }
        }
        Ok(self.pixels_mut())
    }

    fn check_size(&self, options: &Options) -> Result<()> {
        if self.width == options.width && self.height == options.height { return Ok(()); }
        Err(Failure::new("capture", "Capture dimensions changed"))
    }

    fn length(&self) -> usize { self.width as usize * self.height as usize * 4 }

    fn pixels_mut(&mut self) -> &mut [u8] {
        unsafe { slice::from_raw_parts_mut(self.pixels.cast::<u8>(), self.length()) }
    }

    fn synthetic(&mut self, options: &Options, frame: u64) -> &[u8] {
        let (width, height) = (self.width, self.height);
        fill_synthetic(self.pixels_mut(), width, height, frame, options.synthetic_medium);
        self.pixels_mut()
    }

    fn grab_gdi(&mut self, options: &Options) -> Result<&[u8]> {
        unsafe {
            BitBlt(self.memory, 0, 0, self.width as i32, self.height as i32,
                Some(self.screen), options.x, options.y, SRCCOPY | CAPTUREBLT)
                .map_err(|error| Failure::new("capture", format!("BitBlt: {error}")))?;
            if !GdiFlush().as_bool() { return Err(Failure::new("capture", "GdiFlush failed")); }
        }
        Ok(self.pixels_mut())
    }

    /// 用 DXGI 更新画布；本帧没取到时返回 false，由调用方用 GDI 顶上。
    fn copy_dxgi(&mut self, canvas: &Canvas) -> Result<bool> {
        let region = self.region;
        // 显示器换到别的显卡、或选区横跨两块显卡时，画面不在画布的设备上，经内存转一次。
        let on_canvas_device = self.dxgi.as_ref().is_some_and(|dxgi| dxgi.video_device(region)
            .is_ok_and(|(device, _)| device.as_raw() == canvas.device().as_raw()));
        if on_canvas_device {
            // 到点时屏幕还没更新就略等一下：否则这一帧重复上一张，下一帧又会跳过一张。
            let wait = (1000 / self.fps / 4).min(8);
            match self.try_dxgi(|dxgi| match dxgi.region_texture(region, wait, ToneMapping::Static) {
                Err(HdrError::CrossAdapterRegion) => Ok(None),
                result => result.map(Some),
            }) {
                None => return Ok(false),
                // 取帧途中可能刚重建过会话，以纹理自己的设备为准。
                Some(Some(area)) if unsafe { area.texture.GetDevice() }.is_ok_and(|device| device.as_raw() == canvas.device().as_raw()) => {
                    canvas.copy_from(&area.texture, area.x, area.y);
                    return Ok(true);
                }
                Some(_) => {}
            }
        }
        match self.try_dxgi(|dxgi| dxgi.grab_region(region, 0, ToneMapping::Static)) {
            Some(frame) => canvas.upload(frame.bgra()).map(|()| true),
            None => Ok(false),
        }
    }

    /// 建立会话；建不起来就排好下次再建的时间。
    fn open_dxgi(&mut self) {
        let Some(wait) = self.reopen_wait else { return };
        match DxgiSession::for_video(self.region, self.canvas_device.clone()) {
            Ok(session) => self.dxgi = Some(session),
            Err(error) => {
                if self.dxgi_paused_until.is_none() { diagnostic("dxgi_unavailable", &error.to_string()); }
                self.dxgi_paused_until = Some(Instant::now() + wait);
                self.reopen_wait = Some((wait * 2).min(DXGI_REOPEN_LIMIT));
            }
        }
    }

    /// 桌面没有新的 present 就说明画面没变，会话返回的缓存帧正是当前画面。
    fn try_dxgi<T>(&mut self, grab: impl FnOnce(&mut DxgiSession) -> std::result::Result<T, HdrError>) -> Option<T> {
        if self.dxgi_paused_until.is_some_and(|until| Instant::now() < until) { return None; }
        if self.dxgi.is_none() { self.open_dxgi(); }
        match grab(self.dxgi.as_mut()?) {
            Ok(frame) => {
                if self.dxgi_paused_until.take().is_some() { diagnostic("dxgi_recovered", ""); }
                Some(frame)
            }
            // 新会话在第一次真实桌面 present 之前没有帧；这一帧用 GDI，下一帧继续试。
            Err(HdrError::InitialFrameTimeout { .. }) => None,
            Err(error) => {
                if self.dxgi_paused_until.is_none() { diagnostic("dxgi_failed", &error.to_string()); }
                self.dxgi_paused_until = Some(Instant::now() + DXGI_RETRY);
                None
            }
        }
    }
}

/// 与画布上的指针混合同一公式，超出画面的部分跳过。
fn blend_cursor(pixels: &mut [u8], width: u32, image: &CursorImage, x: i32, y: i32) {
    let height = pixels.len() as i64 / 4 / i64::from(width);
    for (at, (black, white)) in image.on_black.chunks_exact(4).zip(image.on_white.chunks_exact(4)).enumerate() {
        let column = i64::from(x) + at as i64 % i64::from(image.width);
        let row = i64::from(y) + at as i64 / i64::from(image.width);
        if column < 0 || column >= i64::from(width) || row < 0 || row >= height { continue; }
        let start = (row * i64::from(width) + column) as usize * 4;
        for channel in 0..3 {
            let below = u32::from(pixels[start + channel]);
            pixels[start + channel] = ((u32::from(black[channel]) * (255 - below) + u32::from(white[channel]) * below + 127) / 255) as u8;
        }
    }
}

impl Drop for Capture {
    fn drop(&mut self) {
        unsafe {
            // 必须先恢复原 GDI 对象，再删除仍可能被 DC 引用的 DIB。
            if !self.previous.0.is_null() { SelectObject(self.memory, self.previous); }
            if !self.bitmap.0.is_null() { let _ = DeleteObject(HGDIOBJ(self.bitmap.0)); }
            if !self.memory.0.is_null() { let _ = DeleteDC(self.memory); }
            if !self.screen.0.is_null() { ReleaseDC(None, self.screen); }
        }
    }
}

fn fill_synthetic(destination: &mut [u8], width: u32, height: u32, frame: u64, medium: bool) {
    let box_width = width / 2;
    let box_height = height / 2;
    let box_x = (frame.wrapping_mul(3) % u64::from(width - box_width + 1)) as u32;
    let box_y = (frame.wrapping_mul(2) % u64::from(height - box_height + 1)) as u32;
    for y in 0..height {
        for x in 0..width {
            let index = (y as usize * width as usize + x as usize) * 4;
            destination[index] = if (u64::from(x / 64 + y / 64) + frame / 4) & 1 != 0 { 200 } else { 40 };
            destination[index + 1] = u64::from(y).wrapping_add(frame.wrapping_mul(2)) as u8;
            destination[index + 2] = u64::from(x).wrapping_add(frame.wrapping_mul(3)) as u8;
            destination[index + 3] = 255;
            if medium {
                // 静态面板叠加移动细节，像素与原测试后端保持一致。
                let inside = x >= box_x && x < box_x + box_width && y >= box_y && y < box_y + box_height;
                if inside {
                    destination[index] = u64::from((x - box_x) / 4).wrapping_add(frame) as u8;
                    destination[index + 1] = u64::from((y - box_y) / 4).wrapping_add(frame) as u8;
                    destination[index + 2] = (40 + (((x - box_x) / 32 + (y - box_y) / 32) & 1) * 100) as u8;
                } else {
                    destination[index] = (220 + ((x / 80 + y / 80) & 1) * 12) as u8;
                    destination[index + 1] = 232;
                    destination[index + 2] = 230;
                }
            }
        }
    }
}

/// BT.601、limited range；每个 2×2 像素块平均色度后交错写入 NV12。
pub fn bgra_to_nv12(source: &[u8], destination: &mut [u8], width: u32, height: u32) -> Result<()> {
    let pixels = (width as usize).checked_mul(height as usize);
    let Some(pixels) = pixels.filter(|pixels| pixels.checked_mul(4).is_some()) else {
        return Err(Failure::new("encoding", "Video dimensions exceed addressable memory"));
    };
    if width == 0 || height == 0 || width & 1 != 0 || height & 1 != 0
        || source.len() != pixels * 4 || destination.len() != pixels * 3 / 2 {
        return Err(Failure::new("encoding", "Invalid BGRA or NV12 frame dimensions"));
    }
    let width = width as usize;
    let height = height as usize;
    let (luma, chroma) = destination.split_at_mut(pixels);
    for y in (0..height).step_by(2) {
        for x in (0..width).step_by(2) {
            let mut sum_u = 0;
            let mut sum_v = 0;
            for dy in 0..2 {
                for dx in 0..2 {
                    let at = (y + dy) * width + x + dx;
                    let index = at * 4;
                    let b = i32::from(source[index]);
                    let g = i32::from(source[index + 1]);
                    let r = i32::from(source[index + 2]);
                    luma[at] = (((66 * r + 129 * g + 25 * b + 128) >> 8) + 16).clamp(0, 255) as u8;
                    sum_u += ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
                    sum_v += ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
                }
            }
            chroma[y / 2 * width + x] = ((sum_u + 2) / 4).clamp(0, 255) as u8;
            chroma[y / 2 * width + x + 1] = ((sum_v + 2) / 4).clamp(0, 255) as u8;
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// 同一进程里每块显示器只能有一个 DXGI 会话，用到它的测试轮流跑。
    static DXGI: std::sync::Mutex<()> = std::sync::Mutex::new(());

    fn desktop_options(prefer_dxgi: bool) -> Options {
        Options { width: 64, height: 48, prefer_dxgi, ..Options::default() }
    }

    #[test]
    fn gdi_only_capture_returns_the_requested_size() {
        let options = desktop_options(false);
        let mut capture = Capture::new(&options).unwrap();
        assert_eq!(capture.grab(&options, 0).unwrap().len(), 64 * 48 * 4);
        assert!(capture.dxgi.is_none());
    }

    #[test]
    fn dxgi_capture_returns_the_requested_size_whichever_path_serves_the_frame() {
        let _turn = DXGI.lock().unwrap_or_else(|error| error.into_inner());
        let options = desktop_options(true);
        let mut capture = Capture::new(&options).unwrap();
        for frame in 0..3 {
            assert_eq!(capture.grab(&options, frame).unwrap().len(), 64 * 48 * 4);
        }
    }

    #[test]
    fn synthetic_capture_never_opens_a_dxgi_session() {
        let options = Options { synthetic: true, ..desktop_options(true) };
        assert!(Capture::new(&options).unwrap().dxgi.is_none());
    }

    #[test]
    fn a_screen_that_cannot_be_read_repeats_the_last_picture() {
        let options = Options { cursor: false, ..desktop_options(false) };
        let mut canvas = crate::canvas::tests::canvas(64, 48);
        for on_gpu in [false, true] {
            let mut capture = Capture::new(&options).unwrap();
            let screen = std::mem::take(&mut capture.screen);
            let mut frame = |capture: &mut Capture| if on_gpu { capture.grab_to(&mut canvas, &options, 0) }
                else { capture.grab(&options, 0).map(|_| ()) };
            // 一张都没取到过就是真的录不了。
            assert!(frame(&mut capture).is_err());
            capture.screen = screen;
            frame(&mut capture).unwrap();
            let screen = std::mem::take(&mut capture.screen);
            assert!(frame(&mut capture).is_ok());
            capture.screen = screen;
        }
    }

    #[test]
    fn cursor_blending_keeps_inverts_and_clips() {
        // 依次为：不透明、全透明、反色、画面外。
        let image = CursorImage { width: 4, height: 1,
            on_black: [[9, 8, 7, 0], [0; 4], [255; 4], [1; 4]].concat(),
            on_white: [[9, 8, 7, 0], [255; 4], [0; 4], [1; 4]].concat() };
        let mut pixels = [100, 150, 200, 255].repeat(6);
        blend_cursor(&mut pixels, 3, &image, 0, 1);
        assert_eq!(pixels, [[100, 150, 200, 255]; 3].into_iter()
            .chain([[9, 8, 7, 255], [100, 150, 200, 255], [155, 105, 55, 255]]).flatten().collect::<Vec<u8>>());
        let before = pixels.clone();
        blend_cursor(&mut pixels, 3, &image, -4, 0);
        blend_cursor(&mut pixels, 3, &image, 0, -1);
        assert_eq!(pixels, before);
    }

    #[test]
    fn a_session_that_cannot_open_at_first_is_opened_later_on_the_canvas_device() {
        let _turn = DXGI.lock().unwrap_or_else(|error| error.into_inner());
        let options = desktop_options(true);
        let region = Rect::new(options.x, options.y, options.width, options.height);
        // 占住这块显示器，后来的会话就真的建不起来。
        let Ok(held) = DxgiSession::for_video(region, None) else { return };
        let (device, context) = held.video_device(region).unwrap();
        let mut capture = Capture::new(&options).unwrap();
        capture.share_device(device.clone(), context);
        assert_eq!(capture.grab(&options, 0).unwrap().len(), 64 * 48 * 4);

        let mut waits = Vec::new();
        for _ in 0..6 {
            capture.dxgi_paused_until = Some(Instant::now());
            assert!(capture.try_dxgi(|_| -> std::result::Result<(), HdrError> { panic!("not open") }).is_none());
            waits.push(capture.dxgi_paused_until.unwrap().duration_since(Instant::now()).as_secs_f64().round() as u64);
        }
        assert_eq!(waits, [2, 4, 8, 16, 30, 30]);

        drop(held);
        // 没到时间不去碰它。
        assert!(capture.try_dxgi(|_| Ok(())).is_none());
        capture.dxgi_paused_until = Some(Instant::now());
        assert_eq!(capture.try_dxgi(|_| Ok(7)), Some(7));
        assert!(capture.dxgi_paused_until.is_none());
        assert_eq!(capture.device().unwrap().0.as_raw(), device.as_raw());
    }

    #[test]
    fn a_failed_dxgi_frame_pauses_dxgi_instead_of_ending_it() {
        let _turn = DXGI.lock().unwrap_or_else(|error| error.into_inner());
        let options = desktop_options(true);
        let mut capture = Capture::new(&options).unwrap();
        if capture.dxgi.is_none() { return; }
        assert!(capture.try_dxgi(|_| Err::<(), _>(HdrError::NoDisplays)).is_none());
        assert!(capture.try_dxgi(|_| -> std::result::Result<(), HdrError> { panic!("still paused") }).is_none());
        assert_eq!(capture.grab(&options, 0).unwrap().len(), 64 * 48 * 4);
        capture.dxgi_paused_until = Some(Instant::now());
        assert_eq!(capture.try_dxgi(|_| Ok(7)), Some(7));
        assert!(capture.dxgi_paused_until.is_none());
    }

    #[test]
    fn nv12_uses_limited_range_and_averaged_chroma() {
        let mut output = [0; 6];
        for (pixel, expected) in [
            ([0, 0, 0, 255], [16, 16, 16, 16, 128, 128]),
            ([255, 255, 255, 255], [235, 235, 235, 235, 128, 128]),
            ([0, 0, 255, 255], [82, 82, 82, 82, 90, 240]),
        ] {
            bgra_to_nv12(&pixel.repeat(4), &mut output, 2, 2).unwrap();
            assert_eq!(output, expected);
        }
        let pixels = [0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 255, 255, 255, 255];
        bgra_to_nv12(&pixels, &mut output, 2, 2).unwrap();
        assert_eq!(output, [82, 144, 41, 235, 128, 128]);
    }

    #[test]
    fn conversion_rejects_odd_dimensions_and_invalid_buffers() {
        assert!(bgra_to_nv12(&[0; 24], &mut [0; 9], 3, 2).is_err());
        assert!(bgra_to_nv12(&[0; 15], &mut [0; 6], 2, 2).is_err());
        assert!(bgra_to_nv12(&[0; 16], &mut [0; 5], 2, 2).is_err());
        assert!(bgra_to_nv12(&[], &mut [], u32::MAX - 1, u32::MAX - 1).is_err());
    }

    #[test]
    fn synthetic_modes_match_reference_pixels() {
        let mut pixels = [0; 64];
        fill_synthetic(&mut pixels, 4, 4, 1, false);
        assert_eq!(&pixels[..4], &[40, 2, 3, 255]);
        assert_eq!(&pixels[60..], &[40, 5, 6, 255]);
        fill_synthetic(&mut pixels, 4, 4, 1, true);
        assert_eq!(&pixels[..4], &[220, 232, 230, 255]);
        assert_eq!(&pixels[32..36], &[1, 1, 40, 255]);
    }
}
