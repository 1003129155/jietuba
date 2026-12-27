//! 把录好的 MP4 改完再存一份：裁掉头尾、变速、去掉声音、叠加点击效果。

use std::{path::{Path, PathBuf}, ptr, slice, thread, time::Duration};

use sound_mixer::tempo::{Frame, Tempo};
use windows::{
    core::{Interface, GUID, PCWSTR},
    Win32::{
        Graphics::{Direct3D10::ID3D10Multithread, Direct3D11::*},
        Media::MediaFoundation::*,
        System::Com::StructuredStorage::PROPVARIANT,
    },
};

use crate::{
    audio::{audio_sample, AUDIO_RATE}, canvas::{Canvas, Decoded, Picture}, capture::{blend_cursor, nv12_to_bgra}, diagnostic::diagnostic,
    error::{Failure, Result}, options::Options, session::ControlState,
    writer::{create_device, wide_path, Input, MfRuntime, OwnedOutput, Writer},
};

pub use crate::cursor::CursorImage;

const TICKS: f64 = 10_000_000.0;
/// 声音的时间戳取整会差一两个采样，差到 1 毫秒才当成真的断开或重叠。
const AUDIO_JITTER: i64 = AUDIO_RATE as i64 / 1000;

/// 在 `start` 到 `end` 之间（不含 `end`）的画面上画第 `image` 张图，左上角在 (x, y)。
#[derive(Clone, Debug)]
pub struct Mark { pub start: i64, pub end: i64, pub image: usize, pub x: i32, pub y: i32 }

/// 时间都按原录像计，单位 100 纳秒。
pub struct Export {
    pub source: PathBuf,
    pub output: PathBuf,
    pub start: i64,
    pub end: i64,
    pub rate: f64,
    pub audio: bool,
    pub fps: u32,
    pub bitrate: u32,
    pub hardware: bool,
    pub images: Vec<CursorImage>,
    pub marks: Vec<Mark>,
}

fn check<T>(result: windows::core::Result<T>, operation: &str) -> Result<T> {
    result.map_err(|error| Failure::new("playback", format!("{operation}: 0x{:08x}", error.code().0 as u32)))
}

fn created<T>(value: Option<T>, operation: &str) -> Result<T> {
    value.ok_or_else(|| Failure::new("playback", format!("{operation}: nothing created")))
}

/// 存好返回 true；中途取消返回 false，不留下文件。`progress` 收到完成的比例。
pub fn export(task: &Export, controls: &ControlState, progress: &mut dyn FnMut(f64) -> Result<()>) -> Result<bool> {
    if !task.rate.is_finite() || !(0.1..=10.0).contains(&task.rate) || task.start < 0 || task.end <= task.start
        || task.marks.iter().any(|mark| mark.image >= task.images.len()) {
        return Err(Failure::new("arguments", "Invalid export range, speed or marks"));
    }
    let _runtime = MfRuntime::new()?;
    let mut output = OwnedOutput::new(&task.output)?;
    let mut device = if task.hardware {
        create_device().map_err(|error| diagnostic("gpu_unavailable", &error.message)).ok()
    } else { None };
    loop {
        match run(task, device.as_ref(), &mut output, controls, progress) {
            // 显卡路径哪一步不行都换处理器从头再来。
            Err(error) if device.is_some() && matches!(error.code, "encoding" | "playback") => {
                diagnostic("software_export", &error.message);
                device = None;
            }
            Ok(true) => { output.preserve(); return Ok(true); }
            result => return result,
        }
    }
}

