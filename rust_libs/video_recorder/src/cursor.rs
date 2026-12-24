//! 把系统指针画成显存能叠加的图案。

use std::{ffi::c_void, mem::size_of, ptr, slice};

use windows::Win32::{
    Graphics::Gdi::{
        CreateCompatibleDC, CreateDIBSection, DeleteDC, DeleteObject, GdiFlush, GetObjectW, SelectObject,
        BITMAP, BITMAPINFO, BITMAPINFOHEADER, BI_RGB, DIB_RGB_COLORS, HBITMAP, HDC, HGDIOBJ,
    },
    UI::WindowsAndMessaging::{
        CopyIcon, DestroyIcon, DrawIconEx, GetCursorInfo, GetIconInfo, CURSORINFO, CURSOR_SHOWING, DI_NORMAL, HICON,
        ICONINFO,
    },
};

/// 同一个指针分别画在黑底和白底上的 BGRA 像素；两者合起来能还原半透明和反色。
#[derive(Clone, PartialEq, Eq)]
pub struct CursorImage {
    pub width: u32,
    pub height: u32,
    pub on_black: Vec<u8>,
    pub on_white: Vec<u8>,
}

impl CursorImage {
    /// 由预乘透明度的 RGBA 像素得到；长度不符时为空。
    pub fn from_premultiplied(width: u32, height: u32, rgba: &[u8]) -> Option<Self> {
        if width == 0 || height == 0 || rgba.len() != width as usize * height as usize * 4 { return None; }
        let on = |white: bool| rgba.chunks_exact(4).flat_map(|pixel| {
            let below = if white { 255 - pixel[3] } else { 0 };
            [pixel[2].saturating_add(below), pixel[1].saturating_add(below), pixel[0].saturating_add(below), 255]
        }).collect();
        Some(Self { width, height, on_black: on(false), on_white: on(true) })
    }
}

/// 当前可见的指针及其左上角的屏幕坐标；隐藏或读取失败时为空。
///
/// 句柄释放后数值会被别的指针重用，所以每次都重画图案，不按句柄缓存。
pub fn visible_cursor() -> Option<(CursorImage, i32, i32)> {
    let mut current = CURSORINFO { cbSize: size_of::<CURSORINFO>() as u32, ..Default::default() };
    unsafe {
        if GetCursorInfo(&mut current).is_err() || current.flags.0 & CURSOR_SHOWING.0 == 0 { return None; }
        // 系统光标句柄不归本进程所有，复制后只释放副本。
        let icon = Icon(CopyIcon(HICON(current.hCursor.0)).ok()?);
        let mut info = ICONINFO::default();
        GetIconInfo(icon.0, &mut info).ok()?;
        let (mask, color) = (Bitmap(info.hbmMask), Bitmap(info.hbmColor));
        // 单色指针没有彩色位图，掩码里上下叠着 AND 和 XOR 两张图。
        let (width, height) = match color.size() {
            Some(size) => size,
            None => mask.size().map(|(width, height)| (width, height / 2))?,
        };
        let image = render(icon.0, width, height)?;
        Some((image, current.ptScreenPos.x - info.xHotspot as i32, current.ptScreenPos.y - info.yHotspot as i32))
    }
}

struct Icon(HICON);
impl Drop for Icon { fn drop(&mut self) { unsafe { let _ = DestroyIcon(self.0); } } }

struct Bitmap(HBITMAP);
impl Bitmap {
    unsafe fn size(&self) -> Option<(i32, i32)> {
        let mut bitmap = BITMAP::default();
        let read = GetObjectW(HGDIOBJ(self.0.0), size_of::<BITMAP>() as i32, Some(ptr::from_mut(&mut bitmap).cast()));
        (read != 0 && bitmap.bmWidth > 0 && bitmap.bmHeight > 1).then_some((bitmap.bmWidth, bitmap.bmHeight))
    }
}
impl Drop for Bitmap {
    fn drop(&mut self) { if !self.0.0.is_null() { unsafe { let _ = DeleteObject(HGDIOBJ(self.0.0)); } } }
}

