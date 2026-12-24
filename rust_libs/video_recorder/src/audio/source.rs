//! 在单独的线程里从默认播放设备取声音：打开设备和重连可能要好几秒，不能卡住录画面的线程。
use std::{ptr, sync::{atomic::{AtomicBool, AtomicU64, Ordering}, mpsc::{sync_channel, Receiver, SyncSender, TrySendError}, Arc},
    thread::{self, JoinHandle}, time::{Duration, Instant}};
use windows::Win32::{
    Media::{
        Audio::{eConsole, eRender, IAudioCaptureClient, IAudioClient, IMMDevice, IMMDeviceEnumerator, MMDeviceEnumerator,
            AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY, AUDCLNT_BUFFERFLAGS_SILENT, AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR,
            AUDCLNT_E_UNSUPPORTED_FORMAT, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, AUDCLNT_STREAMFLAGS_LOOPBACK,
            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, WAVEFORMATEX, WAVEFORMATEXTENSIBLE, WAVEFORMATEXTENSIBLE_0},
        KernelStreaming::WAVE_FORMAT_EXTENSIBLE, Multimedia::KSDATAFORMAT_SUBTYPE_IEEE_FLOAT,
    },
    System::{
        Com::{CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, CLSCTX_ALL, COINIT_MULTITHREADED},
        Performance::{QueryPerformanceCounter, QueryPerformanceFrequency},
        Threading::{GetCurrentThread, SetThreadPriority, THREAD_PRIORITY_HIGHEST},
    },
};

use super::{checked, timeline::{Break, Frame}, AUDIO_RATE, TICKS_PER_SECOND};
use crate::{diagnostic::diagnostic, error::{Failure, Result}};

/// 录制线程卡住时最多替它存这么多包，约 10 秒。
const QUEUED_PACKETS: usize = 1024;
const POLL: Duration = Duration::from_millis(10);
/// 多久看一次默认播放设备有没有换。
const DEVICE_CHECK: Duration = Duration::from_secs(1);
/// 断开后各次重连之前的等待，之后一直用最后一个。
const RETRY: [Duration; 4] = [Duration::from_millis(100), Duration::from_secs(1), Duration::from_secs(2), Duration::from_secs(3)];
const STEREO_MASK: u32 = 0x3;

/// 当前时刻，与 WASAPI 包时间戳同一个时钟，单位 100 ns。
pub fn ticks_now() -> i64 {
    let (mut counter, mut frequency) = (0, 0);
    // 这两个调用从 Windows XP 起不会失败。
    unsafe {
        let _ = QueryPerformanceCounter(&mut counter);
        let _ = QueryPerformanceFrequency(&mut frequency);
    }
    (i128::from(counter) * i128::from(TICKS_PER_SECOND) / i128::from(frequency.max(1))) as i64
}

pub struct Packet {
    /// 设备给的起点；设备标明无效时为空
    pub begin: Option<i64>,
    /// 按到达时间推算的起点
    pub arrived: i64,
    pub break_before: Break,
    pub pcm: Vec<Frame>,
}

#[derive(Default)]
struct Shared {
    stop: AtomicBool,
    dropped: AtomicU64,
    /// 让取包线程当作设备断开
    #[cfg(test)]
    lose: AtomicBool,
}

pub struct Source { packets: Receiver<Packet>, shared: Arc<Shared>, worker: Option<JoinHandle<()>> }

impl Source {
    /// 等第一次打开的结果；失败时线程已经结束。
    pub fn open() -> Result<Self> {
        let (sender, packets) = sync_channel(QUEUED_PACKETS);
        let (opened, result) = sync_channel(1);
        let shared = Arc::new(Shared::default());
        let worker = thread::Builder::new().name("system-audio".into()).spawn({
            let shared = shared.clone();
            move || run(sender, opened, &shared)
        }).map_err(|error| Failure::new("audio", format!("Audio thread: {error}")))?;
        let source = Self { packets, shared, worker: Some(worker) };
        result.recv().unwrap_or_else(|_| Err(Failure::new("audio", "Audio thread ended while opening")))?;
        Ok(source)
    }

    pub fn packets(&self) -> impl Iterator<Item = Packet> + '_ { self.packets.try_iter() }
    pub fn dropped(&self) -> u64 { self.shared.dropped.load(Ordering::Relaxed) }
}

impl Drop for Source {
    fn drop(&mut self) {
        self.shared.stop.store(true, Ordering::SeqCst);
        if let Some(worker) = self.worker.take() { let _ = worker.join(); }
    }
}

struct Com;

impl Com {
    fn new() -> Result<Self> {
        checked(unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) }.ok(), "Audio thread COM")?;
        Ok(Self)
    }
}

impl Drop for Com { fn drop(&mut self) { unsafe { CoUninitialize(); } } }

