//! JPEG 编解码封装 — 纯 Rust 实现
//!
//! 编码: jpeg-encoder (纯 Rust)
//! 解码: image crate (内部使用 zune-jpeg, 带 SIMD 优化)
//!
//! 无需 NASM / libjpeg-turbo 等外部依赖。

use jpeg_encoder::{ColorType as EncColorType, Encoder};
use std::io::Cursor;

/// JPEG 编码：RGB24 → JPEG bytes
pub fn encode_rgb(rgb: &[u8], width: u32, height: u32, quality: i32) -> Result<Vec<u8>, String> {
    encode(rgb, width, height, quality, EncColorType::Rgb, 3)
}

/// JPEG 编码：BGRA32 → JPEG bytes
pub fn encode_bgra(bgra: &[u8], width: u32, height: u32, quality: i32) -> Result<Vec<u8>, String> {
    encode(bgra, width, height, quality, EncColorType::Bgra, 4)
}

fn encode(pixels: &[u8], width: u32, height: u32, quality: i32, color: EncColorType, channels: usize) -> Result<Vec<u8>, String> {
    let expected = width as usize * height as usize * channels;
    if pixels.len() != expected {
        return Err(format!("pixel size mismatch: got {} expected {expected} ({width}x{height})", pixels.len()));
    }
    let (Ok(w), Ok(h)) = (u16::try_from(width), u16::try_from(height)) else {
        return Err(format!("{width}x{height} is too large for JPEG"));
    };
    let mut buf = Vec::with_capacity(pixels.len() / 8);
    Encoder::new(&mut buf, quality.clamp(1, 100) as u8)
        .encode(pixels, w, h, color)
        .map_err(|e| format!("jpeg encode: {e}"))?;
    // 预留的通常用不满；这份数据要留到录制结束
    buf.shrink_to_fit();
    Ok(buf)
}

/// JPEG 解码结果
pub struct DecodedFrame {
    pub rgb: Vec<u8>,
    pub width: u32,
    pub height: u32,
}

/// JPEG 解码：JPEG bytes → RGB24
pub fn decode_to_rgb(jpeg: &[u8]) -> Result<DecodedFrame, String> {
    let cursor = Cursor::new(jpeg);
    let img = image::ImageReader::new(cursor)
        .with_guessed_format()
        .map_err(|e| format!("jpeg format: {e}"))?
        .decode()
        .map_err(|e| format!("jpeg decode: {e}"))?;

    let rgb_img = img.into_rgb8();
    let width = rgb_img.width();
    let height = rgb_img.height();
    let rgb = rgb_img.into_raw();

    Ok(DecodedFrame { rgb, width, height })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn roundtrip_rgb() {
        let w = 64u32;
        let h = 48u32;
        // 生成渐变测试图
        let mut rgb = vec![0u8; (w * h * 3) as usize];
        for y in 0..h {
            for x in 0..w {
                let i = ((y * w + x) * 3) as usize;
                rgb[i] = (x * 4) as u8;
                rgb[i + 1] = (y * 5) as u8;
                rgb[i + 2] = 128;
            }
        }

        let jpeg = encode_rgb(&rgb, w, h, 95).unwrap();
        assert!(!jpeg.is_empty());
        assert!(jpeg.len() < rgb.len()); // JPEG 应该更小

        let decoded = decode_to_rgb(&jpeg).unwrap();
        assert_eq!(decoded.width, w);
        assert_eq!(decoded.height, h);
        assert_eq!(decoded.rgb.len(), rgb.len());
    }

    #[test]
    fn a_stored_picture_keeps_no_spare_memory() {
        let jpeg = encode_bgra(&[90; 640 * 480 * 4], 640, 480, 90).unwrap();
        assert_eq!(jpeg.capacity(), jpeg.len());
    }

    #[test]
    fn roundtrip_bgra() {
        let w = 64u32;
        let h = 48u32;
        let mut bgra = vec![0u8; (w * h * 4) as usize];
        for y in 0..h {
            for x in 0..w {
                let i = ((y * w + x) * 4) as usize;
                bgra[i] = 200;     // B
                bgra[i + 1] = 100; // G
                bgra[i + 2] = 50;  // R
                bgra[i + 3] = 255; // A
            }
        }

        let jpeg = encode_bgra(&bgra, w, h, 90).unwrap();
        assert!(!jpeg.is_empty());

        let decoded = decode_to_rgb(&jpeg).unwrap();
        assert_eq!(decoded.width, w);
        assert_eq!(decoded.height, h);
    }
}
