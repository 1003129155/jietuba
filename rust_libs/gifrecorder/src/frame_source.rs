//! 录制帧来源：一块屏幕区域的画面，DXGI 和 GDI 的切换见 screen_source。

use std::sync::{Arc, Mutex, PoisonError};

use hdrcapture::hdr_capture::display::Rect;
use hdrcapture::hdr_capture::Capture;
use screen_source::{Backend, Config, RegionSource};

/// 抓屏方式变化的记录，录完后由调用方写进日志。
pub(crate) type Notes = Arc<Mutex<Vec<String>>>;

/// 这个系统能否截取屏幕；为 false 时录制一开始就报错
pub(crate) fn available() -> bool {
    true
}

/// 确定录制区域之前先建好的 DXGI 会话。
///
/// 会话绑定在创建它的线程上，只能在录制线程里建和用。同一进程每块屏只能有一个 duplication，
/// 截图会话须先释放。
pub(crate) struct Prepared {
    prefer_dxgi: bool,
    session: Option<Capture>,
}

impl Prepared {
    /// `prefer_dxgi` 为 false 时只用 GDI。
    pub fn new(prefer_dxgi: bool) -> Self {
        // 建不起来时录制开始后会再试，原因也在那时记下。
        Self { prefer_dxgi, session: prefer_dxgi.then(|| Capture::with_timeout(0).ok()).flatten() }
    }
}

pub(crate) struct FrameSource(RegionSource);

impl FrameSource {
    pub fn new(prepared: Prepared, left: i32, top: i32, width: i32, height: i32, fps: u32, notes: Notes) -> Result<Self, String> {
        let region = Rect::new(left, top, width.max(0) as u32, height.max(0) as u32);
        RegionSource::new(Config {
            region, fps, prefer_dxgi: prepared.prefer_dxgi, session: prepared.session, capture_blt: false,
            report: Box::new(move |code, detail| {
                notes.lock().unwrap_or_else(PoisonError::into_inner).push(format!("{code}: {detail}"));
            }),
        }).map(Self)
    }

    /// 最近一帧的截取路径：1 DXGI，2 GDI，0 尚无
    pub fn backend(&self) -> u8 {
        match self.0.backend() {
            None => 0,
            Some(Backend::Dxgi) => 1,
            Some(Backend::Gdi) => 2,
        }
    }

    /// 把当前画面按紧凑的 BGRA 写满 `bgra`；屏幕暂时读不到时返回 false，这一帧跳过。
    pub fn grab(&mut self, bgra: &mut [u8]) -> bool {
        match self.0.read() {
            Ok(Some(pixels)) => {
                bgra.copy_from_slice(pixels);
                true
            }
            Ok(None) | Err(_) => false,
        }
    }
}