fn run(task: &Export, device: Option<&(ID3D11Device, ID3D11DeviceContext)>, output: &mut OwnedOutput, controls: &ControlState,
    progress: &mut dyn FnMut(f64) -> Result<()>) -> Result<bool>
{
    let source = Source::open(&task.source, device.map(|(device, _)| device), task.audio)?;
    let end = task.end.min(source.duration);
    if task.start >= end { return Err(Failure::new("arguments", "The range is outside the video")); }
    source.seek(task.start)?;
    let options = Options { output: task.output.clone(), width: source.width, height: source.height, fps: task.fps, bitrate: task.bitrate,
        audio: source.audio, ..Options::default() };
    options.validate_encoding()?;
    let mut picture = match device {
        Some((device, context)) => {
            let canvas = Canvas::new(device, context, source.width, source.height)?;
            let images = task.images.iter().map(|image| canvas.picture(image)).collect::<Result<_>>()?;
            Surface::Gpu { decoded: canvas.decoded()?, canvas, images }
        }
        None => Surface::memory(source.width, source.height),
    };
    let mut writer = Writer::new(&options, output, device.map_or(Input::Software, |(device, _)| Input::Gpu(device)))?;
    let mut sound = Sound::new(task.start, end, task.rate);
    let output_time = |time: i64| ((time - task.start) as f64 / task.rate).round() as i64;
    // 加速后每秒的画面比原来多，按原来的帧率留。
    let interval = if task.rate > 1.0 { TICKS / f64::from(task.fps) } else { 0.0 };
    let (mut written, mut due, mut held, mut reported) = (0u64, 0.0, false, 0.0);
    let (mut video_done, mut audio_done) = (false, !source.audio);
    while !video_done || !audio_done {
        if controls.is_cancelled() { return Ok(false); }
        let (stream, time, sample) = match source.read()? {
            Read::Ended(stream) => { if stream == source.video { video_done = true } else { audio_done = true }; continue; }
            Read::Nothing => continue,
            Read::Sample(stream, time, sample) => (stream, time, sample),
        };
        if stream != source.video {
            if time >= end { audio_done = true; } else if !audio_done { sound.push(time, &source.pcm(&sample)?, &writer)?; }
            continue;
        }
        if video_done { continue; }
        // 开头落在两张画面之间时，显示的是前一张。
        if time > task.start && written == 0 && held {
            if !picture.write(task, task.start, 0, &mut writer, &options, controls)? { return Ok(false); }
            (written, due) = (1, interval);
        }
        if time >= end { video_done = true; continue; }
        let at = output_time(time.max(task.start));
        if time > task.start && at as f64 + 1.0 < due { continue; }
        picture.take(&source, &sample)?;
        if time <= task.start { held = true; continue; }
        if !picture.write(task, time, at, &mut writer, &options, controls)? { return Ok(false); }
        written += 1;
        due = if at as f64 > due + interval { at as f64 } else { due } + interval;
        let part = (time - task.start) as f64 / (end - task.start) as f64;
        if part >= reported + 0.01 { reported = part; progress(part)?; }
    }
    if written == 0 && (!held || !picture.write(task, task.start, 0, &mut writer, &options, controls)?) {
        return if controls.is_cancelled() { Ok(false) } else { Err(Failure::new("playback", "No picture in the range")) };
    }
    if source.audio { sound.finish(&writer)?; }
    writer.finalize(output_time(end))?;
    if controls.is_cancelled() { return Ok(false); }
    progress(1.0)?;
    Ok(true)
}

/// 正在处理的一张画面，点击效果直接画在上面。
enum Surface { Gpu { canvas: Canvas, decoded: Decoded, images: Vec<Picture> }, Memory { frame: Vec<u8>, pixels: Vec<u8> } }

/// 解码结果每行 `pitch` 字节，亮度占 `rows` 行，色度接在后面；取左上角的画面填满 `frame`。
pub(crate) fn copy_nv12(source: &[u8], pitch: usize, rows: usize, frame: &mut [u8], width: usize) -> Result<()> {
    let height = frame.len() * 2 / 3 / width;
    if width > pitch || height > rows || source.len() < pitch * (rows + rows / 2) {
        return Err(Failure::new("playback", "The decoded picture has unexpected dimensions"));
    }
    let lines = source.chunks_exact(pitch).take(height).chain(source[pitch * rows..].chunks_exact(pitch));
    for (line, from) in frame.chunks_exact_mut(width).zip(lines) { line.copy_from_slice(&from[..width]); }
    Ok(())
}

impl Surface {
    fn memory(width: u32, height: u32) -> Self {
        let pixels = width as usize * height as usize;
        Surface::Memory { frame: vec![0; pixels * 3 / 2], pixels: vec![0; pixels * 4] }
    }

