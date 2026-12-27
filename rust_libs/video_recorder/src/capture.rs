use hdrcapture::hdr_capture::display::Rect;
use screen_source::{Config, Picture, RegionSource};
use windows::Win32::Graphics::Direct3D11::{ID3D11Device, ID3D11DeviceContext};

use crate::{canvas::Canvas, cursor::{visible_cursor, CursorImage}, diagnostic::diagnostic,
    error::{Failure, Result}, options::Options};

/// 录制区域加上指针的画面，留在显存（`grab_to`）或读回内存（`grab`）。
pub struct Capture {
    source: Source,
    width: u32,
    height: u32,
}

enum Source {
    Screen(RegionSource),
    /// 测试画面。
    Synthetic(Vec<u8>),
}

fn capture_failure(message: String) -> Failure { Failure::new("capture", message) }

impl Capture {
    pub fn new(options: &Options) -> Result<Self> {
        let (width, height) = (options.width, options.height);
        let source = if options.synthetic {
            Source::Synthetic(vec![0; width as usize * height as usize * 4])
        } else {
            Source::Screen(RegionSource::new(Config {
                region: Rect::new(options.x, options.y, width, height), fps: options.fps,
                prefer_dxgi: options.prefer_dxgi, session: None, capture_blt: true, report: Box::new(diagnostic),
            }).map_err(capture_failure)?)
        };
        Ok(Self { source, width, height })
    }

    /// 抓屏所在的显卡设备；画布和编码器用同一个设备，画面才不必离开显存。
    pub fn device(&self) -> Option<(ID3D11Device, ID3D11DeviceContext)> {
        match &self.source {
            Source::Screen(source) => source.device(),
            Source::Synthetic(_) => None,
        }
    }

    pub fn share_device(&mut self, device: ID3D11Device, context: ID3D11DeviceContext) {
        if let Source::Screen(source) = &mut self.source { source.share_device(device, context); }
    }

    /// 把当前画面连同指针放进显存里的画布。
    pub fn grab_to(&mut self, canvas: &mut Canvas, options: &Options, frame: u64) -> Result<()> {
        self.check_size(options)?;
        match &mut self.source {
            Source::Synthetic(pixels) => {
                fill_synthetic(pixels, self.width, self.height, frame, options.synthetic_medium);
                return canvas.upload(pixels);
            }
            Source::Screen(source) => match source.picture(canvas.device()).map_err(capture_failure)? {
                Picture::Texture(area) => canvas.copy_from(&area.texture, area.x, area.y),
                Picture::Memory(pixels) => canvas.upload(&pixels)?,
                Picture::Unchanged => return Ok(()),
            },
        }
        if options.cursor {
            if let Some((image, x, y)) = visible_cursor() { canvas.draw_cursor(image, x - options.x, y - options.y)?; }
        }
        Ok(())
    }

    /// 把当前画面连同指针读回内存，供软件编码使用。
    pub fn grab(&mut self, options: &Options, frame: u64) -> Result<&[u8]> {
        self.check_size(options)?;
        let source = match &mut self.source {
            Source::Synthetic(pixels) => {
                fill_synthetic(pixels, self.width, self.height, frame, options.synthetic_medium);
                return Ok(pixels);
            }
            Source::Screen(source) => source,
        };
        if let Some(pixels) = source.read().map_err(capture_failure)? {
            if options.cursor {
                if let Some((image, x, y)) = visible_cursor() {
                    blend_cursor(pixels, self.width, &image, x - options.x, y - options.y);
                }
            }
        }
        Ok(source.pixels())
    }

    fn check_size(&self, options: &Options) -> Result<()> {
        if self.width == options.width && self.height == options.height { return Ok(()); }
        Err(Failure::new("capture", "Capture dimensions changed"))
    }
}

/// 与画布上的指针混合同一公式，超出画面的部分跳过。
pub(crate) fn blend_cursor(pixels: &mut [u8], width: u32, image: &CursorImage, x: i32, y: i32) {
    let height = pixels.len() as i64 / 4 / i64::from(width);
    for (at, (black, white)) in image.on_black.chunks_exact(4).zip(image.on_white.chunks_exact(4)).enumerate() {
        let column = i64::from(x) + at as i64 % i64::from(image.width);
        let row = i64::from(y) + at as i64 / i64::from(image.width);
        if column < 0 || column >= i64::from(width) || row < 0 || row >= height { continue; }
        let start = (row * i64::from(width) + column) as usize * 4;
        for channel in 0..3 {
            let below = u32::from(pixels[start + channel]);
            pixels[start + channel] = ((u32::from(black[channel]) * (255 - below) + u32::from(white[channel]) * below + 127) / 255) as u8;
        }
    }
}

