//! MP4 录制，以及录完之后的播放和导出。

pub mod audio;
mod canvas;
pub mod capture;
mod cursor;
mod diagnostic;
pub mod error;
pub mod export;
pub mod options;
pub mod player;
pub mod recording;
pub mod session;
mod tempo;
#[cfg(test)]
mod test_video;
pub mod writer;
