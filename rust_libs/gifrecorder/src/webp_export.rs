//! 动图 WebP 导出：逐帧渲染与 GIF 共用，每帧只写变化的方块，封装成 RIFF/ANMF。
//!
//! 单张画面的压缩交给调用方传入的编码器，这里不带 WebP 编码库：完整程序已静态链接了一份，
//! 再带一份会符号冲突。

use std::fs::File;
use std::io::{self, BufWriter, Seek, SeekFrom, Write};
use std::path::Path;
use std::sync::Arc;

use rayon::prelude::*;

use crate::frame_store::FrameStore;
use crate::gif_export::{frame_delays, ExportOptions, ExportPlan, PendingFile, ProgressCallback};

/// 把一张 RGBA 画面压缩成完整的单张 WebP 文件：(rgba, 宽, 高, 是否全不透明)。会被多个线程同时调用。
pub type PictureEncoder<'a> = dyn Fn(&[u8], u32, u32, bool) -> Result<Vec<u8>, String> + Sync + 'a;

/// 每批并行渲染和压缩的帧数
const BATCH_SIZE: usize = 8;
/// 比较的方块边长。与 JPEG 解码块和 WebP 宏块对齐；也保证帧的偏移是偶数，格式只能记偶数偏移。
const BLOCK: usize = 16;
/// 变化的方块占变化区域的该比例以上时，整个区域不透明写出，省掉透明通道
const DENSE_RATIO: f32 = 0.9;
/// 不超过 10 毫秒的帧会被浏览器按 100 毫秒播放
const MIN_DELAY_MS: i64 = 11;
/// 格式里帧时长只有 24 位
const MAX_DELAY_MS: u32 = 0xFF_FFFF;
/// 有损画面的边长上限
const MAX_SIDE: u32 = 16383;

const FLAG_ANIMATION: u8 = 0x02;
const FLAG_ALPHA: u8 = 0x10;
const FRAME_NO_BLEND: u8 = 0x02;

/// 要写出的一块画面，未变化的方块透明
struct Region {
    left: usize,
    top: usize,
    width: usize,
    height: usize,
    rgba: Vec<u8>,
    opaque: bool,
}

/// 压缩好、等着确定时长的一帧
struct Frame {
    region: Region,
    /// ALPH、VP8 或 VP8L 数据块
    chunks: Vec<u8>,
    duration: u32,
}

/// `cur` 相对 `prev` 变化的区域；完全相同返回 `None`
fn changed_region(prev: &[u8], cur: &[u8], width: usize, height: usize) -> Option<Region> {
    let stride = width * 4;
    let columns = width.div_ceil(BLOCK);
    let block_rows: Vec<Vec<bool>> = prev
        .chunks(stride * BLOCK)
        .zip(cur.chunks(stride * BLOCK))
        .map(|(old, new)| {
            let mut changed = vec![false; columns];
            for (old, new) in old.chunks_exact(stride).zip(new.chunks_exact(stride)) {
                if old == new {
                    continue;
                }
                for (flag, (a, b)) in changed.iter_mut().zip(old.chunks(BLOCK * 4).zip(new.chunks(BLOCK * 4))) {
                    *flag |= a != b;
                }
            }
            changed
        })
        .collect();

    let first_row = block_rows.iter().position(|row| row.contains(&true))?;
    let last_row = block_rows.iter().rposition(|row| row.contains(&true))?;
    let rows = &block_rows[first_row..=last_row];
    let first_column = rows.iter().filter_map(|row| row.iter().position(|&c| c)).min()?;
    let last_column = rows.iter().filter_map(|row| row.iter().rposition(|&c| c)).max()?;
    let changed = rows.iter().flatten().filter(|&&c| c).count();
    let opaque = changed as f32 >= DENSE_RATIO * (rows.len() * (last_column - first_column + 1)) as f32;

    let (left, top) = (first_column * BLOCK, first_row * BLOCK);
    let (right, bottom) = (((last_column + 1) * BLOCK).min(width), ((last_row + 1) * BLOCK).min(height));
    let mut rgba = Vec::with_capacity((right - left) * (bottom - top) * 4);
    for y in top..bottom {
        let start = rgba.len();
        rgba.extend_from_slice(&cur[y * stride + left * 4..y * stride + right * 4]);
        if !opaque {
            for (pixels, &c) in rgba[start..].chunks_mut(BLOCK * 4).zip(&block_rows[y / BLOCK][first_column..]) {
                if !c {
                    pixels.fill(0);
                }
            }
        }
    }
    Some(Region { left, top, width: right - left, height: bottom - top, rgba, opaque })
}

