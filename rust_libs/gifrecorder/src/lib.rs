//! gifrecorder — Rust 实现的 GIF 录制器
//!
//! 提供帧存储、JPEG 压缩、后台解码、GIF 与动图 WebP 导出、录制线程。

pub mod decoder;
mod encoders;
pub mod frame_diff;
#[cfg(windows)]
mod frame_source;
#[cfg(not(windows))]
#[path = "frame_source_host.rs"]
pub mod frame_source;
pub mod frame_store;
pub mod gif_export;
pub mod jpeg;
mod palette;
pub mod recorder;
pub mod resize;
mod spill;
pub mod webp_export;

/// 压缩或解码用几个线程：只占一部分核心，别的程序还要用。
fn worker_count() -> usize {
    std::thread::available_parallelism().map_or(1, |cores| cores.get() / 3).clamp(1, 4)
}
