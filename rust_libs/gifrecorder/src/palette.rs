//! GIF 的全局调色板 — 所有帧共用一套颜色，从整段录制里取样得出
//!
//! 主色由 [`NeuQuant`] 按像素数量训练，只出现一会儿或面积很小的鲜艳颜色会被它并进相近的
//! 灰色。另留几格给这类颜色，用不满的再补给误差最大的主色。

use color_quant::NeuQuant;
use rayon::prelude::*;

use crate::frame_diff::{Nearest, TRANSPARENT_INDEX};

/// 除去透明项后的颜色数
const COLORS: usize = 255;
/// 最多留给小面积颜色的格数
const RARE_COLORS: usize = 16;
/// 与已有颜色的距离（平方）在这以内就看不出差别，不值得占一格
const RARE_MIN_DISTANCE: u32 = 12 * 12;
/// 在某一帧里至少占画面的这个比例，才算一块颜色而不是压缩噪点
const RARE_MIN_AREA: usize = 20_000;
const TRAIN_SPEED: i32 = 10;
/// 训练用的像素总数是一帧的几倍，与取样帧数无关
const TRAIN_FRAMES: usize = 3;
/// 每隔几个像素统计一次颜色
const COUNT_STEP: usize = 3;

/// 取样的间隔和最少帧数
const SAMPLE_INTERVAL_MS: u64 = 500;
const MIN_SAMPLES: usize = 120;

/// 按时间均匀取样的帧，总数不足时全取。`timestamps` 递增。
pub(crate) fn sample_frames(timestamps: &[u32]) -> Vec<usize> {
    let (Some(&first), Some(&last)) = (timestamps.first(), timestamps.last()) else { return Vec::new() };
    let span = u64::from(last - first);
    let wanted = MIN_SAMPLES.max((span / SAMPLE_INTERVAL_MS) as usize + 1);
    if timestamps.len() <= wanted {
        return (0..timestamps.len()).collect();
    }
    let mut frames: Vec<usize> = (0..wanted as u64)
        .map(|i| {
            let time = u64::from(first) + span * i / (wanted as u64 - 1);
            timestamps.partition_point(|&t| u64::from(t) <= time) - 1
        })
        .collect();
    frames.dedup();
    frames
}

/// 每通道 5 位的一格颜色
#[derive(Clone, Copy, Default)]
struct Cell {
    count: u64,
    /// 单独一帧里最多有多少像素
    most: u32,
    sum: [u64; 3],
}

const CELLS: usize = 1 << 15;

fn cell_of(pixel: &[u8]) -> usize {
    (pixel[0] as usize >> 3) << 10 | (pixel[1] as usize >> 3) << 5 | pixel[2] as usize >> 3
}

/// 逐批收集取样帧的颜色
pub(crate) struct Samples {
    /// 训练用的像素
    train: Vec<u8>,
    train_step: usize,
    cells: Vec<Cell>,
    frame_pixels: usize,
}

impl Samples {
    /// `frames` 是一共要收集几帧
    pub(crate) fn new(frame_pixels: usize, frames: usize) -> Self {
        // 奇数步长，免得在偶数宽度的画面上总取到同样几列
        let train_step = frames / TRAIN_FRAMES | 1;
        Self { train: Vec::new(), train_step, cells: vec![Cell::default(); CELLS], frame_pixels }
    }

    pub(crate) fn add(&mut self, frames: &[Vec<u8>]) {
        let counted: Vec<(Vec<u8>, Vec<Cell>)> = frames
            .par_iter()
            .map(|rgba| {
                let train = rgba.chunks_exact(4).step_by(self.train_step).flatten().copied().collect();
                let mut cells = vec![Cell::default(); CELLS];
                for pixel in rgba.chunks_exact(4).step_by(COUNT_STEP) {
                    let cell = &mut cells[cell_of(pixel)];
                    cell.most += 1;
                    (0..3).for_each(|c| cell.sum[c] += u64::from(pixel[c]));
                }
                (train, cells)
            })
            .collect();
        for (train, cells) in counted {
            self.train.extend_from_slice(&train);
            for (total, one) in self.cells.iter_mut().zip(&cells) {
                total.count += u64::from(one.most);
                total.most = total.most.max(one.most);
                (0..3).for_each(|c| total.sum[c] += one.sum[c]);
            }
        }
    }