struct MemoryDc(HDC);
impl Drop for MemoryDc { fn drop(&mut self) { unsafe { let _ = DeleteDC(self.0); } } }

/// 上半张黑底、下半张白底，各画一次。
unsafe fn render(icon: HICON, width: i32, height: i32) -> Option<CursorImage> {
    let info = BITMAPINFO {
        bmiHeader: BITMAPINFOHEADER {
            biSize: size_of::<BITMAPINFOHEADER>() as u32, biWidth: width, biHeight: -height * 2,
            biPlanes: 1, biBitCount: 32, biCompression: BI_RGB.0, ..Default::default()
        },
        ..Default::default()
    };
    let mut pixels: *mut c_void = ptr::null_mut();
    let bitmap = Bitmap(CreateDIBSection(None, &info, DIB_RGB_COLORS, &mut pixels, None, 0).ok()?);
    let dc = MemoryDc(CreateCompatibleDC(None));
    if pixels.is_null() || dc.0.0.is_null() { return None; }
    let half = width as usize * height as usize * 4;
    let bytes = slice::from_raw_parts_mut(pixels.cast::<u8>(), half * 2);
    bytes[half..].fill(255);
    let previous = SelectObject(dc.0, HGDIOBJ(bitmap.0.0));
    let drawn = [0, height].into_iter()
        .all(|top| DrawIconEx(dc.0, 0, top, icon, width, height, 0, None, DI_NORMAL).is_ok());
    let flushed = GdiFlush().as_bool();
    SelectObject(dc.0, previous);
    (drawn && flushed).then(|| CursorImage { width: width as u32, height: height as u32,
        on_black: bytes[..half].to_vec(), on_white: bytes[half..].to_vec() })
}

#[cfg(test)]
mod tests {
    use super::*;
    use windows::{core::PCWSTR, Win32::{Foundation::HINSTANCE, UI::WindowsAndMessaging::{CreateIcon, LoadCursorW, IDC_ARROW}}};

    /// 四个像素一行的单色图案：黑、白、透明、反色。
    fn mono_icon() -> Icon {
        let rows = 8;
        let and_mask = [0b0011_0011, 0b0011_0011].repeat(rows);
        let xor_mask = [0b0101_0101, 0b0101_0101].repeat(rows);
        Icon(unsafe { CreateIcon(None::<HINSTANCE>, 16, rows as i32, 1, 1, and_mask.as_ptr(), xor_mask.as_ptr()) }.unwrap())
    }

    #[test]
    fn rendering_keeps_opaque_transparent_and_inverting_pixels_apart() {
        let image = unsafe { render(mono_icon().0, 16, 8) }.unwrap();
        let pixel = |bytes: &[u8], x: usize| [bytes[x * 4], bytes[x * 4 + 1], bytes[x * 4 + 2]];
        for (x, black, white) in [(0, 0, 0), (1, 255, 255), (2, 0, 255), (3, 255, 0)] {
            assert_eq!(pixel(&image.on_black, x), [black; 3], "column {x} on black");
            assert_eq!(pixel(&image.on_white, x), [white; 3], "column {x} on white");
        }
    }

    #[test]
    fn the_system_arrow_has_solid_and_transparent_parts() {
        let image = unsafe {
            let icon = Icon(CopyIcon(HICON(LoadCursorW(None, PCWSTR(IDC_ARROW.0)).unwrap().0)).unwrap());
            render(icon.0, 32, 32).unwrap()
        };
        let same = image.on_black.chunks(4).zip(image.on_white.chunks(4)).filter(|(b, w)| b[..3] == w[..3]).count();
        assert!(same > 40 && same < 32 * 32 / 2, "{same} opaque pixels");
    }
}
