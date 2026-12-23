//! gifrecorder — Rust 实现的 GIF 录制器
//!
//! 提供帧存储、JPEG 压缩、后台解码、GIF 导出、屏幕截取（DXGI 优先，GDI 兜底）。

#[cfg(windows)]
pub mod capture;
pub mod decoder;
pub mod frame_diff;
#[cfg(windows)]
mod frame_source;
#[cfg(not(windows))]
#[path = "frame_source_host.rs"]
pub mod frame_source;
pub mod frame_store;
pub mod gif_export;
pub mod jpeg;
pub mod recorder;
pub mod resize;