fn fill_synthetic(destination: &mut [u8], width: u32, height: u32, frame: u64, medium: bool) {
    let box_width = width / 2;
    let box_height = height / 2;
    let box_x = (frame.wrapping_mul(3) % u64::from(width - box_width + 1)) as u32;
    let box_y = (frame.wrapping_mul(2) % u64::from(height - box_height + 1)) as u32;
    for y in 0..height {
        for x in 0..width {
            let index = (y as usize * width as usize + x as usize) * 4;
            destination[index] = if (u64::from(x / 64 + y / 64) + frame / 4) & 1 != 0 { 200 } else { 40 };
            destination[index + 1] = u64::from(y).wrapping_add(frame.wrapping_mul(2)) as u8;
            destination[index + 2] = u64::from(x).wrapping_add(frame.wrapping_mul(3)) as u8;
            destination[index + 3] = 255;
            if medium {
                // 静态面板叠加移动细节，像素与原测试后端保持一致。
                let inside = x >= box_x && x < box_x + box_width && y >= box_y && y < box_y + box_height;
                if inside {
                    destination[index] = u64::from((x - box_x) / 4).wrapping_add(frame) as u8;
                    destination[index + 1] = u64::from((y - box_y) / 4).wrapping_add(frame) as u8;
                    destination[index + 2] = (40 + (((x - box_x) / 32 + (y - box_y) / 32) & 1) * 100) as u8;
                } else {
                    destination[index] = (220 + ((x / 80 + y / 80) & 1) * 12) as u8;
                    destination[index + 1] = 232;
                    destination[index + 2] = 230;
                }
            }
        }
    }
}

/// BT.601、limited range；每个 2×2 像素块平均色度后交错写入 NV12。
pub fn bgra_to_nv12(source: &[u8], destination: &mut [u8], width: u32, height: u32) -> Result<()> {
    let pixels = (width as usize).checked_mul(height as usize);
    let Some(pixels) = pixels.filter(|pixels| pixels.checked_mul(4).is_some()) else {
        return Err(Failure::new("encoding", "Video dimensions exceed addressable memory"));
    };
    if width == 0 || height == 0 || width & 1 != 0 || height & 1 != 0
        || source.len() != pixels * 4 || destination.len() != pixels * 3 / 2 {
        return Err(Failure::new("encoding", "Invalid BGRA or NV12 frame dimensions"));
    }
    let width = width as usize;
    let height = height as usize;
    let (luma, chroma) = destination.split_at_mut(pixels);
    for y in (0..height).step_by(2) {
        for x in (0..width).step_by(2) {
            let mut sum_u = 0;
            let mut sum_v = 0;
            for dy in 0..2 {
                for dx in 0..2 {
                    let at = (y + dy) * width + x + dx;
                    let index = at * 4;
                    let b = i32::from(source[index]);
                    let g = i32::from(source[index + 1]);
                    let r = i32::from(source[index + 2]);
                    luma[at] = (((66 * r + 129 * g + 25 * b + 128) >> 8) + 16).clamp(0, 255) as u8;
                    sum_u += ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
                    sum_v += ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
                }
            }
            chroma[y / 2 * width + x] = ((sum_u + 2) / 4).clamp(0, 255) as u8;
            chroma[y / 2 * width + x + 1] = ((sum_v + 2) / 4).clamp(0, 255) as u8;
        }
    }
    Ok(())
}

