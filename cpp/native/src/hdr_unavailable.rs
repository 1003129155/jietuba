//! The hdr exports on systems without DXGI: no session can be built and no display reports
//! HDR, so captures take the plain path.

use std::ffi::{c_char, c_void};

use crate::panic::{guard, guard_error};
use crate::text::write_text;

const UNAVAILABLE: &str = "HDR capture is not available on this system";
const CAPTURE_ERROR: i32 = 1;

#[no_mangle]
pub unsafe extern "C" fn jb_hdr_capture_new(_timeout_ms: u32, error: *mut c_char, error_len: usize, error_kind: *mut i32) -> *mut c_void {
    guard_error(std::ptr::null_mut(), error, error_len, || {
        write_text(UNAVAILABLE, error, error_len);
        if let Some(kind) = error_kind.as_mut() {
            *kind = CAPTURE_ERROR;
        }
        std::ptr::null_mut()
    })
}

#[no_mangle]
pub extern "C" fn jb_hdr_capture_free(_capture: *mut c_void) {
    guard((), || {})
}

#[no_mangle]
pub extern "C" fn jb_hdr_capture_timeout_ms(_capture: *const c_void) -> u32 {
    guard(0, || 0)
}

#[no_mangle]
pub extern "C" fn jb_hdr_capture_monitors(_capture: *const c_void, _out: *mut c_void, _capacity: usize) -> usize {
    guard(0, || 0)
}

#[no_mangle]
pub unsafe extern "C" fn jb_hdr_capture_grab(
    _capture: *mut c_void,
    _monitor_index: usize,
    _timeout_ms: i64,
    _adaptive: bool,
    _out: *mut c_void,
    error: *mut c_char,
    error_len: usize,
) -> i32 {
    guard_error(CAPTURE_ERROR, error, error_len, || {
        write_text(UNAVAILABLE, error, error_len);
        CAPTURE_ERROR
    })
}

#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn jb_hdr_capture_grab_region(
    _capture: *mut c_void,
    _x: i32,
    _y: i32,
    _width: u32,
    _height: u32,
    _timeout_ms: i64,
    _adaptive: bool,
    _out: *mut c_void,
    error: *mut c_char,
    error_len: usize,
) -> i32 {
    guard_error(CAPTURE_ERROR, error, error_len, || {
        write_text(UNAVAILABLE, error, error_len);
        CAPTURE_ERROR
    })
}

#[no_mangle]
pub extern "C" fn jb_hdr_frame_free(_frame: *mut c_void) {
    guard((), || {})
}

/// Succeeds with no displays: callers only ask whether one has HDR on.
#[no_mangle]
pub unsafe extern "C" fn jb_hdr_displays(_out: *mut c_void, _capacity: usize, count: *mut usize, _error: *mut c_char, _error_len: usize) -> bool {
    guard(false, || {
        if let Some(count) = count.as_mut() {
            *count = 0;
        }
        true
    })
}
