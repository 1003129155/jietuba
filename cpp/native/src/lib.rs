//! C ABI over the repository's Rust libraries. Each module mirrors the interface the
//! archived Python build had for that crate.
//!
//! Conventions: strings are NUL-terminated UTF-8; output text goes into caller
//! buffers, truncated on a character boundary; handles are freed by their `_free`;
//! a panic returns the export's failure value (see `panic`).

mod clipboard;
mod formula;
mod gif;
#[cfg_attr(not(windows), path = "hdr_unavailable.rs")]
mod hdr;
mod longstitch;
mod panic;
mod smart_erase;
// The Windows recorder mixes on its own.
#[cfg(any(target_os = "macos", test))]
mod sound;
mod text;
// Only the Windows recorder and player processes call them.
#[cfg(windows)]
mod playback;
#[cfg(windows)]
mod video;
mod ppocr;