/// 与 `bgra_to_nv12` 相反，两边都没有补边。
pub fn nv12_to_bgra(source: &[u8], destination: &mut [u8], width: u32, height: u32) -> Result<()> {
    let (width, pixels) = (width as usize, width as usize * height as usize);
    if pixels == 0 || width % 2 != 0 || height % 2 != 0 || source.len() != pixels * 3 / 2 || destination.len() != pixels * 4 {
        return Err(Failure::new("encoding", "Invalid NV12 or BGRA frame dimensions"));
    }
    let (luma, chroma) = source.split_at(pixels);
    for (y, line) in destination.chunks_exact_mut(width * 4).enumerate() {
        let (luma, chroma) = (&luma[y * width..][..width], &chroma[y / 2 * width..][..width]);
        for (x, pixel) in line.chunks_exact_mut(4).enumerate() {
            let y = 298 * (i32::from(luma[x]) - 16) + 128;
            let (u, v) = (i32::from(chroma[x & !1]) - 128, i32::from(chroma[x | 1]) - 128);
            for (value, colour) in pixel.iter_mut().zip([y + 516 * u, y - 100 * u - 208 * v, y + 409 * v]) {
                *value = (colour >> 8).clamp(0, 255) as u8;
            }
            pixel[3] = 255;
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// 同一进程里每块显示器只能有一个 DXGI 会话，用到它的测试轮流跑。
    static DXGI: std::sync::Mutex<()> = std::sync::Mutex::new(());

    fn desktop_options(prefer_dxgi: bool) -> Options {
        Options { width: 64, height: 48, prefer_dxgi, ..Options::default() }
    }

    #[test]
    fn gdi_only_capture_returns_the_requested_size() {
        let options = desktop_options(false);
        let mut capture = Capture::new(&options).unwrap();
        assert_eq!(capture.grab(&options, 0).unwrap().len(), 64 * 48 * 4);
        assert!(capture.device().is_none());
    }

    #[test]
    fn dxgi_capture_returns_the_requested_size_whichever_path_serves_the_frame() {
        let _turn = DXGI.lock().unwrap_or_else(|error| error.into_inner());
        let options = desktop_options(true);
        let mut capture = Capture::new(&options).unwrap();
        for frame in 0..3 {
            assert_eq!(capture.grab(&options, frame).unwrap().len(), 64 * 48 * 4);
        }
    }

    #[test]
    fn synthetic_capture_never_opens_a_dxgi_session() {
        let options = Options { synthetic: true, ..desktop_options(true) };
        assert!(matches!(Capture::new(&options).unwrap().source, Source::Synthetic(_)));
    }

    #[test]
    fn cursor_blending_keeps_inverts_and_clips() {
        // 依次为：不透明、全透明、反色、画面外。
        let image = CursorImage { width: 4, height: 1,
            on_black: [[9, 8, 7, 0], [0; 4], [255; 4], [1; 4]].concat(),
            on_white: [[9, 8, 7, 0], [255; 4], [0; 4], [1; 4]].concat() };
        let mut pixels = [100, 150, 200, 255].repeat(6);
        blend_cursor(&mut pixels, 3, &image, 0, 1);
        assert_eq!(pixels, [[100, 150, 200, 255]; 3].into_iter()
            .chain([[9, 8, 7, 255], [100, 150, 200, 255], [155, 105, 55, 255]]).flatten().collect::<Vec<u8>>());
        let before = pixels.clone();
        blend_cursor(&mut pixels, 3, &image, -4, 0);
        blend_cursor(&mut pixels, 3, &image, 0, -1);
        assert_eq!(pixels, before);
    }

    #[test]
    fn nv12_uses_limited_range_and_averaged_chroma() {
        let mut output = [0; 6];
        for (pixel, expected) in [
            ([0, 0, 0, 255], [16, 16, 16, 16, 128, 128]),
            ([255, 255, 255, 255], [235, 235, 235, 235, 128, 128]),
            ([0, 0, 255, 255], [82, 82, 82, 82, 90, 240]),
        ] {
            bgra_to_nv12(&pixel.repeat(4), &mut output, 2, 2).unwrap();
            assert_eq!(output, expected);
        }
        let pixels = [0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 255, 255, 255, 255];
        bgra_to_nv12(&pixels, &mut output, 2, 2).unwrap();
        assert_eq!(output, [82, 144, 41, 235, 128, 128]);
    }

    #[test]
    fn colours_survive_the_way_there_and_back() {
        // 蓝、绿、红、白、黑、灰，每种 2×2。
        let colours = [[255u8, 0, 0], [0, 255, 0], [0, 0, 255], [255; 3], [0; 3], [128; 3]];
        let bgra: Vec<u8> = (0..24).flat_map(|at: usize| { let [b, g, r] = colours[at % 12 / 2]; [b, g, r, 255] }).collect();
        let (mut nv12, mut back) = (vec![0; 36], vec![0; bgra.len()]);
        bgra_to_nv12(&bgra, &mut nv12, 12, 2).unwrap();
        nv12_to_bgra(&nv12, &mut back, 12, 2).unwrap();
        for (at, (got, want)) in back.iter().zip(&bgra).enumerate() { assert!(got.abs_diff(*want) <= 3, "byte {at}: {got} instead of {want}"); }
        assert!(nv12_to_bgra(&nv12, &mut back, 11, 2).is_err());
        assert!(nv12_to_bgra(&nv12[1..], &mut back, 12, 2).is_err());
        assert!(nv12_to_bgra(&nv12, &mut back[4..], 12, 2).is_err());
    }

    #[test]
    fn conversion_rejects_odd_dimensions_and_invalid_buffers() {
        assert!(bgra_to_nv12(&[0; 24], &mut [0; 9], 3, 2).is_err());
        assert!(bgra_to_nv12(&[0; 15], &mut [0; 6], 2, 2).is_err());
        assert!(bgra_to_nv12(&[0; 16], &mut [0; 5], 2, 2).is_err());
        assert!(bgra_to_nv12(&[], &mut [], u32::MAX - 1, u32::MAX - 1).is_err());
    }

    #[test]
    fn synthetic_modes_match_reference_pixels() {
        let mut pixels = [0; 64];
        fill_synthetic(&mut pixels, 4, 4, 1, false);
        assert_eq!(&pixels[..4], &[40, 2, 3, 255]);
        assert_eq!(&pixels[60..], &[40, 5, 6, 255]);
        fill_synthetic(&mut pixels, 4, 4, 1, true);
        assert_eq!(&pixels[..4], &[220, 232, 230, 255]);
        assert_eq!(&pixels[32..36], &[1, 1, 40, 255]);
    }
}
