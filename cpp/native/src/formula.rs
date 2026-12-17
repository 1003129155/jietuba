//! 公式识别句柄由调用方独占，识别结束后用 jb_formula_close 释放。
use crate::{
    panic::{guard, guard_error},
    ppocr::JbCancelled,
    text::{str_arg, write_text},
};
use ppocr_rust::formula::Formula;
use std::{
    ffi::{c_char, c_void},
    path::Path,
    ptr,
};

#[no_mangle]
pub unsafe extern "C" fn jb_formula_open(
    dir: *const c_char,
    error: *mut c_char,
    error_len: usize,
) -> *mut Formula {
    guard_error(ptr::null_mut(), error, error_len, || {
        let Some(path) = str_arg(dir) else {
            write_text("公式模型路径无效", error, error_len);
            return ptr::null_mut();
        };
        match Formula::open(Path::new(path)) {
            Ok(model) => Box::into_raw(Box::new(model)),
            Err(e) => {
                write_text(&e.to_string(), error, error_len);
                ptr::null_mut()
            }
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_formula_recognize(
    handle: *mut Formula,
    rgb: *const u8,
    width: i32,
    height: i32,
    stride: i32,
    cancelled: JbCancelled,
    context: *const c_void,
    output: *mut c_char,
    len: usize,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        write_text("", output, len);
        if handle.is_null()
            || rgb.is_null()
            || output.is_null()
            || !(1..=2048).contains(&width)
            || !(1..=2048).contains(&height)
            || !(width * 3..=2048 * 3).contains(&stride)
        {
            write_text("公式识别参数无效", error, error_len);
            return false;
        }
        let size = (height as usize - 1) * stride as usize + width as usize * 3;
        let pixels = std::slice::from_raw_parts(rgb, size);
        let stop = || cancelled.is_some_and(|asked| asked(context));
        match (*handle).recognize(pixels, width as u32, height as u32, stride as usize, &stop) {
            Ok(text) if text.len() < len => {
                write_text(&text, output, len);
                return true;
            }
            Ok(_) => write_text("公式输出缓冲区不足", error, error_len),
            Err(e) => write_text(&e.to_string(), error, error_len),
        }
        false
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_formula_close(handle: *mut Formula) {
    guard((), || {
        if !handle.is_null() {
            drop(Box::from_raw(handle));
        }
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{cell::Cell, ffi::CString, sync::Barrier, thread};

    #[test]
    #[ignore = "需要 JIETUBA_PPOCR_MODELS 中的运行库和已安装的公式模型"]
    fn concurrent_runtime_init_and_cancel_then_reuse() {
        let root = std::path::PathBuf::from(std::env::var_os("JIETUBA_PPOCR_MODELS").unwrap());
        let dll = root.join("onnxruntime.dll");
        let gate = Barrier::new(2);
        assert!(ppocr_rust::engine::init_runtime(Path::new("missing.dll")).is_err());
        thread::scope(|scope| {
            for _ in 0..2 {
                scope.spawn(|| {
                    gate.wait();
                    ppocr_rust::engine::init_runtime(&dll).unwrap();
                });
            }
        });
        unsafe extern "C" fn stop(context: *const c_void) -> bool {
            let remaining = &*context.cast::<Cell<usize>>();
            remaining.set(remaining.get().saturating_sub(1));
            remaining.get() == 0
        }
        let dir = CString::new(
            root.join(&ppocr_rust::models::catalog().formula.id)
                .to_str()
                .unwrap(),
        )
        .unwrap();
        let mut err = [0; 512];
        let mut out = [0; 4096];
        let mut rgb = [255; 32 * 32 * 3];
        // 合成一个 X，分别在预处理前后、编码后和首轮解码后取消，然后复用句柄。
        for i in 6..26 {
            for x in [i, 31 - i] {
                let pos = (i * 32 + x) * 3;
                rgb[pos..pos + 3].fill(0);
            }
        }
        unsafe {
            let model = jb_formula_open(dir.as_ptr(), err.as_mut_ptr(), err.len());
            assert!(!model.is_null());
            let mut recognize = |cancelled, context| {
                out[0] = 1;
                let ok = jb_formula_recognize(
                    model,
                    rgb.as_ptr(),
                    32,
                    32,
                    96,
                    cancelled,
                    context,
                    out.as_mut_ptr(),
                    out.len(),
                    err.as_mut_ptr(),
                    err.len(),
                );
                (ok, out[0])
            };
            for checkpoint in 1usize..=4 {
                let remaining = Cell::new(checkpoint);
                assert_eq!(
                    recognize(Some(stop), (&remaining as *const Cell<usize>).cast()),
                    (false, 0)
                );
                assert_eq!(remaining.get(), 0);
            }
            let (ok, first_byte) = recognize(None, ptr::null());
            assert!(ok && first_byte != 0);
            jb_formula_close(model);
        }
    }
}