fn padded(len: usize) -> usize {
    len + (len & 1)
}

/// 从单张 WebP 文件里取出画面数据块，动图的每一帧只装这些
fn picture_chunks(webp: &[u8]) -> Result<Vec<u8>, String> {
    if webp.len() < 12 || &webp[..4] != b"RIFF" || &webp[8..12] != b"WEBP" {
        return Err("encoder returned no WebP file".into());
    }
    let mut out = Vec::with_capacity(webp.len());
    let mut has_picture = false;
    let mut rest = &webp[12..];
    while rest.len() >= 8 {
        let len = u32::from_le_bytes([rest[4], rest[5], rest[6], rest[7]]) as usize;
        let end = 8 + padded(len);
        if rest.len() < end {
            return Err("truncated WebP file".into());
        }
        if matches!(&rest[..4], b"ALPH" | b"VP8 " | b"VP8L") {
            has_picture |= &rest[..4] != b"ALPH";
            out.extend_from_slice(&rest[..end]);
        }
        rest = &rest[end..];
    }
    if has_picture { Ok(out) } else { Err("WebP file without a picture".into()) }
}

fn u24(value: usize) -> [u8; 3] {
    [value as u8, (value >> 8) as u8, (value >> 16) as u8]
}

/// 动图文件：先写占位的文件头，写完全部帧再回填总长度
struct AnimationWriter {
    out: BufWriter<File>,
    /// 已写出的字节数
    written: u64,
}

impl AnimationWriter {
    fn new(file: File, width: usize, height: usize, repeat: u16) -> io::Result<Self> {
        let mut writer = Self { out: BufWriter::with_capacity(256 * 1024, file), written: 0 };
        writer.put(b"RIFF\0\0\0\0WEBPVP8X")?;
        writer.put(&10u32.to_le_bytes())?;
        // 透明通道只是「可能有」的提示，后面的帧大多只写一部分
        writer.put(&[FLAG_ANIMATION | FLAG_ALPHA, 0, 0, 0])?;
        writer.put(&u24(width - 1))?;
        writer.put(&u24(height - 1))?;
        writer.put(b"ANIM")?;
        writer.put(&6u32.to_le_bytes())?;
        writer.put(&[0xFF; 4])?;
        writer.put(&repeat.to_le_bytes())?;
        Ok(writer)
    }

    fn put(&mut self, bytes: &[u8]) -> io::Result<()> {
        self.written += bytes.len() as u64;
        self.out.write_all(bytes)
    }

    fn frame(&mut self, frame: &Frame) -> io::Result<()> {
        let region = &frame.region;
        self.put(b"ANMF")?;
        self.put(&((16 + frame.chunks.len()) as u32).to_le_bytes())?;
        self.put(&u24(region.left / 2))?;
        self.put(&u24(region.top / 2))?;
        self.put(&u24(region.width - 1))?;
        self.put(&u24(region.height - 1))?;
        self.put(&u24(frame.duration as usize))?;
        self.put(&[if region.opaque { FRAME_NO_BLEND } else { 0 }])?;
        self.put(&frame.chunks)
    }

    fn finish(mut self) -> io::Result<()> {
        let size = u32::try_from(self.written - 8).map_err(|_| io::Error::other("file over 4 GB"))?;
        self.out.seek(SeekFrom::Start(4))?;
        self.out.write_all(&size.to_le_bytes())?;
        self.out.flush()
    }
}