    fn take(&mut self, source: &Source, sample: &IMFSample) -> Result<()> {
        unsafe {
            match self {
                Surface::Gpu { canvas, decoded, .. } => {
                    let buffer = check(sample.GetBufferByIndex(0), "Decoded picture")?;
                    let surface: IMFDXGIBuffer = check(buffer.cast(), "Decoded picture")?;
                    let mut texture: Option<ID3D11Texture2D> = None;
                    check(surface.GetResource(&ID3D11Texture2D::IID, ptr::from_mut(&mut texture).cast()), "Decoded picture")?;
                    canvas.show_decoded(decoded, &created(texture, "Decoded picture")?, check(surface.GetSubresourceIndex(), "Decoded picture")?)
                }
                Surface::Memory { frame, .. } => {
                    let buffer = check(sample.GetBufferByIndex(0), "Decoded picture")?;
                    let lines: IMF2DBuffer2 = check(buffer.cast(), "Decoded picture")?;
                    let (mut top, mut pitch, mut start, mut length) = (ptr::null_mut(), 0, ptr::null_mut(), 0);
                    check(lines.Lock2DSize(MF2DBuffer_LockFlags_Read, &mut top, &mut pitch, &mut start, &mut length), "Decoded picture")?;
                    let pitch = pitch.unsigned_abs() as usize;
                    let rows = length as usize / pitch.max(1) * 2 / 3;
                    let copied = copy_nv12(slice::from_raw_parts(top, length as usize), pitch, rows, frame, source.width as usize);
                    check(lines.Unlock2D(), "Decoded picture")?;
                    copied
                }
            }
        }
    }

    /// `time` 是原录像里的时间，决定画哪些效果；取消时返回 false。
    fn write(&mut self, task: &Export, time: i64, at: i64, writer: &mut Writer, options: &Options, controls: &ControlState) -> Result<bool> {
        let mut marks = task.marks.iter().filter(|mark| (mark.start..mark.end).contains(&time)).peekable();
        match self {
            Surface::Gpu { canvas, images, .. } => {
                for mark in marks { canvas.draw_picture(&images[mark.image], mark.x, mark.y); }
                while !writer.write_canvas(canvas, at)? {
                    if controls.is_cancelled() { return Ok(false); }
                    thread::sleep(Duration::from_micros(500));
                }
            }
            Surface::Memory { frame, .. } if marks.peek().is_none() => writer.write_nv12(frame, at)?,
            Surface::Memory { frame, pixels } => {
                nv12_to_bgra(frame, pixels, options.width, options.height)?;
                for mark in marks { blend_cursor(pixels, options.width, &task.images[mark.image], mark.x, mark.y); }
                writer.write_video(pixels, options.width, options.height, at)?;
            }
        }
        Ok(true)
    }
}

/// 范围内的声音，变速后接着写。
struct Sound {
    start: i64,
    /// 已经收下和一共要收的采样数，按原录像计。
    received: i64,
    wanted: i64,
    tempo: Tempo,
    output: Vec<Frame>,
    written: i64,
}

impl Sound {
    fn new(start: i64, end: i64, rate: f64) -> Self {
        Self { start, received: 0, wanted: Self::frames(end - start), tempo: Tempo::new(rate), output: Vec::new(), written: 0 }
    }

    fn frames(ticks: i64) -> i64 { (ticks * i64::from(AUDIO_RATE) + 5_000_000).div_euclid(10_000_000) }

    fn push(&mut self, time: i64, frames: &[Frame], writer: &Writer) -> Result<()> {
        self.fit(time, frames);
        self.write(writer)
    }

    /// 断开的地方补静音，重叠的部分丢掉。
    fn fit(&mut self, time: i64, frames: &[Frame]) {
        let mut missing = Self::frames(time - self.start) - self.received;
        if missing.abs() <= AUDIO_JITTER { missing = 0; }
        if missing > 0 { self.take(&vec![[0; 2]; missing.min(self.wanted - self.received) as usize]); }
        self.take(&frames[(-missing).clamp(0, frames.len() as i64) as usize..]);
    }

    fn take(&mut self, frames: &[Frame]) {
        let frames = &frames[..frames.len().min((self.wanted - self.received) as usize)];
        self.received += frames.len() as i64;
        self.tempo.push(frames, &mut self.output);
    }