    pub(crate) fn palette(&self) -> Palette {
        let common = NeuQuant::new(TRAIN_SPEED, COLORS - RARE_COLORS, &self.train);
        let mut rgb = vec![0; 3];
        rgb.extend_from_slice(&common.color_map_rgb());
        let extra = self.extra_colors(&rgb[3..]);
        rgb.extend(extra.iter().flatten());
        rgb.resize((COLORS + 1) * 3, 0);
        Palette { rgb, common, extra }
    }

    /// 主色之外的颜色：先挑主色差得远、又成一块的，剩下的格子给误差总量最大的
    fn extra_colors(&self, common: &[u8]) -> Vec<[u8; 3]> {
        struct Candidate {
            color: [u8; 3],
            count: u64,
            area: u32,
            error: u32,
        }
        let mut candidates: Vec<Candidate> = self
            .cells
            .iter()
            .enumerate()
            .filter(|(_, cell)| cell.count > 0)
            .map(|(index, cell)| {
                let color = cell.sum.map(|sum| (sum / cell.count) as u8);
                let error = common.chunks_exact(3).map(|known| distance(&color, known)).min().unwrap_or(u32::MAX);
                Candidate { color, count: cell.count, area: self.patch_area(index), error }
            })
            .collect();
        let min_pixels = (self.frame_pixels / COUNT_STEP / RARE_MIN_AREA).max(8) as u32;
        let rare = |c: &Candidate| {
            let visible = c.area >= min_pixels && c.error >= RARE_MIN_DISTANCE;
            if visible { f64::from(c.error) * f64::from(c.area).sqrt() } else { 0.0 }
        };
        let common = |c: &Candidate| f64::from(c.error) * c.count as f64;

        let mut extra = Vec::with_capacity(RARE_COLORS);
        for weight in [&rare as &dyn Fn(&Candidate) -> f64, &common] {
            while extra.len() < RARE_COLORS {
                let Some(best) = candidates.iter().max_by(|a, b| weight(a).total_cmp(&weight(b))).filter(|c| weight(c) > 0.0) else { break };
                let color = best.color;
                extra.push(color);
                for candidate in &mut candidates {
                    candidate.error = candidate.error.min(distance(&candidate.color, &color));
                }
            }
        }
        extra
    }

    /// 以这一格为中心的一片颜色有多大；不是其中最多的一格时为 0。
    /// 压缩噪点会把一小块纯色散到相邻的几格里。
    fn patch_area(&self, index: usize) -> u32 {
        let near = |shift: usize| {
            let at = index >> shift & 31;
            at.saturating_sub(1)..=(at + 1).min(31)
        };
        let around = near(10)
            .flat_map(|r| near(5).flat_map(move |g| near(0).map(move |b| r << 10 | g << 5 | b)))
            .map(|cell| self.cells[cell].most);
        let (most, area) = around.fold((0, 0), |(most, area), one| (one.max(most), area + one));
        if self.cells[index].most == most { area } else { 0 }
    }
}

pub(crate) struct Palette {
    /// 第 0 项留给透明，然后是主色和另加的颜色
    pub(crate) rgb: Vec<u8>,
    common: NeuQuant,
    extra: Vec<[u8; 3]>,
}

impl Nearest for Palette {
    fn index_of(&self, pixel: &[u8]) -> u8 {
        let first = TRANSPARENT_INDEX as usize + 1;
        let index = self.common.index_of(pixel) + first;
        let mut best = (index, distance(pixel, &self.rgb[index * 3..]));
        for (i, color) in self.extra.iter().enumerate() {
            let error = distance(pixel, color);
            if error < best.1 {
                best = (first + COLORS - RARE_COLORS + i, error);
            }
        }
        best.0 as u8
    }
}

fn distance(a: &[u8], b: &[u8]) -> u32 {
    (0..3).map(|c| u32::from(a[c].abs_diff(b[c])).pow(2)).sum()
}

#[cfg(test)]
mod tests {
    use super::*;

    const W: usize = 200;
    const H: usize = 100;

