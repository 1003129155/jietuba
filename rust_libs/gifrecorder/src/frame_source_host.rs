//! 画面由宿主程序提供的系统：接口与 frame_source 相同，录制节拍、暂停和时间戳仍由 recorder 负责。

use std::sync::{Arc, Mutex, PoisonError};

/// 屏幕上一块固定区域的画面，在录制线程上创建、使用和释放。
pub trait ScreenGrabber {
    /// 把当前画面按紧凑的 BGRA 写满 `bgra`；暂时取不到时返回 false，这一帧跳过。
    fn grab(&mut self, bgra: &mut [u8]) -> bool;
}

/// 按 (left, top, width, height, fps) 打开一块区域；返回时第一帧已经就绪。
pub type OpenScreen = dyn Fn(i32, i32, i32, i32, u32) -> Result<Box<dyn ScreenGrabber>, String> + Send + Sync;

static SCREEN: Mutex<Option<Arc<OpenScreen>>> = Mutex::new(None);

fn screen() -> Option<Arc<OpenScreen>> {
    SCREEN.lock().unwrap_or_else(PoisonError::into_inner).clone()
}

/// 设置画面来源；没有来源时录制在 begin 时报错。
pub fn set_screen(open: Option<Arc<OpenScreen>>) {
    *SCREEN.lock().unwrap_or_else(PoisonError::into_inner) = open;
}

pub(crate) fn available() -> bool {
    screen().is_some()
}

pub(crate) struct DxgiCapture;

impl DxgiCapture {
    pub fn new() -> Result<Self, &'static str> {
        Err("not available on this system")
    }
}

#[allow(dead_code)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Backend {
    Dxgi,
    Gdi,
}

pub(crate) struct FrameSource {
    grabber: Box<dyn ScreenGrabber>,
    pixels: Vec<u8>,
}

impl FrameSource {
    pub fn new(_dxgi: Option<DxgiCapture>, left: i32, top: i32, width: i32, height: i32, fps: u32) -> Result<Self, String> {
        if width <= 0 || height <= 0 {
            return Err(format!("invalid capture size: {width}x{height}"));
        }
        let open = screen().ok_or("no screen source")?;
        Ok(Self { grabber: open(left, top, width, height, fps)?, pixels: vec![0; width as usize * height as usize * 4] })
    }

    pub fn last_backend(&self) -> Option<Backend> {
        None
    }

    pub fn grab(&mut self) -> Result<&[u8], String> {
        if self.grabber.grab(&mut self.pixels) {
            Ok(&self.pixels)
        } else {
            Err("no picture".into())
        }
    }
}