fn run(sender: SyncSender<Packet>, opened: SyncSender<Result<()>>, shared: &Shared) {
    let _com = match Com::new() {
        Ok(com) => com,
        Err(error) => { let _ = opened.send(Err(error)); return; }
    };
    unsafe { let _ = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); }
    let mut opened = Some(opened);
    let mut failures = 0;
    while !shared.stop.load(Ordering::SeqCst) {
        let since = Instant::now();
        let ended = Device::open().and_then(|mut device| {
            if let Some(opened) = opened.take() { let _ = opened.send(Ok(())); }
            if failures > 0 { diagnostic("audio_reconnected", &device.id); }
            device.run(&sender, shared)
        });
        let Err(error) = ended else { failures = 0; continue };
        if let Some(opened) = opened.take() { let _ = opened.send(Err(error)); return; }
        // 刚连上又断开的不算恢复，避免不停地重连。
        if since.elapsed() > Duration::from_secs(5) { failures = 0; }
        if failures == 0 { diagnostic("audio_lost", &error.message); }
        wait(RETRY[failures.min(RETRY.len() - 1)], shared);
        failures += 1;
    }
}

fn wait(duration: Duration, shared: &Shared) {
    let until = Instant::now() + duration;
    while Instant::now() < until && !shared.stop.load(Ordering::SeqCst) { thread::sleep(POLL); }
}

struct Device {
    enumerator: IMMDeviceEnumerator,
    id: String,
    client: IAudioClient,
    capture: IAudioCaptureClient,
    weights: Vec<Frame>,
    break_before: Break,
}

fn default_device(enumerator: &IMMDeviceEnumerator) -> Result<(IMMDevice, String)> {
    unsafe {
        let device = enumerator.GetDefaultAudioEndpoint(eRender, eConsole)
            .map_err(|error| Failure::new("audio_device", format!("Default playback endpoint: {error}")))?;
        let raw = checked(device.GetId(), "Playback endpoint id")?;
        let id = raw.to_string().unwrap_or_default();
        CoTaskMemFree(Some(raw.0.cast()));
        Ok((device, id))
    }
}

/// 设备自己的声道数和扬声器布局。
unsafe fn device_layout(client: &IAudioClient) -> Result<(u16, u32)> {
    let raw = checked(client.GetMixFormat(), "WASAPI mix format")?;
    if raw.is_null() { return Err(Failure::new("audio_format", "WASAPI returned no mix format")); }
    let base = ptr::read_unaligned(raw);
    let mask = if u32::from(base.wFormatTag) == WAVE_FORMAT_EXTENSIBLE && base.cbSize >= 22 {
        ptr::read_unaligned(raw.cast::<WAVEFORMATEXTENSIBLE>()).dwChannelMask
    } else { 0 };
    CoTaskMemFree(Some(raw.cast()));
    Ok((base.nChannels, mask))
}

