//! 画面由宿主程序提供的系统：接口与 frame_source 相同。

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

/// 抓屏方式变化的记录；画面由宿主提供时没有内容。
pub(crate) type Notes = Arc<Mutex<Vec<String>>>;

pub(crate) struct Prepared;

impl Prepared {
    pub fn new(_prefer_dxgi: bool) -> Self {
        Self
    }
}

pub(crate) struct FrameSource(Box<dyn ScreenGrabber>);

impl FrameSource {
    pub fn new(_: Prepared, left: i32, top: i32, width: i32, height: i32, fps: u32, _: Notes) -> Result<Self, String> {
        if width <= 0 || height <= 0 {
            return Err(format!("invalid capture size: {width}x{height}"));
        }
        screen().ok_or("no screen source")?(left, top, width, height, fps).map(Self)
    }

    /// 截取路径由宿主决定，这里没有可报告的
    pub fn backend(&self) -> u8 {
        0
    }

    pub fn grab(&mut self, bgra: &mut [u8]) -> bool {
        self.0.grab(bgra)
    }
}
