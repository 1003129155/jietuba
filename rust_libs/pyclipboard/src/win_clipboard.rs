//! Windows 剪贴板读写。
//!
//! 一律用本模块建的隐藏窗口打开剪贴板，一次打开里读完或写完。两个程序都用空窗口
//! 句柄打开剪贴板时互不排斥：后打开的一方一关剪贴板，先打开的一方接下来的读写就
//! 全部失败（写剪贴板的程序只清空了、内容没写进去）。用自己的窗口打开则正常互斥。

use std::ffi::c_void;
use std::time::{Duration, Instant};

pub use crate::clip_codec::*;

/// 单个格式超过这个大小就不读
const MAX_FORMAT_BYTES: usize = 64 * 1024 * 1024;

#[link(name = "user32")]
extern "system" {
    fn OpenClipboard(hwnd: *mut c_void) -> i32;
    fn CloseClipboard() -> i32;
    fn EmptyClipboard() -> i32;
    fn GetClipboardData(format: u32) -> *mut c_void;
    fn SetClipboardData(format: u32, hmem: *mut c_void) -> *mut c_void;
    fn IsClipboardFormatAvailable(format: u32) -> i32;
    fn EnumClipboardFormats(format: u32) -> u32;
    fn GetClipboardFormatNameW(format: u32, name: *mut u16, max: i32) -> i32;
    fn RegisterClipboardFormatW(name: *const u16) -> u32;
    fn GetClipboardSequenceNumber() -> u32;
    fn CountClipboardFormats() -> i32;
    fn CreateWindowExW(
        ex_style: u32, class_name: *const u16, window_name: *const u16, style: u32,
        x: i32, y: i32, width: i32, height: i32,
        parent: *mut c_void, menu: *mut c_void, instance: *mut c_void, param: *mut c_void,
    ) -> *mut c_void;
    fn DestroyWindow(hwnd: *mut c_void) -> i32;
    fn AddClipboardFormatListener(hwnd: *mut c_void) -> i32;
    fn RemoveClipboardFormatListener(hwnd: *mut c_void) -> i32;
    fn GetMessageW(msg: *mut Message, hwnd: *mut c_void, first: u32, last: u32) -> i32;
    fn DispatchMessageW(msg: *const Message) -> isize;
}

/// Win32 的 MSG
#[repr(C)]
struct Message {
    hwnd: *mut c_void,
    message: u32,
    wparam: usize,
    lparam: isize,
    time: u32,
    x: i32,
    y: i32,
}

#[link(name = "kernel32")]
extern "system" {
    fn GlobalAlloc(flags: u32, bytes: usize) -> *mut c_void;
    fn GlobalFree(hmem: *mut c_void) -> *mut c_void;
    fn GlobalLock(hmem: *mut c_void) -> *mut c_void;
    fn GlobalUnlock(hmem: *mut c_void) -> i32;
    fn GlobalSize(hmem: *mut c_void) -> usize;
    fn GetModuleHandleW(name: *const u16) -> *mut c_void;
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(std::iter::once(0)).collect()
}

pub fn register_format(name: &str) -> u32 {
    unsafe { RegisterClipboardFormatW(wide(name).as_ptr()) }
}

pub fn sequence_number() -> u32 {
    unsafe { GetClipboardSequenceNumber() }
}

pub fn format_count() -> i32 {
    unsafe { CountClipboardFormats() }
}

pub fn format_name(format: u32) -> String {
    let standard = match format {
        1 => Some("CF_TEXT"),
        7 => Some("CF_OEMTEXT"),
        8 => Some("CF_DIB"),
        13 => Some("CF_UNICODETEXT"),
        15 => Some("CF_HDROP"),
        16 => Some("CF_LOCALE"),
        17 => Some("CF_DIBV5"),
        _ => None,
    };
    if let Some(name) = standard {
        return name.to_string();
    }
    let mut buf = [0u16; 256];
    let len = unsafe { GetClipboardFormatNameW(format, buf.as_mut_ptr(), buf.len() as i32) };
    if len > 0 {
        String::from_utf16_lossy(&buf[..len as usize])
    } else {
        format!("UNKNOWN_{}", format)
    }
}

/// 只用来打开剪贴板的隐藏窗口；在哪个线程建就在哪个线程用
pub struct ClipboardWindow(*mut c_void);

impl ClipboardWindow {
    pub fn new() -> Option<Self> {
        const HWND_MESSAGE: isize = -3;
        let class = wide("STATIC");
        let hwnd = unsafe {
            CreateWindowExW(
                0, class.as_ptr(), std::ptr::null(), 0, 0, 0, 0, 0,
                HWND_MESSAGE as *mut c_void, std::ptr::null_mut(),
                GetModuleHandleW(std::ptr::null()), std::ptr::null_mut(),
            )
        };
        (!hwnd.is_null()).then_some(Self(hwnd))
    }

    /// 剪贴板正被别的程序占着时，每 10ms 重试一次，最多等 timeout
    pub fn open(&self, timeout: Duration) -> Option<OpenClipboardGuard<'_>> {
        let started = Instant::now();
        loop {
            if unsafe { OpenClipboard(self.0) } != 0 {
                return Some(OpenClipboardGuard { _window: self });
            }
            if started.elapsed() >= timeout {
                return None;
            }
            std::thread::sleep(Duration::from_millis(10));
        }
    }
}