    /// 颜色很多的渐变，左上角 `side` 见方的一块换成 `patch` 给出的颜色
    fn frame(side: usize, patch: impl Fn(usize) -> [u8; 3]) -> Vec<u8> {
        (0..W * H)
            .flat_map(|i| {
                let (x, y) = (i % W, i / W);
                let [r, g, b] = if x < side && y < side { patch(y * side + x) } else { [x as u8, (y * 2) as u8, 128] };
                [r, g, b, 255]
            })
            .collect()
    }

    fn plain() -> Vec<u8> {
        frame(0, |_| [0; 3])
    }

    fn palette_of(frames: &[Vec<u8>]) -> Palette {
        let mut samples = Samples::new(W * H, frames.len());
        frames.chunks(8).for_each(|batch| samples.add(batch));
        samples.palette()
    }

    fn shown(palette: &Palette, color: [u8; 3]) -> Vec<u8> {
        let index = palette.index_of(&[color[0], color[1], color[2], 255]) as usize;
        palette.rgb[index * 3..index * 3 + 3].to_vec()
    }

    #[test]
    fn samples_cover_the_whole_recording_by_time() {
        let every = |count: u32, ms: u32| (0..count).map(|i| i * ms).collect::<Vec<_>>();
        assert_eq!(sample_frames(&[]), Vec::<usize>::new());
        assert_eq!(sample_frames(&every(100, 40)), (0..100).collect::<Vec<_>>());
        for (timestamps, wanted) in [(every(24 * 20, 41), 120), (every(24 * 1800, 41), 3543)] {
            let frames = sample_frames(&timestamps);
            assert_eq!(frames.len(), wanted);
            assert_eq!((frames[0], *frames.last().unwrap()), (0, timestamps.len() - 1));
            assert!(frames.windows(2).all(|pair| timestamps[pair[1]] - timestamps[pair[0]] <= 550));
        }
        // 前半段几乎没有帧，后半段很密：两边按时间各占一半
        let mut uneven = vec![0, 30_000];
        uneven.extend((1..=3000).map(|i| 30_000 + i * 10));
        let frames = sample_frames(&uneven);
        assert_eq!(&frames[..2], &[0, 1]);
        assert!((58..=62).contains(&frames.len()), "{}", frames.len());
    }

    #[test]
    fn small_vivid_colours_that_show_briefly_are_kept() {
        let green = [20, 235, 10];
        let mut frames = vec![plain(); 119];
        frames.insert(60, frame(6, |_| green));
        let palette = palette_of(&frames);
        assert!(distance(&shown(&palette, green), &green) < 40, "{:?}", shown(&palette, green));
    }

    #[test]
    fn a_small_patch_scattered_by_compression_noise_still_counts() {
        let green = [20, 235, 12];
        let noisy = |i: usize| [green[0] + [0, 5, 10][i % 3], green[1] - [0, 5, 10][i / 3 % 3], green[2] + [0, 5, 10][i / 9 % 3]];
        let mut frames = vec![plain(); 119];
        frames.insert(60, frame(7, noisy));
        let palette = palette_of(&frames);
        assert!(distance(&shown(&palette, green), &green) < 300, "{:?}", shown(&palette, green));
    }

    #[test]
    fn entries_no_rare_colour_needs_go_to_the_common_ones() {
        // 主色已经够密，没有一格离得远
        let soft: Vec<u8> = (0..W * H).flat_map(|i| [(i % W / 2) as u8, (i / W) as u8, 128, 255]).collect();
        let palette = palette_of(&[soft]);
        assert_eq!(palette.extra.len(), RARE_COLORS);
        assert_eq!(palette.rgb.len(), 256 * 3);
    }

    #[test]
    fn training_stays_bounded_however_many_frames_are_sampled() {
        for count in [1, 12, 120, 400] {
            let mut samples = Samples::new(W * H, count);
            (0..count).for_each(|_| samples.add(&[plain()]));
            let frames = samples.train.len() as f64 / (W * H * 4) as f64;
            assert!((0.9..=TRAIN_FRAMES as f64 + 0.1).contains(&frames), "{count}: {frames}");
        }
    }
}