impl Device {
    fn open() -> Result<Self> {
        unsafe {
            let enumerator: IMMDeviceEnumerator = checked(CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL), "Audio device enumerator")?;
            let (device, id) = default_device(&enumerator)?;
            let client: IAudioClient = checked(device.Activate(CLSCTX_ALL, None), "Activate WASAPI")?;
            let (channels, mask) = device_layout(&client)?;
            // 布局不明时由系统混成立体声。
            let (mask, weights) = stereo_weights(channels, mask).unwrap_or_else(|| (STEREO_MASK, vec![[1.0, 0.0], [0.0, 1.0]]));
            let block = weights.len() as u16 * 4;
            // 采样率和格式交给系统转换。
            let format = WAVEFORMATEXTENSIBLE {
                Format: WAVEFORMATEX { wFormatTag: WAVE_FORMAT_EXTENSIBLE as u16, nChannels: weights.len() as u16, nSamplesPerSec: AUDIO_RATE,
                    nAvgBytesPerSec: AUDIO_RATE * u32::from(block), nBlockAlign: block, wBitsPerSample: 32, cbSize: 22 },
                Samples: WAVEFORMATEXTENSIBLE_0 { wValidBitsPerSample: 32 }, dwChannelMask: mask, SubFormat: KSDATAFORMAT_SUBTYPE_IEEE_FLOAT,
            };
            client.Initialize(AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                TICKS_PER_SECOND, 0, ptr::from_ref(&format).cast(), None)
                .map_err(|error| Failure::new(if error.code() == AUDCLNT_E_UNSUPPORTED_FORMAT { "audio_format" } else { "audio" },
                    format!("Initialize loopback: {error}")))?;
            let capture = checked(client.GetService(), "WASAPI capture service")?;
            checked(client.Start(), "WASAPI Start")?;
            diagnostic("audio_capture_format", &format!("\"source\":\"default_playback_loopback\",\"device_channels\":{channels},\"channel_mask\":{mask}"));
            Ok(Self { enumerator, id, client, capture, weights, break_before: Break::Reopened })
        }
    }

    /// 取包直到停止或默认设备换了；设备断开时报错。
    fn run(&mut self, sender: &SyncSender<Packet>, shared: &Shared) -> Result<()> {
        let mut checked_at = Instant::now();
        while !shared.stop.load(Ordering::SeqCst) {
            #[cfg(test)]
            if shared.lose.swap(false, Ordering::SeqCst) { return Err(Failure::new("audio", "Injected device loss")); }
            self.forward(sender, shared)?;
            if checked_at.elapsed() >= DEVICE_CHECK {
                checked_at = Instant::now();
                // 一时查不到默认设备时继续用现在的，它真断开了取包会报错。
                if default_device(&self.enumerator).is_ok_and(|(_, id)| id != self.id) {
                    diagnostic("audio_device_changed", &self.id);
                    return Ok(());
                }
            }
            thread::sleep(POLL);
        }
        Ok(())
    }

    fn forward(&mut self, sender: &SyncSender<Packet>, shared: &Shared) -> Result<()> {
        let mut batch = Vec::new();
        while unsafe { checked(self.capture.GetNextPacketSize(), "WASAPI next packet")? } != 0 { batch.push(self.packet()?); }
        // 一次取到多个包时，从现在往前推算各自的到达时间。
        let mut arrived = ticks_now();
        for packet in batch.iter_mut().rev() {
            arrived -= packet.pcm.len() as i64 * TICKS_PER_SECOND / i64::from(AUDIO_RATE);
            packet.arrived = arrived;
        }
        for packet in batch {
            if let Err(TrySendError::Full(packet)) = sender.try_send(packet) {
                shared.dropped.fetch_add(1, Ordering::Relaxed);
                self.break_before = if packet.break_before == Break::Reopened { Break::Reopened } else { Break::Gap };
            }
        }
        Ok(())
    }

    fn packet(&mut self) -> Result<Packet> {
        let (mut data, mut frames, mut flags, mut begin) = (ptr::null_mut(), 0, 0, 0);
        unsafe {
            checked(self.capture.GetBuffer(&mut data, &mut frames, &mut flags, None, Some(&mut begin)), "WASAPI GetBuffer")?;
            let has = |flag: i32| flags & flag as u32 != 0;
            let pcm = if has(AUDCLNT_BUFFERFLAGS_SILENT.0) || data.is_null() { vec![[0.0; 2]; frames as usize] } else {
                to_stereo(std::slice::from_raw_parts(data.cast(), frames as usize * self.weights.len()), &self.weights)
            };
            checked(self.capture.ReleaseBuffer(frames), "WASAPI ReleaseBuffer")?;
            let flagged = if has(AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY.0) { Break::Gap } else { Break::None };
            let pending = std::mem::replace(&mut self.break_before, Break::None);
            Ok(Packet { begin: (!has(AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR.0)).then_some(begin as i64), arrived: 0,
                break_before: if pending == Break::None { flagged } else { pending }, pcm })
        }
    }
}

impl Drop for Device { fn drop(&mut self) { unsafe { let _ = self.client.Stop(); } } }

fn to_stereo(samples: &[f32], weights: &[Frame]) -> Vec<Frame> {
    samples.chunks_exact(weights.len()).map(|channels| {
        let mut output = [0.0; 2];
        for (sample, weight) in channels.iter().zip(weights) {
            if !sample.is_finite() { continue; }
            output[0] += sample * weight[0];
            output[1] += sample * weight[1];
        }
        output
    }).collect()
}

