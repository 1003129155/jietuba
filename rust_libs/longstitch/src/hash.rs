//! 行哈希：每行一个平均色哈希和一个逐像素指纹，直接在 RGBA 像素缓冲区上算。

use rayon::prelude::*;

/// 去掉右侧忽略区后的宽度；忽略区不比行窄时整行都算。
pub(crate) fn effective_width(width: u32, ignore_right_pixels: u32) -> u32 {
    if ignore_right_pixels > 0 && width > ignore_right_pixels {
        width - ignore_right_pixels
    } else {
        width
    }
}

/// 每行第 [x_start, x_end) 列的平均色哈希，`raw` 是行宽为 `width` 像素的 RGBA 缓冲区。
pub(crate) fn compute_row_hashes_cols(
    raw: &[u8],
    width: u32,
    y_start: u32,
    y_end: u32,
    x_start: u32,
    x_end: u32,
) -> Vec<u64> {
    let stride = (width * 4) as usize;
    let height = if stride == 0 { 0 } else { (raw.len() / stride) as u32 };
    let y_start = y_start.min(height);
    let y_end = y_end.min(height).max(y_start);
    let x_end = x_end.min(width);
    let x_start = x_start.min(x_end);

    (y_start..y_end)
        .into_par_iter()
        .map(|y| {
            let mut r_sum: u64 = 0;
            let mut g_sum: u64 = 0;
            let mut b_sum: u64 = 0;
            let pixel_count = (x_end - x_start) as u64;

            let row_start = y as usize * stride;
            let row_data = &raw[row_start + x_start as usize * 4..row_start + x_end as usize * 4];
            for chunk in row_data.chunks_exact(4) {
                r_sum += chunk[0] as u64;
                g_sum += chunk[1] as u64;
                b_sum += chunk[2] as u64;
            }

            if pixel_count > 0 {
                let r_mean = ((r_sum / pixel_count) / 8) * 8;
                let g_mean = ((g_sum / pixel_count) / 8) * 8;
                let b_mean = ((b_sum / pixel_count) / 8) * 8;

                r_mean
                    .wrapping_mul(73856093)
                    .wrapping_add(g_mean.wrapping_mul(19349663))
                    .wrapping_add(b_mean.wrapping_mul(83492791))
            } else {
                0
            }
        })
        .collect()
}

/// 每行第 [x_start, x_end) 列的逐像素指纹：只有这些列像素完全相同的两行才相等，只差几个字的两行也分得开。
pub(crate) fn compute_row_fingerprints_cols(
    raw: &[u8],
    width: u32,
    y_start: u32,
    y_end: u32,
    x_start: u32,
    x_end: u32,
) -> Vec<u64> {
    const K: u64 = 0x517c_c1b7_2722_0a95;
    let stride = (width * 4) as usize;
    let height = if stride == 0 { 0 } else { (raw.len() / stride) as u32 };
    let y_start = y_start.min(height);
    let y_end = y_end.min(height).max(y_start);
    let x_end = x_end.min(width);
    let x_start = x_start.min(x_end);

    (y_start..y_end)
        .into_par_iter()
        .map(|y| {
            let row_start = y as usize * stride;
            let row = &raw[row_start + x_start as usize * 4..row_start + x_end as usize * 4];
            // 每步都是可逆变换，只差一个字的两行不会撞上
            let mut words = row.chunks_exact(8);
            let mut h = 0u64;
            for word in &mut words {
                h = (h.rotate_left(5) ^ u64::from_le_bytes(word.try_into().unwrap())).wrapping_mul(K);
            }
            for &byte in words.remainder() {
                h = (h.rotate_left(5) ^ byte as u64).wrapping_mul(K);
            }
            h
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use image::{Rgba, RgbaImage};

    #[test]
    fn a_row_range_hashes_like_the_same_rows_of_the_whole() {
        let img = RgbaImage::from_fn(100, 80, |x, y| {
            Rgba([
                ((x * 3 + y * 5) % 255) as u8,
                ((x * 7 + y * 11) % 255) as u8,
                ((x * 13 + y * 17) % 255) as u8,
                255,
            ])
        });
        let coarse = compute_row_hashes_cols(img.as_raw(), 100, 0, 80, 0, 100);
        let exact = compute_row_fingerprints_cols(img.as_raw(), 100, 0, 80, 0, 100);
        assert_eq!(coarse.len(), 80);
        assert_eq!(compute_row_hashes_cols(img.as_raw(), 100, 20, 65, 0, 100), coarse[20..65]);
        assert_eq!(compute_row_fingerprints_cols(img.as_raw(), 100, 20, 65, 0, 100), exact[20..65]);
    }

    #[test]
    fn fingerprints_tell_rows_with_the_same_average_apart() {
        // 两行墨点一样多、只是位置不同：平均色哈希相同，指纹不同；第 56 列以后的差别不算
        let img = RgbaImage::from_fn(64, 3, |x, y| {
            let ink = match y {
                0 => (10..14).contains(&x),
                1 => (30..34).contains(&x),
                _ => (10..14).contains(&x) || x == 60,
            };
            if ink { Rgba([0, 0, 0, 255]) } else { Rgba([255, 255, 255, 255]) }
        });
        let coarse = compute_row_hashes_cols(img.as_raw(), 64, 0, 3, 0, 56);
        let exact = compute_row_fingerprints_cols(img.as_raw(), 64, 0, 3, 0, 56);
        assert_eq!(coarse[0], coarse[1]);
        assert_ne!(exact[0], exact[1]);
        assert_eq!(exact[0], exact[2]);
    }

    #[test]
    fn a_column_range_hashes_like_the_same_columns_cut_out() {
        let img = RgbaImage::from_fn(64, 40, |x, y| {
            Rgba([((x * 7 + y * 3) % 251) as u8, ((x * 5 + y * 11) % 241) as u8, ((x ^ y) * 13 % 239) as u8, 255])
        });
        let cut = image::imageops::crop_imm(&img, 10, 0, 40, 40).to_image();
        assert_eq!(compute_row_hashes_cols(img.as_raw(), 64, 5, 30, 10, 50), compute_row_hashes_cols(cut.as_raw(), 40, 5, 30, 0, 40));
        assert_eq!(
            compute_row_fingerprints_cols(img.as_raw(), 64, 5, 30, 10, 50),
            compute_row_fingerprints_cols(cut.as_raw(), 40, 5, 30, 0, 40)
        );
    }

    #[test]
    fn the_ignored_right_edge_is_cut_unless_it_covers_the_row() {
        assert_eq!(effective_width(64, 8), 56);
        assert_eq!(effective_width(64, 0), 64);
        assert_eq!(effective_width(8, 8), 8);
        assert_eq!(effective_width(8, 20), 8);
    }
}
