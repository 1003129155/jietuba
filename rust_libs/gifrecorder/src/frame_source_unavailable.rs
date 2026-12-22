//! 没有屏幕采集实现的系统：接口与 frame_source 相同，录制在 begin 时报错。

const UNAVAILABLE: &str = "screen recording is not available on this system";

pub(crate) const AVAILABLE: bool = false;

pub(crate) struct DxgiCapture;

impl DxgiCapture {
    pub fn new() -> Result<Self, &'static str> {
        Err(UNAVAILABLE)
    }
}

#[allow(dead_code)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Backend {
    Dxgi,
    Gdi,
}

pub(crate) struct FrameSource;

impl FrameSource {
    pub fn new(_dxgi: Option<DxgiCapture>, _left: i32, _top: i32, _width: i32, _height: i32) -> Result<Self, String> {
        Err(UNAVAILABLE.into())
    }

    pub fn last_backend(&self) -> Option<Backend> {
        None
    }

    pub fn grab(&mut self) -> Result<&[u8], String> {
        Err(UNAVAILABLE.into())
    }
}