/// 各声道混进左右两边的比例；声道数与布局对不上时为空。
fn stereo_weights(channels: u16, mask: u32) -> Option<(u32, Vec<Frame>)> {
    // WAVEFORMATEXTENSIBLE 按 mask 从低位到高位排列，不能假定前两路就是左右声道。
    // https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/channel-mask
    let mask = match (mask, channels) { (0, 1) => 0x4, (0, 2) => STEREO_MASK, _ => mask };
    if !(1..=8).contains(&channels) || mask.count_ones() != u32::from(channels) || mask & !0x3ffff != 0 { return None; }
    if channels == 1 { return Some((mask, vec![[1.0, 1.0]])); }
    const SIDE: f32 = std::f32::consts::FRAC_1_SQRT_2;
    let mut weights: Vec<Frame> = (0..18).filter(|bit| mask & (1 << bit) != 0).map(|bit| match bit {
        0 => [1.0, 0.0], // front left
        1 => [0.0, 1.0], // front right
        3 => [0.5, 0.5], // LFE 保留低频，降低权重
        4 | 6 | 9 | 12 | 15 => [SIDE, 0.0],
        5 | 7 | 10 | 14 | 17 => [0.0, SIDE],
        _ => [SIDE; 2], // center / back center / top center
    }).collect();
    // 固定增益预留叠加空间，避免多声道同时响时削波；立体声保持原音量。
    for side in 0..2 {
        let gain = weights.iter().map(|weight| weight[side]).sum::<f32>().max(1.0);
        for weight in &mut weights { weight[side] /= gain; }
    }
    Some((mask, weights))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn surround_center_lfe_and_rear_channels_are_kept_in_stereo() {
        for mask in [0x3f_u32, 0x60f, 0x63f, 0xff] {
            let channels = mask.count_ones() as usize;
            let (_, weights) = stereo_weights(channels as u16, mask).unwrap();
            // 每一路单独发声：中置/LFE 两边都有，左右环绕不得串到另一边。
            for channel in 0..channels {
                let mut samples = vec![0.0; channels];
                samples[channel] = 0.5;
                let [left, right] = to_stereo(&samples, &weights)[0];
                match channel {
                    0 | 4 | 6 => assert!(left > 0.0 && right == 0.0),
                    1 | 5 | 7 => assert!(left == 0.0 && right > 0.0),
                    _ => assert!(left > 0.0 && left == right),
                }
            }
            for side in to_stereo(&vec![1.0; channels], &weights)[0] { assert!((side - 1.0).abs() < 1e-6); }
        }
    }

    #[test]
    fn speaker_mask_controls_channel_order_and_unknown_layouts_are_left_to_the_system() {
        let (_, weights) = stereo_weights(2, 0x5).unwrap(); // FL + FC，第二路不是右前方
        assert!(weights[0][1] == 0.0 && weights[1][0] > 0.0 && weights[1][1] > 0.0);
        for (channels, mask) in [(6, 0), (6, 3), (2, 0x8000_0001), (0, 0), (9, 0x1ff)] { assert!(stereo_weights(channels, mask).is_none()); }
        assert_eq!(stereo_weights(1, 0), Some((0x4, vec![[1.0, 1.0]])));
        assert_eq!(stereo_weights(2, 0), Some((0x3, vec![[1.0, 0.0], [0.0, 1.0]])));
    }

    /// 没有播放设备的机器上只核对错误码。
    #[test]
    fn a_lost_device_is_reopened_and_dropping_the_source_ends_its_thread() {
        let source = match Source::open() {
            Ok(source) => source,
            Err(error) => { assert_eq!(error.code, "audio_device", "{error}"); return; }
        };
        // 放一段静音，系统才会持续给包。
        let playing = Arc::new(AtomicBool::new(true));
        let player = thread::spawn({ let playing = playing.clone(); move || play_silence(&playing) });
        let reopened = |wait: Duration| {
            let until = Instant::now() + wait;
            while Instant::now() < until {
                if source.packets().any(|packet| packet.break_before == Break::Reopened && !packet.pcm.is_empty()) { return true; }
                thread::sleep(POLL);
            }
            false
        };
        let first = reopened(Duration::from_secs(5));
        source.shared.lose.store(true, Ordering::SeqCst);
        let again = first && reopened(Duration::from_secs(5));
        playing.store(false, Ordering::SeqCst);
        player.join().unwrap();
        assert!(first && again, "first={first}, again={again}");
        let shared = source.shared.clone();
        drop(source);
        assert_eq!(Arc::strong_count(&shared), 1);
    }

    fn play_silence(playing: &AtomicBool) {
        use windows::Win32::Media::Audio::IAudioRenderClient;
        let _com = Com::new().unwrap();
        unsafe {
            let enumerator: IMMDeviceEnumerator = CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL).unwrap();
            let client: IAudioClient = default_device(&enumerator).unwrap().0.Activate(CLSCTX_ALL, None).unwrap();
            let format = client.GetMixFormat().unwrap();
            client.Initialize(AUDCLNT_SHAREMODE_SHARED, 0, TICKS_PER_SECOND, 0, format, None).unwrap();
            CoTaskMemFree(Some(format.cast()));
            let (render, size): (IAudioRenderClient, u32) = (client.GetService().unwrap(), client.GetBufferSize().unwrap());
            client.Start().unwrap();
            while playing.load(Ordering::SeqCst) {
                let free = size - client.GetCurrentPadding().unwrap();
                render.GetBuffer(free).unwrap();
                render.ReleaseBuffer(free, AUDCLNT_BUFFERFLAGS_SILENT.0 as u32).unwrap();
                thread::sleep(POLL);
            }
            client.Stop().unwrap();
        }
    }

    #[test]
    fn non_finite_samples_become_silence() {
        let stereo = to_stereo(&[f32::NAN, 0.5, f32::INFINITY, f32::NEG_INFINITY], &[[1.0, 0.0], [0.0, 1.0]]);
        assert_eq!(stereo, [[0.0, 0.5], [0.0, 0.0]]);
    }
}
