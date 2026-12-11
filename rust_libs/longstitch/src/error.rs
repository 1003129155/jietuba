//! 拼接过程的错误类型。
//!
//! 区分「无重叠」和「真故障」：前者是算法给出的合法结论，这一帧确实接不上，调用方换一帧继续；
//! 后者调用方需要知道原因。

use std::fmt;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum StitchError {
    /// 这一帧与已拼内容之间找不到满足条件的重叠区，是合法结论而非故障。
    NoOverlap,
    /// 推入会话的帧与会话的尺寸不符。
    InvalidFrame(String),
}

impl fmt::Display for StitchError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NoOverlap => write!(f, "no overlap found between the two images"),
            Self::InvalidFrame(c) => write!(f, "invalid frame: {c}"),
        }
    }
}

impl std::error::Error for StitchError {}