/// 导出动图 WebP。取消、进度和临时文件的规矩与 `export_gif` 相同；与上一帧相同的帧并进上一帧的时长。
pub fn export_webp(
    store: &Arc<FrameStore>,
    opts: &ExportOptions,
    encode: &PictureEncoder,
    progress: Option<ProgressCallback>,
) -> Result<(), String> {
    let plan = ExportPlan::new(store, opts)?;
    if plan.width > MAX_SIDE || plan.height > MAX_SIDE {
        return Err(format!("{}x{} is too large for WebP", plan.width, plan.height));
    }
    let (width, height) = (plan.width as usize, plan.height as usize);
    let delays = frame_delays(&plan.timestamps, opts.speed_multiplier, 1.0, MIN_DELAY_MS, MAX_DELAY_MS as i64);
    let saving = |e: io::Error| format!("save WebP: {e}");

    let target = Path::new(&opts.path);
    let (pending, file) = PendingFile::create(target).map_err(|e| format!("create file: {e}"))?;
    let mut writer = AnimationWriter::new(file, width, height, opts.repeat).map_err(saving)?;
    let mut last_picture: Option<Vec<u8>> = None;
    let mut waiting: Option<Frame> = None;

    for from in (0..plan.count).step_by(BATCH_SIZE) {
        let to = (from + BATCH_SIZE).min(plan.count);
        let pictures = plan.render(store, opts, from, to)?;
        let encoded: Vec<Option<(Region, Vec<u8>)>> = (0..pictures.len())
            .into_par_iter()
            .map(|i| {
                if store.is_cancelled() {
                    return Err("cancelled".to_string());
                }
                let previous = if i > 0 { Some(&pictures[i - 1]) } else { last_picture.as_ref() };
                let region = match previous {
                    Some(previous) => changed_region(previous, &pictures[i], width, height),
                    None => Some(Region { left: 0, top: 0, width, height, rgba: pictures[i].clone(), opaque: true }),
                };
                let Some(mut region) = region else { return Ok(None) };
                let file = encode(&region.rgba, region.width as u32, region.height as u32, region.opaque)
                    .map_err(|e| format!("encode frame {}: {e}", from + i))?;
                region.rgba = Vec::new();
                Ok(Some((region, picture_chunks(&file)?)))
            })
            .collect::<Result<_, String>>()?;
        last_picture = pictures.into_iter().next_back();

        for (offset, frame) in encoded.into_iter().enumerate() {
            let index = from + offset;
            match (frame, waiting.as_mut()) {
                (None, Some(shown)) => shown.duration = (shown.duration + delays[index]).min(MAX_DELAY_MS),
                (Some((region, chunks)), _) => {
                    let next = Frame { region, chunks, duration: delays[index] };
                    if let Some(done) = waiting.replace(next) {
                        writer.frame(&done).map_err(saving)?;
                    }
                }
                (None, None) => {}
            }
            if progress.as_ref().is_some_and(|report| !report(index + 1, plan.count)) {
                store.set_cancel(true);
                return Err("cancelled".into());
            }
        }
    }
    if let Some(done) = waiting {
        writer.frame(&done).map_err(saving)?;
    }
    writer.finish().map_err(saving)?;
    if store.is_cancelled() {
        return Err("cancelled".into());
    }
    pending.commit(target).map_err(saving)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::gif_export::Overlay;
    use crate::frame_store::RecordConfig;
    use std::sync::Mutex;

    const W: usize = 70;
    const H: usize = 50;

    fn chunk(tag: &[u8; 4], data: &[u8]) -> Vec<u8> {
        let mut out = tag.to_vec();
        out.extend_from_slice(&(data.len() as u32).to_le_bytes());
        out.extend_from_slice(data);
        if data.len() % 2 == 1 {
            out.push(0);
        }
        out
    }

    /// 不压缩的假编码器：画面原样放进 VP8L 块，读回来就能逐像素核对；外面照真编码器的样子多包一个块
    fn plain_encoder(rgba: &[u8], w: u32, h: u32, opaque: bool) -> Result<Vec<u8>, String> {
        assert_eq!(rgba.len(), (w * h * 4) as usize);
        assert_eq!(opaque, rgba.chunks_exact(4).all(|p| p[3] == 255));
        let mut body = b"WEBP".to_vec();
        body.extend(chunk(b"ICCP", &[1, 2, 3]));
        body.extend(chunk(b"VP8L", rgba));
        Ok(chunk(b"RIFF", &body))
    }

    struct Shown {
        duration: u32,
        size: (usize, usize),
        canvas: Vec<u8>,
    }

    fn u24_at(bytes: &[u8], at: usize) -> usize {
        bytes[at] as usize | (bytes[at + 1] as usize) << 8 | (bytes[at + 2] as usize) << 16
    }

    /// 按格式说明逐帧合成画布
    fn play(file: &[u8]) -> Vec<Shown> {
        assert_eq!(&file[..4], b"RIFF");
        assert_eq!(u32::from_le_bytes(file[4..8].try_into().unwrap()) as usize, file.len() - 8);
        assert_eq!(&file[8..16], b"WEBPVP8X");
        assert_eq!(file[20] & FLAG_ANIMATION, FLAG_ANIMATION);
        let (w, h) = (u24_at(file, 24) + 1, u24_at(file, 27) + 1);
        assert_eq!(&file[30..34], b"ANIM");
        let mut canvas = vec![0u8; w * h * 4];
        let mut frames = Vec::new();
        let mut at = 44;
        while at < file.len() {
            assert_eq!(&file[at..at + 4], b"ANMF");
            let len = u32::from_le_bytes(file[at + 4..at + 8].try_into().unwrap()) as usize;
            let body = &file[at + 8..at + 8 + len];
            let (x, y, fw, fh) = (u24_at(body, 0) * 2, u24_at(body, 3) * 2, u24_at(body, 6) + 1, u24_at(body, 9) + 1);
            assert_eq!(&body[16..20], b"VP8L");
            let pixels = &body[24..24 + fw * fh * 4];
            for row in 0..fh {
                for column in 0..fw {
                    let s = (row * fw + column) * 4;
                    if body[15] & FRAME_NO_BLEND != 0 || pixels[s + 3] == 255 {
                        let d = ((y + row) * w + x + column) * 4;
                        canvas[d..d + 4].copy_from_slice(&pixels[s..s + 4]);
                    }
                }
            }
            frames.push(Shown { duration: u24_at(body, 12) as u32, size: (fw, fh), canvas: canvas.clone() });
            at += 8 + padded(len);
        }
        frames
    }

    fn store_of(frames: &[(u32, Vec<u8>)]) -> Arc<FrameStore> {
        let store = Arc::new(FrameStore::new(W as u32, H as u32, 10, RecordConfig { jpeg_quality: 90, ..Default::default() }));
        for (time, rgb) in frames {
            store.push_rgb(rgb, *time).unwrap();
        }
        store
    }

    fn picture(boxes: &[(usize, usize, [u8; 3])]) -> Vec<u8> {
        let mut rgb = vec![240u8; W * H * 3];
        for &(x, y, color) in boxes {
            for row in y..(y + 6).min(H) {
                for column in x..(x + 6).min(W) {
                    rgb[(row * W + column) * 3..][..3].copy_from_slice(&color);
                }
            }
        }
        rgb
    }

    fn options(path: &Path) -> ExportOptions {
        ExportOptions {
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
        }
    }

    fn temp_path(tag: &str) -> std::path::PathBuf {
        std::env::temp_dir().join(format!("jietuba_webp_{}_{tag}.webp", std::process::id()))
    }

    fn export(store: &Arc<FrameStore>, tag: &str, change: impl FnOnce(&mut ExportOptions)) -> Vec<Shown> {
        let path = temp_path(tag);
        let mut opts = options(&path);
        change(&mut opts);
        let result = export_webp(store, &opts, &plain_encoder, None);
        let bytes = std::fs::read(&path);
        let _ = std::fs::remove_file(&path);
        result.unwrap();
        play(&bytes.unwrap())
    }

    #[test]
    fn playing_the_file_shows_every_recorded_frame() {
        // 20 帧跨过批次边界；方块走到右下角不足一格的边上，另一个角落同时变化使区域带透明
        let frames: Vec<_> = (0..20)
            .map(|i| (i as u32 * 100, picture(&[(i * 3 + 5, i * 2 + 4, [200, 30, 30]), (2, 44, [(i * 9) as u8, 90, 200])])))
            .collect();
        let store = store_of(&frames);
        let shown = export(&store, "every", |_| {});
        assert_eq!(shown.len(), frames.len());
        for (i, frame) in shown.iter().enumerate() {
            let stored = store.get_frame_rgb(i, 0, 0).unwrap();
            for (p, (a, b)) in frame.canvas.chunks_exact(4).zip(stored.chunks_exact(3)).enumerate() {
                assert!(a[..3] == *b && a[3] == 255, "frame {i} pixel {p}");
            }
            assert_eq!(frame.duration, 100);
        }
        assert_eq!(shown[0].size, (W, H));
    }

    #[test]
    fn only_the_changed_blocks_are_written() {
        let store = store_of(&[(0, picture(&[(0, 0, [9, 9, 9])])), (100, picture(&[(0, 0, [9, 9, 9]), (34, 20, [200, 0, 0])]))]);
        let shown = export(&store, "blocks", |_| {});
        assert_eq!(shown[1].size, (16, 16));
    }

    /// 悬停高亮这类只差一点点的变化也要写出来
    #[test]
    fn a_faint_change_is_kept() {
        let mut faint = picture(&[]);
        faint.iter_mut().for_each(|v| *v -= 3);
        let shown = export(&store_of(&[(0, picture(&[])), (100, faint)]), "faint", |_| {});
        assert_eq!(shown.len(), 2);
        assert_eq!(shown[1].canvas[0], 237);
    }

    #[test]
    fn a_still_picture_becomes_one_long_frame() {
        let still = picture(&[(8, 8, [0, 0, 0])]);
        let mut frames: Vec<_> = (0..12).map(|i| (i * 50, still.clone())).collect();
        frames.push((600, picture(&[])));
        frames.push((650, picture(&[])));
        let shown = export(&store_of(&frames), "still", |_| {});
        assert_eq!(shown.iter().map(|f| f.duration).collect::<Vec<_>>(), [600, 100]);
    }

    #[test]
    fn trimming_and_speed_set_the_duration() {
        let frames: Vec<_> = (0..10).map(|i| (i as u32 * 100, picture(&[(i * 6, 8, [0, 0, 0])]))).collect();
        let store = store_of(&frames);
        let shown = export(&store, "trim", |o| (o.frame_start, o.frame_end, o.speed_multiplier) = (3, 6, 2.0));
        assert_eq!(shown.iter().map(|f| f.duration).collect::<Vec<_>>(), [50; 4]);
        let first = store.get_frame_rgb(3, 0, 0).unwrap();
        assert!(shown[0].canvas.chunks_exact(4).zip(first.chunks_exact(3)).all(|(a, b)| a[..3] == *b));
        // 再快也不短于浏览器认的最短时长
        let fast = export(&store, "fast", |o| o.speed_multiplier = 50.0);
        assert!(fast.iter().all(|f| f.duration >= 11));
    }

    #[test]
    fn a_failed_or_cancelled_export_keeps_the_existing_file() {
        let dir = std::env::temp_dir().join(format!("jietuba_webp_keep_{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let path = dir.join("existing.webp");
        std::fs::write(&path, b"original").unwrap();
        let frames: Vec<_> = (0..20).map(|i| (i as u32 * 100, picture(&[(i * 3, 8, [0, 0, 0])]))).collect();
        let store = store_of(&frames);
        let opts = options(&path);
        let failed = export_webp(&store, &opts, &|_, _, _, _| Err("no memory".into()), None);
        let garbage = export_webp(&store, &opts, &|_, _, _, _| Ok(b"RIFF\0\0\0\0WEBPVP8X\0\0\0\0".to_vec()), None);
        let reports = Arc::new(Mutex::new(Vec::new()));
        let seen = reports.clone();
        let cancelled = export_webp(
            &store,
            &opts,
            &plain_encoder,
            Some(Box::new(move |done, total| {
                seen.lock().unwrap().push((done, total));
                done < 3
            })),
        );
        let (kept, files) = (std::fs::read(&path).unwrap(), std::fs::read_dir(&dir).unwrap().count());
        std::fs::remove_file(&path).unwrap();
        std::fs::remove_dir(&dir).unwrap();
        assert!(failed.unwrap_err().ends_with(": no memory"));
        assert_eq!(garbage.unwrap_err(), "WebP file without a picture");
        assert_eq!(cancelled.unwrap_err(), "cancelled");
        assert_eq!(*reports.lock().unwrap(), [(1, 20), (2, 20), (3, 20)]);
        assert_eq!((kept.as_slice(), files), (&b"original"[..], 1));
    }
}