impl Drop for ClipboardWindow {
    fn drop(&mut self) {
        unsafe { DestroyWindow(self.0) };
    }
}

/// 登记了剪贴板变化通知的窗口；建它的线程负责收通知
pub struct ClipboardListener {
    window: ClipboardWindow,
}

impl ClipboardListener {
    pub fn new() -> std::io::Result<Self> {
        let window = ClipboardWindow::new().ok_or_else(std::io::Error::last_os_error)?;
        if unsafe { AddClipboardFormatListener(window.0) } == 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(Self { window })
    }

    /// 剪贴板每次变化时调用 `on_change`，直到 `running` 返回 false 或本线程收到 WM_QUIT。
    ///
    /// 不按窗口过滤消息：本线程是 COM STA，COM 自己的窗口也要靠这里分发。
    pub fn run(&self, running: impl Fn() -> bool, mut on_change: impl FnMut(&ClipboardWindow)) {
        const WM_CLIPBOARDUPDATE: u32 = 0x031D;
        let mut msg: Message = unsafe { std::mem::zeroed() };
        while running() && unsafe { GetMessageW(&mut msg, std::ptr::null_mut(), 0, 0) } > 0 {
            if msg.hwnd == self.window.0 && msg.message == WM_CLIPBOARDUPDATE {
                on_change(&self.window);
            } else {
                unsafe { DispatchMessageW(&msg) };
            }
        }
    }
}

impl Drop for ClipboardListener {
    fn drop(&mut self) {
        unsafe { RemoveClipboardFormatListener(self.window.0) };
    }
}

/// 打开着的剪贴板，离开作用域时关闭
pub struct OpenClipboardGuard<'a> {
    _window: &'a ClipboardWindow,
}

impl OpenClipboardGuard<'_> {
    pub fn is_available(&self, format: u32) -> bool {
        unsafe { IsClipboardFormatAvailable(format) != 0 }
    }

    pub fn formats(&self) -> Vec<(u32, String)> {
        let mut found = Vec::new();
        let mut format = 0;
        loop {
            format = unsafe { EnumClipboardFormats(format) };
            if format == 0 {
                return found;
            }
            found.push((format, format_name(format)));
        }
    }

    /// 读取一个按内存块存放的格式；没有、读不出或超过上限时返回 None
    pub fn read(&self, format: u32) -> Option<Vec<u8>> {
        unsafe {
            let hmem = GetClipboardData(format);
            if hmem.is_null() {
                return None;
            }
            let ptr = GlobalLock(hmem);
            if ptr.is_null() {
                return None;
            }
            let size = GlobalSize(hmem);
            let data = (size > 0 && size <= MAX_FORMAT_BYTES)
                .then(|| std::slice::from_raw_parts(ptr as *const u8, size).to_vec());
            GlobalUnlock(hmem);
            data
        }
    }

    pub fn clear(&self) -> bool {
        unsafe { EmptyClipboard() != 0 }
    }

    pub fn put(&self, format: u32, data: &[u8]) -> bool {
        const GMEM_MOVEABLE: u32 = 0x0002;
        if data.is_empty() {
            return false;
        }
        unsafe {
            let hmem = GlobalAlloc(GMEM_MOVEABLE, data.len());
            if hmem.is_null() {
                return false;
            }
            let ptr = GlobalLock(hmem);
            if ptr.is_null() {
                GlobalFree(hmem);
                return false;
            }
            std::ptr::copy_nonoverlapping(data.as_ptr(), ptr as *mut u8, data.len());
            GlobalUnlock(hmem);
            // 成功后内存归剪贴板所有，失败时还在自己手里
            if SetClipboardData(format, hmem).is_null() {
                GlobalFree(hmem);
                return false;
            }
        }
        true
    }
}

impl Drop for OpenClipboardGuard<'_> {
    fn drop(&mut self) {
        unsafe { CloseClipboard() };
    }
}

/// 清空剪贴板并写入这些格式。剪贴板打不开、清空失败或任一格式没写进去都返回 false：
/// 调用方据此报告失败，不能把「只清空了、内容没进去」当成成功（粘贴出来是空的）。
/// 在界面线程上调用，等别的程序让出剪贴板不宜太久
pub fn write(formats: &[(u32, Vec<u8>)]) -> bool {
    if formats.is_empty() {
        return false;
    }
    let Some(window) = ClipboardWindow::new() else {
        return false;
    };
    let Some(clipboard) = window.open(Duration::from_millis(300)) else {
        return false;
    };
    if !clipboard.clear() {
        return false;
    }
    let mut all_written = true;
    for (format, data) in formats {
        // 一种格式失败不影响其余格式，但整体结果必须是失败
        all_written &= clipboard.put(*format, data);
    }
    all_written
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn writing_nothing_is_a_failure() {
        // 空列表不能算成功：那等于把剪贴板清空后什么也没放进去
        assert!(!write(&[]));
    }
}
