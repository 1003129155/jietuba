//! GIF 导出 — 流水线: 小批量并行解码 → 缩放 → 光标叠加 → 帧差分编码
//!
//! 使用 `gif` crate 直接编码 + 固定全局调色板 + 帧差分优化。
//! 每次只并行解码一小批帧（BATCH_SIZE），编码后立即释放，
//! 避免一次性解码全部帧导致内存尖峰。
//! 支持鼠标光标 sprite 叠加、进度回调 & 取消。
//!
//! 帧差分见 [`crate::frame_diff`]：只编码变化区域，未变化像素标记为透明。
//! 所有帧共享一个全局 palette，用于消除逐帧独立调色板造成的颜色抖动。

use std::fs::{self, File};
use std::io::{self, BufWriter, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;

use color_quant::NeuQuant;
use gif::{DisposalMethod, Encoder as GifLowEncoder, Frame as GifFrame, Repeat as GifRepeat};
use rayon::prelude::*;

use crate::frame_diff::{Canvas, DiffParams, TRANSPARENT_INDEX};
use crate::frame_store::FrameStore;
use crate::jpeg;
use crate::resize::resize_rgb;

/// 每批并行解码的帧数。
/// 8 帧 × ~0.7 MB/帧(640×360 RGB) ≈ 6 MB，内存友好且保留并行收益。
const BATCH_SIZE: usize = 8;
const GLOBAL_PALETTE_MAX_SAMPLES: usize = 12;
const GLOBAL_PALETTE_PIXEL_STEP: usize = 4;
const GLOBAL_PALETTE_SPEED: i32 = 10;
const GLOBAL_PALETTE_COLORS: usize = 255;

/// `tolerance` 需覆盖 JPEG 在边缘处的量化噪点，又不能大到让缓慢渐变出现肉眼可见的色阶；
/// `coherent_tolerance` 只需覆盖平坦区域的 DC 取整误差（±1~2）。
const DIFF_PARAMS: DiffParams = DiffParams {
    tolerance: 10,
    coherent_tolerance: 2,
    dense_ratio: 0.9,
};

struct GlobalPalette {
    palette_rgb: Vec<u8>,
    quantizer: NeuQuant,
}

/// 动图导出选项
pub struct ExportOptions {
    /// 输出路径
    pub path: String,
    /// 输出宽度 (0=原始)
    pub width: u32,
    /// 输出高度 (0=原始)
    pub height: u32,
    /// 重复次数: 0=无限循环
    pub repeat: u16,
    /// 起始帧索引（含，0 表示从头）
    pub frame_start: usize,
    /// 结束帧索引（含，0 表示到最后一帧）
    pub frame_end: usize,
    /// 鼠标光标 sprite 集合（None = 不叠加光标）
    pub cursor_sprites: Option<CursorSprites>,
    /// 每帧的光标参数（None = 不叠加，长度 = 帧数）
    pub cursor_infos: Option<Vec<Option<CursorInfo>>>,
    /// 按录制时间叠加在光标下面的图片
    pub overlay: Overlay,
    /// 导出速度倍率（1.0 = 原速，2.0 = 2倍速，0.5 = 半速）
    pub speed_multiplier: f32,
}

#[derive(Default)]
pub struct Overlay {
    pub images: Vec<Sprite>,
    pub marks: Vec<OverlayMark>,
}

/// `images[image]` 在录制时间 `start_ms..end_ms` 内显示，左上角在输出坐标 (x, y)
pub struct OverlayMark {
    pub start_ms: u32,
    pub end_ms: u32,
    pub image: usize,
    pub x: i32,
    pub y: i32,
}

/// 单张 sprite（预乘 alpha 的 RGBA32，尺寸 w×h）
pub struct Sprite {
    pub data: Vec<u8>,
    pub w: u32,
    pub h: u32,
}

/// 所有光标 sprite 集合
pub struct CursorSprites {
    pub cursor: Sprite,
    pub burst_left: [Sprite; 3],   // 左键烟花 frame 1/2/3
    pub burst_right: [Sprite; 3],  // 右键烟花 frame 1/2/3
    pub scroll_up: Sprite,
    pub scroll_down: Sprite,
}

/// 单帧的光标信息（已缩放到输出坐标系）
pub struct CursorInfo {
    pub x: i32,           // 光标左上角 X
    pub y: i32,           // 光标左上角 Y
    pub press: u8,        // 0=无, 1=左键, 2=右键
    pub scroll: i8,       // 0=无, 1=上, -1=下
    pub burst_frame: u8,  // 0=无, 1/2/3=烟花帧
    pub burst_side: u8,   // 0=无, 1=左, 2=右
}

/// 进度回调: (current_frame, total_frames) → bool
///
/// 返回 false 表示取消
pub type ProgressCallback = Box<dyn Fn(usize, usize) -> bool + Send>;

// 临时文件与目标同目录，只有完整写入后才用一次改名替换目标。
pub(crate) struct PendingFile(PathBuf);

impl PendingFile {
    pub(crate) fn create(target: &Path) -> io::Result<(Self, File)> {
        static NEXT: AtomicU64 = AtomicU64::new(0);
        if target.file_name().is_none() {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        loop {
            let id = NEXT.fetch_add(1, Ordering::Relaxed);
            let path = target.with_file_name(format!(".jietuba-anim-{}-{id}.tmp", std::process::id()));
            if path == target {
                continue;
            }
            match File::create_new(&path) {
                Ok(file) => return Ok((Self(path), file)),
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e),
            }
        }
    }

    pub(crate) fn commit(mut self, target: &Path) -> io::Result<()> {
        fs::rename(&self.0, target)?;
        self.0.clear();
        Ok(())
    }
}

impl Drop for PendingFile {
    fn drop(&mut self) {
        if !self.0.as_os_str().is_empty() {
            let _ = fs::remove_file(&self.0);
        }
    }
}

fn finish_encoding<W: Write>(encoder: GifLowEncoder<W>) -> io::Result<()> {
    encoder.into_inner()?.flush()
}

/// 要导出的帧范围和输出尺寸
pub(crate) struct ExportPlan {
    /// 起始帧索引
    pub start: usize,
    /// 帧数，至少为 1
    pub count: usize,
    pub width: u32,
    pub height: u32,
    pub need_resize: bool,
    /// 范围内每帧的时间戳（毫秒）
    pub timestamps: Vec<u32>,
}

impl ExportPlan {
    /// 同时清掉上一次导出留下的取消标志
    pub(crate) fn new(store: &FrameStore, opts: &ExportOptions) -> Result<Self, String> {
        let Overlay { images, marks } = &opts.overlay;
        if images.iter().any(|image| image.data.len() != image.w as usize * image.h as usize * 4) || marks.iter().any(|mark| mark.image >= images.len()) {
            return Err("invalid overlay".into());
        }
        let total_n = store.frame_count();
        if total_n == 0 {
            return Err("no frames to export".into());
        }
        let start = opts.frame_start.min(total_n - 1);
        let end = if opts.frame_end == 0 { total_n - 1 } else { opts.frame_end.min(total_n - 1) };
        let end = end.max(start);
        let (src_w, src_h) = (store.width(), store.height());
        let width = if opts.width > 0 { opts.width } else { src_w };
        let height = if opts.height > 0 { opts.height } else { src_h };
        store.set_cancel(false);
        let timestamps = store.frame_timestamps();
        if timestamps.len() <= end {
            return Err(format!("timestamps count ({}) < required ({})", timestamps.len(), end + 1));
        }
        Ok(Self {
            start,
            count: end - start + 1,
            width,
            height,
            need_resize: width != src_w || height != src_h,
            timestamps: timestamps[start..=end].to_vec(),
        })
    }

    /// 并行渲染范围内第 `from..to` 帧（解码、缩放、叠加光标），按顺序返回 RGBA
    pub(crate) fn render(&self, store: &Arc<FrameStore>, opts: &ExportOptions, from: usize, to: usize) -> Result<Vec<Vec<u8>>, String> {
        (from..to)
            .into_par_iter()
            .map(|i| {
                render_frame_rgba(
                    store,
                    self.start + i,
                    self.width,
                    self.height,
                    self.need_resize,
                    opts,
                )
            })
            .collect()
    }
}

/// 导出 GIF
///
/// 流水线步骤 (按 BATCH_SIZE 分批):
/// 1. 并行: clone_jpeg → decode JPEG → resize → RGB→RGBA → cursor blend
/// 2. 顺序: GIF encode (逐帧写入文件)
///
/// 内存峰值 ≈ BATCH_SIZE × 单帧 RGBA，远小于全量解码。
pub fn export_gif(
    store: &Arc<FrameStore>,
    opts: &ExportOptions,
    progress: Option<ProgressCallback>,
) -> Result<(), String> {
    let plan = ExportPlan::new(store, opts)?;
    let (start, n, dst_w, dst_h) = (plan.start, plan.count, plan.width, plan.height);
    let delays_cs = frame_delays(&plan.timestamps, opts.speed_multiplier, 10.0, MIN_DELAY_CS, u16::MAX as i64);

    let global_palette = build_global_palette(
        store,
        opts,
        start,
        start + n - 1,
        dst_w,
        dst_h,
        plan.need_resize,
    )?;

    // ── gif crate 编码器（固定全局调色板 + 帧差分） ──
    let target = Path::new(&opts.path);
    let (pending, file) = PendingFile::create(target).map_err(|e| format!("create file: {e}"))?;
    let writer = BufWriter::with_capacity(256 * 1024, file); // 256KB 写缓冲
    let mut encoder = GifLowEncoder::new(
        writer,
        dst_w as u16,
        dst_h as u16,
        &global_palette.palette_rgb,
    )
        .map_err(|e| format!("create encoder: {e}"))?;
    let repeat = if opts.repeat == 0 {
        GifRepeat::Infinite
    } else {
        GifRepeat::Finite(opts.repeat)
    };
    encoder.set_repeat(repeat).map_err(|e| format!("set repeat: {e}"))?;

    // ── 分批处理（仅处理 start..=end 范围内的帧） ──
    let mut canvas = Canvas::new(dst_w as usize, dst_h as usize);
    let mut prev_rgba: Option<Vec<u8>> = None;
    let mut encoded = 0usize;

    for batch_start in (0..n).step_by(BATCH_SIZE) {
        if store.is_cancelled() {
            return Err("cancelled".into());
        }

        let batch_end = (batch_start + BATCH_SIZE).min(n);
        let batch = plan.render(store, opts, batch_start, batch_end)?;

        // 顺序: 帧差分 + GIF 编码（按原始顺序）
        for (offset, rgba) in batch.into_iter().enumerate() {
            let idx = batch_start + offset;
            if store.is_cancelled() {
                return Err("cancelled".into());
            }

            let delay_cs = delays_cs[idx] as u16;

            if let Some(ref prev) = prev_rgba {
                // ── 帧差分编码 ──
                let region = canvas.advance(
                    prev,
                    &rgba,
                    &global_palette.palette_rgb,
                    &global_palette.quantizer,
                    DIFF_PARAMS,
                );
                if let Some(region) = region {
                    let mut frame = GifFrame::from_indexed_pixels(
                        region.width as u16,
                        region.height as u16,
                        region.indices,
                        Some(TRANSPARENT_INDEX),
                    );
                    frame.left = region.left as u16;
                    frame.top = region.top as u16;
                    frame.delay = delay_cs;
                    frame.dispose = DisposalMethod::Keep;

                    encoder.write_frame(&frame)
                        .map_err(|e| format!("encode frame {idx}: {e}"))?;
                } else {
                    // 完全相同帧：写 1×1 透明帧仅保留延迟
                    let mut frame = GifFrame::from_indexed_pixels(
                        1,
                        1,
                        vec![TRANSPARENT_INDEX],
                        Some(TRANSPARENT_INDEX),
                    );
                    frame.delay = delay_cs;
                    frame.dispose = DisposalMethod::Keep;

                    encoder.write_frame(&frame)
                        .map_err(|e| format!("encode frame {idx}: {e}"))?;
                }
            } else {
                // ── 首帧: 全帧编码 ──
                let indexed = canvas.start(&rgba, &global_palette.quantizer);
                let mut frame = GifFrame::from_indexed_pixels(
                    dst_w as u16, dst_h as u16, indexed, Some(TRANSPARENT_INDEX),
                );
                frame.delay = delay_cs;
                frame.dispose = DisposalMethod::Keep;

                encoder.write_frame(&frame)
                    .map_err(|e| format!("encode frame {idx}: {e}"))?;
            }

            prev_rgba = Some(rgba);
            encoded += 1;

            if let Some(ref cb) = progress {
                if !cb(encoded, n) {
                    store.set_cancel(true);
                    return Err("cancelled".into());
                }
            }
        }
        // 本批次内存在此作用域结束后释放
    }

    finish_encoding(encoder).map_err(|e| format!("finish GIF: {e}"))?;
    if store.is_cancelled() {
        return Err("cancelled".into());
    }
    pending.commit(target).map_err(|e| format!("save GIF: {e}"))
}

/// GIF 延迟的下限（厘秒）：小于 2 的延迟会被多数播放器按 10 播放。
const MIN_DELAY_CS: i64 = 2;

/// 按每帧结束时刻的绝对时间换算成 `unit_ms` 毫秒一格再求差，取整误差结转到下一帧，总时长不漂移。
/// 末帧时长取平均帧间隔。间隔不足 `min` 格时按 `min` 写，多出的时间从后面较长的间隔里扣回；
/// 一直不足时整体变慢。
pub(crate) fn frame_delays(timestamps: &[u32], speed_multiplier: f32, unit_ms: f64, min: i64, max: i64) -> Vec<u32> {
    let n = timestamps.len();
    let base = timestamps[0];
    let speed = speed_multiplier.max(0.1) as f64;
    let span_ms = timestamps[n - 1].saturating_sub(base) as f64;
    let last_ms = if n > 1 { span_ms / (n - 1) as f64 } else { 100.0 };
    let mut emitted = 0i64;
    (0..n)
        .map(|k| {
            let end_ms = if k + 1 < n {
                timestamps[k + 1].saturating_sub(base) as f64
            } else {
                span_ms + last_ms
            };
            let target = (end_ms / speed / unit_ms).round() as i64;
            let delay = (target - emitted).clamp(min, max);
            emitted += delay;
            delay as u32
        })
        .collect()
}

fn render_frame_rgba(
    store: &Arc<FrameStore>,
    idx: usize,
    dst_w: u32,
    dst_h: u32,
    need_resize: bool,
    opts: &ExportOptions,
) -> Result<Vec<u8>, String> {
    if store.is_cancelled() {
        return Err("cancelled".into());
    }

    let (jpeg_data, elapsed) = store
        .clone_jpeg(idx)
        .ok_or_else(|| format!("frame {idx} missing"))?;

    let d = jpeg::decode_to_rgb(&jpeg_data)?;
    let rgb = if need_resize {
        resize_rgb(&d.rgb, d.width, d.height, dst_w, dst_h)?
    } else {
        d.rgb
    };

    let mut rgba = rgb_to_rgba(&rgb, dst_w, dst_h);

    for mark in opts.overlay.marks.iter().filter(|mark| (mark.start_ms..mark.end_ms).contains(&elapsed)) {
        let image = &opts.overlay.images[mark.image];
        alpha_blend_sprite(&mut rgba, dst_w, dst_h, &image.data, image.w, image.h, mark.x, mark.y);
    }

    if let (Some(sprites), Some(infos)) = (&opts.cursor_sprites, &opts.cursor_infos) {
        if let Some(Some(ci)) = infos.get(idx) {
            if ci.burst_frame >= 1 && ci.burst_frame <= 3 {
                let f = (ci.burst_frame - 1) as usize;
                let burst = if ci.burst_side == 1 {
                    &sprites.burst_left[f]
                } else {
                    &sprites.burst_right[f]
                };
                let bx = ci.x - (burst.w as i32) / 2 + 6;
                let by = ci.y - (burst.h as i32) / 2 + 6;
                alpha_blend_sprite(&mut rgba, dst_w, dst_h, &burst.data, burst.w, burst.h, bx, by);
            }
            if ci.scroll != 0 {
                let scroll_sp = if ci.scroll > 0 {
                    &sprites.scroll_up
                } else {
                    &sprites.scroll_down
                };
                let sx = ci.x + sprites.cursor.w as i32 + 10;
                let sy = ci.y + sprites.cursor.h as i32 / 2 - scroll_sp.h as i32 / 2;
                alpha_blend_sprite(&mut rgba, dst_w, dst_h, &scroll_sp.data, scroll_sp.w, scroll_sp.h, sx, sy);
            }
            alpha_blend_sprite(
                &mut rgba,
                dst_w,
                dst_h,
                &sprites.cursor.data,
                sprites.cursor.w,
                sprites.cursor.h,
                ci.x,
                ci.y,
            );
        }
    }

    Ok(rgba)
}

fn build_global_palette(
    store: &Arc<FrameStore>,
    opts: &ExportOptions,
    start: usize,
    end: usize,
    dst_w: u32,
    dst_h: u32,
    need_resize: bool,
) -> Result<GlobalPalette, String> {
    let sample_indices = choose_palette_sample_indices(start, end, GLOBAL_PALETTE_MAX_SAMPLES);
    let mut sampled_rgba = Vec::new();

    for idx in sample_indices {
        let rgba = render_frame_rgba(
            store,
            idx,
            dst_w,
            dst_h,
            need_resize,
            opts,
        )?;
        append_sampled_pixels(&mut sampled_rgba, &rgba, GLOBAL_PALETTE_PIXEL_STEP);
    }

    if sampled_rgba.is_empty() {
        return Err("failed to build global palette sample".into());
    }

    let quantizer = NeuQuant::new(
        GLOBAL_PALETTE_SPEED,
        GLOBAL_PALETTE_COLORS,
        &sampled_rgba,
    );
    let mut palette_rgb = Vec::with_capacity(256 * 3);
    palette_rgb.extend_from_slice(&[0, 0, 0]);
    palette_rgb.extend_from_slice(&quantizer.color_map_rgb());

    Ok(GlobalPalette {
        palette_rgb,
        quantizer,
    })
}

fn choose_palette_sample_indices(start: usize, end: usize, max_samples: usize) -> Vec<usize> {
    let total = end - start + 1;
    if total <= max_samples {
        return (start..=end).collect();
    }

    let mut indices = Vec::with_capacity(max_samples);
    for i in 0..max_samples {
        let offset = i * (total - 1) / (max_samples - 1);
        let idx = start + offset;
        if indices.last().copied() != Some(idx) {
            indices.push(idx);
        }
    }
    indices
}

fn append_sampled_pixels(dst: &mut Vec<u8>, rgba: &[u8], pixel_step: usize) {
    for pixel in rgba.chunks_exact(4).step_by(pixel_step) {
        dst.extend_from_slice(pixel);
    }
}

// ═══════════════════════════════════════════════
//  像素格式转换 & 混合
// ═══════════════════════════════════════════════

/// RGB24 → RGBA32 (alpha = 255)
fn rgb_to_rgba(rgb: &[u8], w: u32, h: u32) -> Vec<u8> {
    let pixel_count = (w * h) as usize;
    let mut rgba = vec![0u8; pixel_count * 4];
    for i in 0..pixel_count {
        let rgb_off = i * 3;
        let rgba_off = i * 4;
        rgba[rgba_off] = rgb[rgb_off];
        rgba[rgba_off + 1] = rgb[rgb_off + 1];
        rgba[rgba_off + 2] = rgb[rgb_off + 2];
        rgba[rgba_off + 3] = 255;
    }
    rgba
}

/// 将 sprite（预乘 alpha 的 RGBA32, sw×sh）叠加到不透明的 dst (RGBA32, dw×dh) 的 (ox, oy) 位置。
///
/// - 自动裁剪超出 dst 边界的部分
/// - 跳过 alpha=0 像素
/// - 就地修改 dst，零额外分配
fn alpha_blend_sprite(
    dst: &mut [u8], dw: u32, dh: u32,
    src: &[u8], sw: u32, sh: u32,
    ox: i32, oy: i32,
) {
    let dw = dw as i32;
    let dh = dh as i32;
    let sw = sw as i32;
    let sh = sh as i32;

    // 裁剪到 dst 有效区域
    let x0 = ox.max(0);
    let y0 = oy.max(0);
    let x1 = (ox + sw).min(dw);
    let y1 = (oy + sh).min(dh);
    if x0 >= x1 || y0 >= y1 {
        return;
    }

    for dy in y0..y1 {
        let sy = dy - oy;
        for dx in x0..x1 {
            let sx = dx - ox;
            let s_off = ((sy * sw + sx) * 4) as usize;
            let d_off = ((dy * dw + dx) * 4) as usize;

            let sa = src[s_off + 3] as u32;
            if sa == 0 {
                continue;
            }
            if sa == 255 {
                dst[d_off]     = src[s_off];
                dst[d_off + 1] = src[s_off + 1];
                dst[d_off + 2] = src[s_off + 2];
                dst[d_off + 3] = 255;
            } else {
                // 预乘 alpha：src 已乘过 sa，只给底色乘剩余的覆盖率
                let da = 255 - sa;
                for c in 0..3 {
                    let value = src[s_off + c] as u32 + (dst[d_off + c] as u32 * da + 127) / 255;
                    dst[d_off + c] = value.min(255) as u8;
                }
                dst[d_off + 3] = 255;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_rgb_to_rgba() {
        let rgb = vec![10, 20, 30, 40, 50, 60];
        let rgba = rgb_to_rgba(&rgb, 2, 1);
        assert_eq!(rgba, vec![10, 20, 30, 255, 40, 50, 60, 255]);
    }

    #[test]
    fn test_blend_sprite_opaque() {
        // 2×2 dst (黑色), 1×1 sprite (红色不透明) 放在 (1,0)
        let mut dst = vec![0,0,0,255, 0,0,0,255, 0,0,0,255, 0,0,0,255];
        let src = vec![255,0,0,255];
        alpha_blend_sprite(&mut dst, 2, 2, &src, 1, 1, 1, 0);
        // 只有 (1,0) 变红
        assert_eq!(&dst[4..8], &[255,0,0,255]);
        assert_eq!(&dst[0..4], &[0,0,0,255]);
    }

    #[test]
    fn test_blend_sprite_clip() {
        // sprite 超出 dst 右边界，应裁剪
        let mut dst = vec![0,0,0,255, 0,0,0,255]; // 2×1
        let src = vec![255,0,0,255, 0,255,0,255];  // 2×1
        alpha_blend_sprite(&mut dst, 2, 1, &src, 2, 1, 1, 0);
        // 只有 (1,0) 被绘制 (红色)，(0,255,0) 被裁掉
        assert_eq!(&dst[0..4], &[0,0,0,255]);
        assert_eq!(&dst[4..8], &[255,0,0,255]);
    }

    #[test]
    fn test_blend_sprite_half_alpha() {
        let mut dst = vec![0,0,0,255]; // 1×1 黑色
        let src = vec![128,128,128,128]; // 白色半透明，预乘后
        alpha_blend_sprite(&mut dst, 1, 1, &src, 1, 1, 0, 0);
        assert_eq!(dst[0], 128);
        assert_eq!(dst[3], 255);
    }

    #[test]
    fn faint_white_on_white_stays_white() {
        // 光标抗锯齿边缘、点击波纹：白色 alpha 60 叠在白底上看不出来，不能变成灰斑
        let mut dst = vec![255,255,255,255];
        let src = vec![60,60,60,60];
        alpha_blend_sprite(&mut dst, 1, 1, &src, 1, 1, 0, 0);
        assert_eq!(&dst[..], &[255,255,255,255]);
        // 半透明黑叠白：按覆盖率变暗，不会被二次乘暗
        let mut dst = vec![255,255,255,255];
        let src = vec![0,0,0,128];
        alpha_blend_sprite(&mut dst, 1, 1, &src, 1, 1, 0, 0);
        assert_eq!(dst[0], 127);
    }

    #[test]
    fn test_blend_sprite_negative_offset() {
        // sprite 部分超出 dst 左边界
        let mut dst = vec![0,0,0,255, 0,0,0,255]; // 2×1
        let src = vec![255,0,0,255, 0,255,0,255];  // 2×1
        alpha_blend_sprite(&mut dst, 2, 1, &src, 2, 1, -1, 0);
        // sprite[0] 在 dst(-1,0) 被裁掉，sprite[1] 在 dst(0,0)
        assert_eq!(&dst[0..4], &[0,255,0,255]);
        assert_eq!(&dst[4..8], &[0,0,0,255]);
    }

    /// 导出 → 回读 GIF 逐帧合成画布，与存储的帧比较
    #[test]
    fn export_reproduces_the_stored_frames() {
        use crate::frame_store::{FrameStore, RecordConfig};

        const W: usize = 96;
        const H: usize = 64;
        const FRAMES: usize = 12;

        let store = Arc::new(FrameStore::new(
            W as u32,
            H as u32,
            10,
            RecordConfig { jpeg_quality: 90, ..Default::default() },
        ));
        for f in 0..FRAMES {
            let mut rgb = vec![240u8; W * H * 3];
            let mut paint = |x: usize, y: usize, c: [u8; 3]| {
                rgb[(y * W + x) * 3..(y * W + x) * 3 + 3].copy_from_slice(&c);
            };
            for y in (8..H).step_by(12) {
                for x in 4..W - 4 {
                    paint(x, y, [30, 90, 200]);
                }
            }
            for y in 20..36 {
                for x in 5 + f * 6..21 + f * 6 {
                    paint(x.min(W - 1), y, [200, 60, 40]);
                }
            }
            store.push_rgb(&rgb, (f * 100) as u32).unwrap();
        }

        let path = std::env::temp_dir().join(format!("jietuba_export_test_{}.gif", std::process::id()));
        let opts = ExportOptions {
            path: path.to_string_lossy().into_owned(),
            width: 0,
            height: 0,
            repeat: 0,
            frame_start: 0,
            frame_end: 0,
            cursor_sprites: None,
            cursor_infos: None,
            overlay: Overlay::default(),
            speed_multiplier: 1.0,
        };
        let exported = export_gif(&store, &opts, None);

        let mut decode = gif::DecodeOptions::new();
        decode.set_color_output(gif::ColorOutput::RGBA);
        let decoded = exported
            .and_then(|()| File::open(&path).map_err(|e| e.to_string()))
            .and_then(|file| decode.read_info(file).map_err(|e| e.to_string()));
        let mut decoder = match decoded {
            Ok(d) => d,
            Err(e) => {
                let _ = std::fs::remove_file(&path);
                panic!("export or open failed: {e}");
            }
        };

        let mut canvas = vec![0u8; W * H * 4];
        let mut count = 0;
        let mut total_err = 0u64;
        while let Some(frame) = decoder.read_next_frame().unwrap() {
            let (fl, ft, fw, fh) = (frame.left as usize, frame.top as usize, frame.width as usize, frame.height as usize);
            for y in 0..fh {
                for x in 0..fw {
                    let s = (y * fw + x) * 4;
                    if frame.buffer[s + 3] != 0 {
                        let d = ((ft + y) * W + fl + x) * 4;
                        canvas[d..d + 4].copy_from_slice(&frame.buffer[s..s + 4]);
                    }
                }
            }
            let stored = store.get_frame_rgb(count, 0, 0).unwrap();
            for i in 0..W * H {
                for c in 0..3 {
                    let err = (canvas[i * 4 + c] as i32 - stored[i * 3 + c] as i32).unsigned_abs();
                    assert!(err <= 40, "frame {count} pixel {i} channel {c}: error {err}");
                    total_err += err as u64;
                }
            }
            count += 1;
        }
        let _ = std::fs::remove_file(&path);

        assert_eq!(count, FRAMES);
        let mean = total_err as f64 / (FRAMES * W * H * 3) as f64;
        assert!(mean < 2.0, "mean abs error {mean}");
    }

    fn store_with_timestamps(timestamps: &[u32]) -> Arc<FrameStore> {
        use crate::frame_store::RecordConfig;
        const W: usize = 16;
        const H: usize = 12;
        let store = Arc::new(FrameStore::new(W as u32, H as u32, 10, RecordConfig::default()));
        for (f, &ts) in timestamps.iter().enumerate() {
            let mut rgb = vec![230u8; W * H * 3];
            let x = f % W;
            for y in 0..H {
                rgb[(y * W + x) * 3..(y * W + x) * 3 + 3].copy_from_slice(&[20, 40, 200]);
            }
            store.push_rgb(&rgb, ts).unwrap();
        }
        store
    }

    #[test]
    fn an_overlay_covers_its_recorded_time_only() {
        let store = store_with_timestamps(&[0, 100, 200, 300]);
        let mark = |image| vec![OverlayMark { start_ms: 100, end_ms: 300, image, x: 8, y: 6 }];
        let mut opts = ExportOptions {
            path: String::new(), width: 0, height: 0, repeat: 0,
            frame_start: 0, frame_end: 0, cursor_sprites: None, cursor_infos: None, speed_multiplier: 2.0,
            overlay: Overlay { images: vec![Sprite { data: [255, 0, 0, 255].repeat(4), w: 2, h: 2 }], marks: mark(0) },
        };
        let covered = |opts: &ExportOptions| {
            let plan = ExportPlan::new(&store, opts).unwrap();
            let red = |frame: &Vec<u8>| frame[(7 * 16 + 9) * 4..][..3] == [255, 0, 0];
            plan.render(&store, opts, 0, plan.count).unwrap().iter().map(red).collect::<Vec<_>>()
        };
        assert_eq!(covered(&opts), [false, true, true, false]);
        opts.frame_start = 2;
        assert_eq!(covered(&opts), [true, false]);
        opts.overlay.marks = mark(1);
        assert!(ExportPlan::new(&store, &opts).is_err());
    }

    #[test]
    fn cancelled_export_preserves_existing_file() {
        let dir = std::env::temp_dir().join(format!("jietuba_gif_cancel_{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let path = dir.join("existing.gif");
        fs::write(&path, b"original").unwrap();
        let opts = ExportOptions {
            path: path.to_string_lossy().into_owned(), width: 0, height: 0, repeat: 0,
            frame_start: 0, frame_end: 0, cursor_sprites: None, cursor_infos: None, overlay: Overlay::default(), speed_multiplier: 1.0,
        };
        let store = store_with_timestamps(&[0, 100]);
        let result = export_gif(&store, &opts, Some(Box::new(|_, _| false)));
        let contents = fs::read(&path).unwrap();
        assert_eq!(fs::read_dir(&dir).unwrap().count(), 1);
        #[cfg(windows)]
        {
            use std::os::windows::fs::OpenOptionsExt;
            let lock = File::options().read(true).share_mode(0).open(&path).unwrap();
            assert!(export_gif(&store, &opts, None).is_err());
            drop(lock);
            assert_eq!(fs::read(&path).unwrap(), b"original");
            assert_eq!(fs::read_dir(&dir).unwrap().count(), 1);
        }
        export_gif(&store, &opts, None).unwrap();
        let saved = fs::read(&path).unwrap();
        fs::remove_file(path).unwrap();
        fs::remove_dir(dir).unwrap();
        assert_eq!(result.unwrap_err(), "cancelled");
        assert!(contents == b"original", "cancelled export replaced 8 bytes with {} bytes", contents.len());
        assert!(saved.starts_with(b"GIF89a") && saved.ends_with(&[0x3b]));
    }

    #[test]
    fn finish_reports_trailer_and_flush_errors() {
        struct FailAtEnd(bool);
        impl Write for FailAtEnd {
            fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
                if self.0 && bytes == [0x3b] {
                    return Err(io::Error::other("trailer"));
                }
                Ok(bytes.len())
            }
            fn flush(&mut self) -> io::Result<()> {
                Err(io::Error::other("flush"))
            }
        }
        for (trailer, error) in [(true, "trailer"), (false, "flush")] {
            let encoder = GifLowEncoder::new(FailAtEnd(trailer), 1, 1, &[]).unwrap();
            assert_eq!(finish_encoding(encoder).unwrap_err().to_string(), error);
        }
    }

    /// 导出后回读，返回每帧延迟（厘秒）和合成后的画面
    fn export_and_read(store: &Arc<FrameStore>, speed: f32, tag: &str) -> (Vec<u16>, Vec<Vec<u8>>) {
        let path = std::env::temp_dir().join(format!(
            "jietuba_delay_test_{}_{tag}.gif",
            std::process::id()
        ));
        let opts = ExportOptions {
            path: path.to_string_lossy().into_owned(),
            width: 0,
            height: 0,
            repeat: 0,
            frame_start: 0,
            frame_end: 0,
            cursor_sprites: None,
            cursor_infos: None,
            overlay: Overlay::default(),
            speed_multiplier: speed,
        };
        let exported = export_gif(store, &opts, None);
        let mut decode = gif::DecodeOptions::new();
        decode.set_color_output(gif::ColorOutput::RGBA);
        let result = exported
            .and_then(|()| File::open(&path).map_err(|e| e.to_string()))
            .and_then(|file| decode.read_info(file).map_err(|e| e.to_string()))
            .and_then(|mut decoder| {
                let (w, h) = (decoder.width() as usize, decoder.height() as usize);
                let mut canvas = vec![0u8; w * h * 4];
                let mut delays = Vec::new();
                let mut frames = Vec::new();
                while let Some(frame) = decoder.read_next_frame().map_err(|e| e.to_string())? {
                    let (fl, ft, fw) = (frame.left as usize, frame.top as usize, frame.width as usize);
                    for y in 0..frame.height as usize {
                        for x in 0..fw {
                            let s = (y * fw + x) * 4;
                            if frame.buffer[s + 3] != 0 {
                                let d = ((ft + y) * w + fl + x) * 4;
                                canvas[d..d + 4].copy_from_slice(&frame.buffer[s..s + 4]);
                            }
                        }
                    }
                    delays.push(frame.delay);
                    frames.push(canvas.clone());
                }
                Ok((delays, frames))
            });
        let _ = std::fs::remove_file(&path);
        result.unwrap_or_else(|e| panic!("export or read failed: {e}"))
    }

    fn timestamps_at(fps: u32, count: usize) -> Vec<u32> {
        (0..count)
            .map(|i| (i as f64 * 1000.0 / fps as f64).round() as u32)
            .collect()
    }

    /// 每个前缀的累计延迟都贴着时间戳：误差不随帧数累积
    #[test]
    fn exported_delays_follow_the_timestamps() {
        for fps in [5u32, 10, 16, 24, 48] {
            let ts = timestamps_at(fps, 120);
            let (delays, _) = export_and_read(&store_with_timestamps(&ts), 1.0, &format!("fps{fps}"));
            assert_eq!(delays.len(), ts.len(), "fps {fps}");
            let mut elapsed_ms = 0i64;
            for k in 0..ts.len() - 1 {
                elapsed_ms += delays[k] as i64 * 10;
                let expected = (ts[k + 1] - ts[0]) as i64;
                assert!(
                    (elapsed_ms - expected).abs() <= 10,
                    "fps {fps}: after frame {k} GIF is at {elapsed_ms} ms, timestamps say {expected} ms"
                );
            }
        }
    }

    /// 小于 2cs 的延迟会被播放器当成 10cs，任何帧率都不能写出来
    #[test]
    fn exported_delays_are_never_below_two_centiseconds() {
        for fps in [48u32, 60, 100] {
            let ts = timestamps_at(fps, 60);
            let (delays, _) = export_and_read(&store_with_timestamps(&ts), 1.0, &format!("min{fps}"));
            assert!(delays.iter().all(|&d| d >= 2), "fps {fps}: {delays:?}");
        }
    }

    #[test]
    fn double_speed_halves_the_duration_and_keeps_the_pixels() {
        for fps in [8u32, 15, 24] {
            let ts = timestamps_at(fps, 120);
            let store = store_with_timestamps(&ts);
            let (slow, slow_frames) = export_and_read(&store, 1.0, &format!("x1_{fps}"));
            let (fast, fast_frames) = export_and_read(&store, 2.0, &format!("x2_{fps}"));
            assert_eq!(slow_frames, fast_frames, "fps {fps}");
            let slow_total: i64 = slow.iter().map(|&d| d as i64).sum();
            let fast_total: i64 = fast.iter().map(|&d| d as i64).sum();
            let one_frame_cs = (1000 / fps / 10) as i64 + 1;
            assert!(
                (slow_total - 2 * fast_total).abs() <= one_frame_cs,
                "fps {fps}: 1x {slow_total} cs, 2x {fast_total} cs"
            );
        }
    }
}