    fn finish(&mut self, writer: &Writer) -> Result<()> {
        self.tempo.finish(&mut self.output);
        self.write(writer)
    }

    fn write(&mut self, writer: &Writer) -> Result<()> {
        if self.output.is_empty() { return Ok(()); }
        let time = |frame: i64| frame * 10_000_000 / i64::from(AUDIO_RATE);
        let next = self.written + self.output.len() as i64;
        writer.write_audio(&audio_sample(self.output.as_flattened(), time(self.written), time(next) - time(self.written))?)?;
        self.written = next;
        self.output.clear();
        Ok(())
    }
}

struct Source { reader: IMFSourceReader, video: u32, width: u32, height: u32, duration: i64, audio: bool }

enum Read { Sample(u32, i64, IMFSample), Ended(u32), Nothing }

impl Source {
    /// 有设备时画面解到它的显存里，否则解到内存；声音一律是 48 kHz 立体声 16 位。
    fn open(path: &Path, device: Option<&ID3D11Device>, audio: bool) -> Result<Self> {
        unsafe {
            let mut attributes = None;
            check(MFCreateAttributes(&mut attributes, 2), "Reader attributes")?;
            let attributes = created(attributes, "Reader attributes")?;
            if let Some(device) = device {
                let _ = check(device.cast::<ID3D10Multithread>(), "Multithread protection")?.SetMultithreadProtected(true);
                let (mut token, mut manager) = (0, None);
                check(MFCreateDXGIDeviceManager(&mut token, &mut manager), "Device manager")?;
                let manager = created(manager, "Device manager")?;
                check(manager.ResetDevice(device, token), "ResetDevice")?;
                check(attributes.SetUnknown(&MF_SOURCE_READER_D3D_MANAGER, &manager), "Reader device")?;
                check(attributes.SetUINT32(&MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 1), "Reader device")?;
            }
            let reader = check(MFCreateSourceReaderFromURL(PCWSTR(wide_path(path).as_ptr()), &attributes), "Open the video")?;
            let (mut video, mut sound) = (None, None);
            for index in 0..8 {
                let Ok(kind) = reader.GetNativeMediaType(index, 0) else { break; };
                let major = check(kind.GetGUID(&MF_MT_MAJOR_TYPE), "Stream type")?;
                if major == MFMediaType_Video && video.is_none() {
                    video = Some((index, check(kind.GetUINT64(&MF_MT_FRAME_SIZE), "Frame size")?));
                } else if major == MFMediaType_Audio && audio && sound.is_none() {
                    sound = Some(index);
                } else {
                    check(reader.SetStreamSelection(index, false), "Stream selection")?;
                }
            }
            let (video, size) = video.ok_or_else(|| Failure::new("playback", "The file has no video"))?;
            let picture = check(MFCreateMediaType(), "Picture format")?;
            check(picture.SetGUID(&MF_MT_MAJOR_TYPE, &MFMediaType_Video), "Picture format")?;
            check(picture.SetGUID(&MF_MT_SUBTYPE, &MFVideoFormat_NV12), "Picture format")?;
            check(reader.SetCurrentMediaType(video, None, &picture), "Picture format")?;
            if let Some(sound) = sound {
                let pcm = check(MFCreateMediaType(), "Sound format")?;
                check(pcm.SetGUID(&MF_MT_MAJOR_TYPE, &MFMediaType_Audio), "Sound format")?;
                check(pcm.SetGUID(&MF_MT_SUBTYPE, &MFAudioFormat_PCM), "Sound format")?;
                for (key, value) in [(MF_MT_AUDIO_NUM_CHANNELS, 2), (MF_MT_AUDIO_SAMPLES_PER_SECOND, AUDIO_RATE), (MF_MT_AUDIO_BITS_PER_SAMPLE, 16),
                    (MF_MT_AUDIO_BLOCK_ALIGNMENT, 4), (MF_MT_AUDIO_AVG_BYTES_PER_SECOND, AUDIO_RATE * 4)] {
                    check(pcm.SetUINT32(&key, value), "Sound format")?;
                }
                check(reader.SetCurrentMediaType(sound, None, &pcm), "Sound format")?;
            }
            let duration = check(reader.GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE.0 as u32, &MF_PD_DURATION), "Video length")?;
            let duration = check(u64::try_from(&duration), "Video length")? as i64;
            Ok(Self { reader, video, width: (size >> 32) as u32, height: size as u32, duration, audio: sound.is_some() })
        }
    }

    /// 从 `time` 之前最近的关键帧开始读。
    fn seek(&self, time: i64) -> Result<()> {
        if time == 0 { return Ok(()); }
        check(unsafe { self.reader.SetCurrentPosition(&GUID::zeroed(), &PROPVARIANT::from(time)) }, "Seek")
    }

    fn read(&self) -> Result<Read> {
        let (mut stream, mut flags, mut time, mut sample) = (0, 0, 0, None);
        check(unsafe { self.reader.ReadSample(MF_SOURCE_READER_ANY_STREAM.0 as u32, 0, Some(&mut stream), Some(&mut flags),
            Some(&mut time), Some(&mut sample)) }, "Read the video")?;
        if flags & MF_SOURCE_READERF_ERROR.0 as u32 != 0 { return Err(Failure::new("playback", "Reading the video failed")); }
        if let Some(sample) = sample { return Ok(Read::Sample(stream, time, sample)); }
        Ok(if flags & MF_SOURCE_READERF_ENDOFSTREAM.0 as u32 != 0 { Read::Ended(stream) } else { Read::Nothing })
    }

    fn pcm(&self, sample: &IMFSample) -> Result<Vec<Frame>> {
        unsafe {
            let buffer = check(sample.ConvertToContiguousBuffer(), "Decoded sound")?;
            let (mut bytes, mut length) = (ptr::null_mut(), 0);
            check(buffer.Lock(&mut bytes, None, Some(&mut length)), "Decoded sound")?;
            let frames = slice::from_raw_parts(bytes.cast::<Frame>(), length as usize / 4).to_vec();
            check(buffer.Unlock(), "Decoded sound")?;
            Ok(frames)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::test_video::{frame_time, read_picture, write, TestFile, FPS, HEIGHT, WIDTH};

    struct Seen { pictures: Vec<(i64, u32, u8)>, sound: Vec<Frame>, duration: i64, corner: Vec<[u8; 3]> }

    /// 画面的时间、编号和颜色误差，以及 `probe` 处的颜色。
    fn watch(path: &Path, probe: (usize, usize)) -> Seen {
        let source = Source::open(path, None, true).unwrap();
        let mut surface = Surface::memory(source.width, source.height);
        let mut seen = Seen { pictures: vec![], sound: vec![], duration: source.duration, corner: vec![] };
        let mut open = if source.audio { 2 } else { 1 };
        while open > 0 {
            match source.read().unwrap() {
                Read::Ended(_) => open -= 1,
                Read::Nothing => {}
                Read::Sample(stream, time, sample) if stream == source.video => {
                    surface.take(&source, &sample).unwrap();
                    let Surface::Memory { frame, pixels } = &mut surface else { unreachable!() };
                    nv12_to_bgra(frame, pixels, source.width, source.height).unwrap();
                    let (number, worst) = read_picture(pixels);
                    seen.pictures.push((time, number, worst));
                    let at = (probe.1 * WIDTH as usize + probe.0) * 4;
                    seen.corner.push(pixels[at..at + 3].try_into().unwrap());
                }
                Read::Sample(_, _, sample) => seen.sound.extend(source.pcm(&sample).unwrap()),
            }
        }
        seen
    }

    fn task(source: &TestFile, output: &TestFile, hardware: bool) -> Export {
        Export { source: source.path().to_owned(), output: output.path().to_owned(), start: 0, end: i64::MAX, rate: 1.0, audio: true,
            fps: FPS, bitrate: 3_000_000, hardware, images: vec![], marks: vec![] }
    }

    fn numbers(seen: &Seen) -> Vec<u32> { seen.pictures.iter().map(|picture| picture.1).collect() }

    fn pitch(sound: &[Frame]) -> f64 {
        let heard = &sound[4800..sound.len() - 4800];
        let ups = heard.windows(2).filter(|pair| pair[0][0] < 0 && pair[1][0] >= 0).count();
        ups as f64 * 48_000.0 / heard.len() as f64
    }

    fn prepared(name: &str, frames: u32, audio: bool) -> (MfRuntime, TestFile) {
        let runtime = MfRuntime::new().unwrap();
        let file = TestFile::new(name);
        write(file.path(), frames, audio);
        (runtime, file)
    }

    #[test]
    fn an_unchanged_export_keeps_every_picture_and_the_sound() {
        let (_runtime, source) = prepared("export-same", 45, true);
        for hardware in [true, false] {
            let output = TestFile::new("export-same-out");
            let mut parts = vec![];
            assert!(export(&task(&source, &output, hardware), &ControlState::default(), &mut |part| { parts.push(part); Ok(()) }).unwrap());
            let seen = watch(output.path(), (0, 0));
            assert_eq!(numbers(&seen), (0..45).collect::<Vec<_>>());
            for (index, (time, _, worst)) in seen.pictures.iter().enumerate() {
                assert!((time - frame_time(index as u32)).abs() < 2000 && *worst < 12, "{index}: {time} {worst}");
            }
            assert!((seen.duration - frame_time(45)).abs() < 500_000, "{}", seen.duration);
            assert!((pitch(&seen.sound) - 440.0).abs() < 4.0);
            assert!(parts.windows(2).all(|pair| pair[0] < pair[1]) && parts.last() == Some(&1.0), "{parts:?}");
        }
    }

    #[test]
    fn the_ends_are_cut_and_the_first_picture_is_the_one_on_screen() {
        let (_runtime, source) = prepared("export-cut", 90, true);
        for (start, end, hardware) in [(frame_time(40), frame_time(70), true), (frame_time(40) + 100_000, frame_time(69) + 1, false)] {
            let output = TestFile::new("export-cut-out");
            assert!(export(&Export { start, end, ..task(&source, &output, hardware) }, &ControlState::default(), &mut |_| Ok(())).unwrap());
            let seen = watch(output.path(), (0, 0));
            assert_eq!(numbers(&seen), (40..70).collect::<Vec<_>>());
            assert_eq!(seen.pictures[0].0, 0);
            assert!((seen.pictures[1].0 - (frame_time(41) - start)).abs() < 2000, "{:?}", seen.pictures[1]);
            // 一段声音最少 1024 个采样，编码前后会多出不到两段。
            assert!((seen.sound.len() as i64 - Sound::frames(end - start)).abs() <= 2048, "{}", seen.sound.len());
        }
    }

    #[test]
    fn a_changed_speed_changes_the_times_but_not_the_pitch() {
        let (_runtime, source) = prepared("export-speed", 90, true);
        for (rate, shown) in [(2.0, 45), (0.5, 90)] {
            let output = TestFile::new("export-speed-out");
            assert!(export(&Export { rate, ..task(&source, &output, true) }, &ControlState::default(), &mut |_| Ok(())).unwrap());
            let seen = watch(output.path(), (0, 0));
            assert_eq!(seen.pictures.len(), shown);
            for (time, number, _) in &seen.pictures { assert!((*time as f64 * rate - frame_time(*number) as f64).abs() < 4000.0, "{rate} {number}"); }
            assert!((seen.duration as f64 * rate - frame_time(90) as f64).abs() < 1_000_000.0, "{}", seen.duration);
            assert!((pitch(&seen.sound) - 440.0).abs() < 4.0, "{}", pitch(&seen.sound));
        }
    }

    #[test]
    fn marks_are_drawn_only_while_they_last_and_the_sound_can_go() {
        let (_runtime, source) = prepared("export-marks", 30, true);
        let image = CursorImage::from_premultiplied(40, 40, &[0, 128, 0, 128].repeat(1600)).unwrap();
        let place = (WIDTH as i32 - 60, HEIGHT as i32 - 60);
        for hardware in [true, false] {
            let output = TestFile::new("export-marks-out");
            let marks = vec![Mark { start: frame_time(10), end: frame_time(20), image: 0, x: place.0, y: place.1 }];
            assert!(export(&Export { audio: false, images: vec![image.clone()], marks, ..task(&source, &output, hardware) },
                &ControlState::default(), &mut |_| Ok(())).unwrap());
            let seen = watch(output.path(), (place.0 as usize + 20, place.1 as usize + 20));
            assert!(seen.sound.is_empty());
            for (index, color) in seen.corner.iter().enumerate() {
                // 一半的绿盖在 90 的灰底上。
                let wanted: [u8; 3] = if (10..20).contains(&index) { [45, 173, 45] } else { [90; 3] };
                assert!(color.iter().zip(wanted).all(|(a, b)| a.abs_diff(b) < 12), "{hardware} {index}: {color:?}");
            }
        }
    }

    #[test]
    fn cancelling_or_failing_leaves_no_file_and_an_existing_one_alone() {
        let (_runtime, source) = prepared("export-stop", 30, false);
        for hardware in [true, false] {
            let output = TestFile::new("export-stop-out");
            let controls = ControlState::default();
            assert!(!export(&task(&source, &output, hardware), &controls, &mut |_| { controls.cancel(); Ok(()) }).unwrap());
            assert!(!output.path().exists());
            let error = export(&task(&source, &output, hardware), &ControlState::default(), &mut |_| Err(Failure::new("callback", "stop"))).unwrap_err();
            assert_eq!((error.code, output.path().exists()), ("callback", false));
        }
        let output = TestFile::new("export-taken");
        std::fs::write(output.path(), b"mine").unwrap();
        let error = export(&task(&source, &output, false), &ControlState::default(), &mut |_| Ok(())).unwrap_err();
        assert_eq!((error.code, std::fs::read(output.path()).unwrap()), ("output_exists", b"mine".to_vec()));
    }

    #[test]
    fn padding_around_a_decoded_picture_is_left_out() {
        // 2×2 的画面，每行补到 4 字节，亮度多出两行。
        let source = [1, 2, 9, 9, 3, 4, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 5, 6, 9, 9, 9, 9, 9, 9];
        let mut frame = [0; 6];
        copy_nv12(&source, 4, 4, &mut frame, 2).unwrap();
        assert_eq!(frame, [1, 2, 3, 4, 5, 6]);
        assert!(copy_nv12(&source, 4, 5, &mut frame, 2).is_err());
        assert!(copy_nv12(&source, 1, 4, &mut frame, 2).is_err());
        assert!(copy_nv12(&source, 4, 1, &mut frame, 2).is_err());
    }

    #[test]
    fn a_bad_request_is_refused() {
        let (_runtime, source) = prepared("export-bad", 5, false);
        let output = TestFile::new("export-bad-out");
        let ask = |change: &dyn Fn(&mut Export)| {
            let mut wanted = task(&source, &output, false);
            change(&mut wanted);
            let error = export(&wanted, &ControlState::default(), &mut |_| Ok(())).unwrap_err();
            assert!(!output.path().exists());
            error.code
        };
        assert_eq!(ask(&|task| task.rate = f64::NAN), "arguments");
        assert_eq!(ask(&|task| task.end = 0), "arguments");
        assert_eq!(ask(&|task| task.start = frame_time(50)), "arguments");
        assert_eq!(ask(&|task| task.marks = vec![Mark { start: 0, end: 1, image: 0, x: 0, y: 0 }]), "arguments");
        assert_eq!(ask(&|task| task.source = "Z:/没有这个文件.mp4".into()), "playback");
    }

    #[test]
    fn missing_sound_is_filled_and_repeated_sound_is_dropped() {
        let mut sound = Sound::new(0, 10_000_000, 1.0);
        let mut give = |time: i64, frames: usize| {
            sound.fit(time, &vec![[7; 2]; frames]);
            sound.received
        };
        assert_eq!(give(0, 4800), 4800);
        assert_eq!(give(1_000_100, 4800), 9600);
        assert_eq!(give(3_000_000, 4800), 19_200);
        assert_eq!(give(3_500_000, 4800), 21_600);
        assert_eq!(give(4_500_000, 48_000), 48_000);
        assert_eq!(sound.output.iter().filter(|frame| **frame == [0; 2]).count(), 4800);
    }
}
