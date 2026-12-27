//! 录屏共用的抓屏层：一块屏幕区域的画面，以及录制的节拍和计时。

mod clock;
#[cfg(windows)]
mod region;

pub use clock::FrameClock;
#[cfg(windows)]
pub use region::{Backend, Config, Picture, RegionSource};
