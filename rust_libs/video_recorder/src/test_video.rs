//! 测试用的小录像：每帧左上角的色块是帧号，下面一排是固定颜色，配 440 Hz 的声音。
use std::path::{Path, PathBuf};

use crate::{audio::audio_sample, options::Options, writer::{Input, OwnedOutput, Writer}};

/// 都不是 16 的倍数，解出的画面带补边。
pub const WIDTH: u32 = 326;
pub const HEIGHT: u32 = 246;
pub const FPS: u32 = 30;
const CELL: u32 = 24;
const BITS: u32 = 10;
/// BGR，与画面同序。
pub const COLOURS: [[u8; 3]; 5] = [[0, 0, 255], [0, 255, 0], [255, 0, 0], [128, 128, 128], [240, 240, 240]];

pub struct TestFile(pub PathBuf);
impl TestFile {
    pub fn new(name: &str) -> Self {
        let path = std::env::temp_dir().join(format!("jietuba-{name}-{}-{:?}.mp4", std::process::id(), std::thread::current().id()));
        let _ = std::fs::remove_file(&path);
        Self(path)
    }
    pub fn path(&self) -> &Path { &self.0 }
}
impl Drop for TestFile { fn drop(&mut self) { let _ = std::fs::remove_file(&self.0); } }

pub fn frame_time(frame: u32) -> i64 { i64::from(frame) * 10_000_000 / i64::from(FPS) }

pub fn picture(frame: u32) -> Vec<u8> {
    let mut pixels = vec![90u8; (WIDTH * HEIGHT * 4) as usize];
    let mut fill = |x: u32, y: u32, color: [u8; 3]| for row in y..y + CELL { for column in x..x + CELL {
        let at = ((row * WIDTH + column) * 4) as usize;
        pixels[at..at + 3].copy_from_slice(&color);
    } };
    for bit in 0..BITS { fill(bit * CELL, 0, if frame >> bit & 1 == 1 { [255; 3] } else { [0; 3] }); }
    for (at, color) in COLOURS.iter().enumerate() { fill(at as u32 * CELL, CELL * 2, *color); }
    pixels
}

/// 帧号，以及固定颜色里偏得最远的一处。
pub fn read_picture(pixels: &[u8]) -> (u32, u8) {
    let at = |x: u32, y: u32| ((y + CELL / 2) * WIDTH + x + CELL / 2) as usize * 4;
    let frame = (0..BITS).filter(|bit| pixels[at(bit * CELL, 0)] > 127).map(|bit| 1 << bit).sum();
    let worst = COLOURS.iter().enumerate().flat_map(|(index, color)| {
        let start = at(index as u32 * CELL, CELL * 2);
        (0..3).map(move |channel| pixels[start + channel].abs_diff(color[channel]))
    }).max().unwrap();
    (frame, worst)
}

pub fn sound(start: u64, frames: u64) -> Vec<i16> {
    (start..start + frames).flat_map(|at| [((at as f64 / 48_000.0 * 440.0 * std::f64::consts::TAU).sin() * 6000.0) as i16; 2]).collect()
}

/// 软件编码，任何机器上都能生成；调用方已启动 MF。
pub fn write(path: &Path, frames: u32, audio: bool) {
    let options = Options { output: path.to_owned(), width: WIDTH, height: HEIGHT, fps: FPS, bitrate: 3_000_000, audio, ..Options::default() };
    let mut output = OwnedOutput::new(path).unwrap();
    let mut writer = Writer::new(&options, &mut output, Input::Software).unwrap();
    let mut heard = 0u64;
    for frame in 0..frames {
        while audio && (heard * 10_000_000 / 48_000) as i64 <= frame_time(frame) {
            writer.write_audio(&audio_sample(&sound(heard, 480), (heard * 10_000_000 / 48_000) as i64, 100_000).unwrap()).unwrap();
            heard += 480;
        }
        writer.write_video(&picture(frame), WIDTH, HEIGHT, frame_time(frame)).unwrap();
    }
    writer.finalize(frame_time(frames)).unwrap();
    output.preserve();
}
