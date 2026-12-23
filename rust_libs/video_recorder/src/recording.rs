use std::{marker::PhantomData, rc::Rc, thread, time::{Duration, Instant}};
use windows::Win32::{
    System::Threading::{GetCurrentThread, GetThreadPriority, SetThreadPriority, THREAD_PRIORITY, THREAD_PRIORITY_HIGHEST},
    UI::HiDpi::{SetThreadDpiAwarenessContext, DPI_AWARENESS_CONTEXT, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2},
};
use crate::{audio::{AudioCapture, qpc_ticks_100ns}, canvas::Canvas, capture::Capture,
    diagnostic::diagnostic, error::Result, options::Options,
    session::{ControlState, Event, Statistics}, writer::{create_device, Input, MfRuntime, OwnedOutput, Writer}};

/// 有的驱动能完成初始化，写入头几帧才报错；这么多秒内失败就改经内存编码，从头再录。
const GPU_TRIAL_SECONDS: f64 = 2.0;

/// 扩展只改变录制线程的 DPI 上下文，退出时恢复，不影响宿主的 Qt 窗口。
struct PhysicalPixels { previous: DPI_AWARENESS_CONTEXT, _thread: PhantomData<Rc<()>> }

impl PhysicalPixels {
    fn new() -> Self {
        Self { previous: unsafe { SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) },
            _thread: PhantomData }
    }
}

impl Drop for PhysicalPixels {
    fn drop(&mut self) {
        if !self.previous.0.is_null() { unsafe { SetThreadDpiAwarenessContext(self.previous); } }
    }
}

/// 处理器被占满时录制线程仍要按时醒来。只给显存路径用：它每帧几乎不占处理器，不会挤占别的程序。
struct RaisedPriority(i32);

impl RaisedPriority {
    fn new() -> Self {
        unsafe {
            let previous = GetThreadPriority(GetCurrentThread());
            let _ = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            Self(previous)
        }
    }
}

impl Drop for RaisedPriority {
    fn drop(&mut self) { unsafe { let _ = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY(self.0)); } }
}

/// 已经告诉调用方的内容；换一种方式从头再录时不重复，也不倒退。
#[derive(Default)]
struct Reported { ready: bool, next_progress: f64 }

impl Reported {
    /// 报过就绪之后，停止表示保存，只有取消才放弃。
    fn abandoned(&self, controls: &ControlState) -> bool {
        controls.is_cancelled() || !self.ready && controls.is_stopped()
    }
}

#[cfg(test)]
thread_local! { static ON_RESTART: std::cell::RefCell<Option<Box<dyn FnMut()>>> = const { std::cell::RefCell::new(None) }; }

fn stats(frames: u64, active: f64, dropped: u64) -> Statistics {
    Statistics { frames, elapsed_ms: (active.max(0.0) * 1000.0) as u64, dropped }
}

/// 抓屏所在的显卡能直接编码时，画面全程留在显存；不能时返回空，经内存交给编码器。
fn open_canvas(capture: &mut Capture, options: &Options) -> Option<Canvas> {
    capture.device().map_or_else(create_device, Ok)
        .and_then(|(device, context)| {
            let canvas = Canvas::new(&device, &context, options.width, options.height)?;
            capture.share_device(device, context);
            Ok(canvas)
        })
        .map_err(|error| diagnostic("gpu_unavailable", &error.message)).ok()
}

pub fn record(options: &Options, controls: &ControlState,
    emit: &mut impl FnMut(Event) -> Result<()>) -> Result<()>
{
    let _pixels = PhysicalPixels::new();
    options.validate()?;
    if controls.is_stopped() { return emit(Event::Cancelled(Statistics::default())); }
    // COM、MF、GDI、WASAPI 及编码器均在当前线程创建和释放。
    let _runtime = MfRuntime::new()?;
    let mut output = OwnedOutput::new(&options.output)?;
    let mut capture = Capture::new(options)?;
    let mut canvas = if options.hardware { open_canvas(&mut capture, options) } else { None };
    let mut hardware = options.hardware;
    let mut reported = Reported::default();
    loop {
        let input = match &canvas {
            Some(canvas) => Input::Gpu(canvas.device()),
            None if hardware => Input::Memory,
            None => Input::Software,
        };
        let audio = AudioCapture::new(options.audio)?;
        let writer = match Writer::new(options, &mut output, input) {
            Ok(writer) => writer,
            Err(error) if hardware => {
                diagnostic(if canvas.is_some() { "gpu_fallback" } else { "software_fallback" }, &error.message);
                if reported.abandoned(controls) { return emit(Event::Cancelled(Statistics::default())); }
                if canvas.take().is_none() { hardware = false; }
                continue;
            }
            Err(error) => return Err(error),
        };
        let _priority = canvas.is_some().then(RaisedPriority::new);
        if record_with(writer, audio, &mut canvas, &mut capture, &mut output, &mut reported, options, controls, emit)? {
            return Ok(());
        }
        canvas = None;
        #[cfg(test)]
        ON_RESTART.with_borrow_mut(|hook| if let Some(hook) = hook { hook() });
    }
}

/// 录到停止为止；返回 false 表示显存路径刚开始就失败，调用方应换一种方式从头再录。
#[allow(clippy::too_many_arguments)]
fn record_with(mut writer: Writer, mut audio: AudioCapture, canvas: &mut Option<Canvas>, capture: &mut Capture,
    output: &mut OwnedOutput, reported: &mut Reported, options: &Options, controls: &ControlState,
    emit: &mut impl FnMut(Event) -> Result<()>) -> Result<bool>
{
    if reported.abandoned(controls) {
        // 尚未写入任何帧，不封装将要删除的空流。
        emit(Event::Cancelled(Statistics::default()))?;
        return Ok(true);
    }
    let metadata = writer.metadata();
    let encoder = metadata.encoder.clone();
    let hardware = metadata.hardware;
    let identified = metadata.encoder_identified;
    let mut frames = 0u64;
    let mut dropped = 0u64;
    let mut max_queued = 0u64;
    let mut active = 0.0;
    let start = Instant::now();
    let mut deadline = start;
    let mut paused = Duration::ZERO;
    let mut pause_start = None;
    let interval = Duration::from_nanos(1_000_000_000 / u64::from(options.fps));
    // 重录途中按下的停止或暂停，等录到第一帧再执行，否则用户已经开始的录制会变成空的。
    let restarted = reported.ready;
    audio.start(qpc_ticks_100ns()?)?;
    let recording = (|| -> Result<()> {
        if !reported.ready {
            emit(Event::Ready { encoder: encoder.clone(), hardware, encoder_identified: identified,
                width: options.width, height: options.height, fps: options.fps,
                bitrate: options.bitrate, audio: options.audio })?;
            reported.ready = true;
        }
        while !controls.is_stopped() || (restarted && frames == 0 && !controls.is_cancelled()) {
            let now = Instant::now();
            active = pause_start.unwrap_or(now).duration_since(start).saturating_sub(paused).as_secs_f64();
            if options.duration.is_some_and(|limit| active >= limit) { break; }
            let pausing = controls.is_paused() && !(restarted && frames == 0);
            if pausing && pause_start.is_none() {
                audio.pause()?;
                audio.write_until(&writer, active)?;
                pause_start = Some(now);
                emit(Event::Paused(stats(frames, active, dropped)))?; continue;
            }
            if !controls.is_paused() {
                if let Some(since) = pause_start.take() {
                    let duration = now.duration_since(since);
                    paused += duration;
                    deadline += duration;
                    audio.resume((paused.as_secs_f64()*10_000_000.0) as i64)?;
                    emit(Event::Resumed(stats(frames, active, dropped)))?; continue;
                }
            }
            if pause_start.is_some() { thread::sleep(Duration::from_millis(10)); continue; }
            audio.poll()?;
            audio.write_until(&writer, active - 0.10)?;
            if now < deadline {
                thread::sleep((deadline.duration_since(now)+Duration::from_millis(1)).min(Duration::from_millis(10)));
                continue;
            }
            let timestamp = if frames == 0 { 0 } else { (active*10_000_000.0) as i64 };
            let accepted = if let Some(canvas) = canvas.as_mut() {
                #[cfg(test)]
                if options.fail_gpu_at == Some(frames) {
                    return Err(crate::error::Failure::new("encoding", "Injected GPU failure"));
                }
                capture.grab_to(canvas, options, frames)?;
                writer.write_canvas(canvas, timestamp)?
            } else {
                let bgra = capture.grab(options, frames)?;
                writer.write_video(bgra, options.width, options.height, timestamp)?;
                true
            };
            if accepted { frames += 1; } else { dropped += 1; }
            let queued = writer.queued_bytes();
            max_queued = max_queued.max(queued);
            let written = Instant::now();
            deadline += interval;
            // 系统编码器保持背压，过期机会丢弃，绝不积累整个录像的帧历史。
            while deadline + interval < written { deadline += interval; dropped += 1; }
            if active >= reported.next_progress {
                emit(Event::Progress { statistics: stats(frames, active, dropped),
                    queued_bytes: queued, max_queued_bytes: max_queued })?;
                reported.next_progress = active + 1.0;
            }
        }
        active = pause_start.unwrap_or_else(Instant::now).duration_since(start).saturating_sub(paused).as_secs_f64();
        if let Some(limit) = options.duration { active = active.min(limit); }
        if frames == 0 { return emit(Event::Cancelled(stats(frames, active, dropped))); }
        if pause_start.is_none() {
            let drain = Instant::now();
            while drain.elapsed() < Duration::from_millis(100) {
                audio.poll()?;
                thread::sleep(Duration::from_millis(5));
            }
            audio.pause()?;
        }
        audio.write_until(&writer, active)?;
        audio.finish_log();
        writer.finalize((active*10_000_000.0) as i64)?;
        if controls.is_cancelled() { return emit(Event::Cancelled(stats(frames, active, dropped))); }
        // 先关闭所有文件引用，后通知 Python，界面不把尚未封装的 MP4 当作成功。
        output.preserve();
        emit(Event::Complete { statistics: stats(frames, active, dropped), output: options.output.clone(),
            encoder, hardware, max_queued_bytes: max_queued })?;
        Ok(())
    })();
    if let Err(error) = &recording {
        // Python 回调失败也经过同一收尾路径，不再调用已失败的观察者。
        active = pause_start.unwrap_or_else(Instant::now).duration_since(start).saturating_sub(paused).as_secs_f64();
        if canvas.is_some() && error.code == "encoding" && active < GPU_TRIAL_SECONDS && !controls.is_stopped() {
            diagnostic("gpu_fallback", &error.message);
            return Ok(false);
        }
        if let Some(limit) = options.duration { active = active.min(limit); }
        let result = writer.finalize((active*10_000_000.0) as i64);
        diagnostic("failure_finalize", &format!("{result:?}"));
        let preserve = frames > 0 && !controls.is_cancelled();
        output.set_preserve(preserve);
        if preserve { diagnostic("partial_output", &options.output.to_string_lossy()); }
    }
    recording.map(|()| true)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::error::Failure;

    #[test]
    fn cancelled_before_run_does_not_open_output_or_encoder() {
        let options = Options { output: std::env::temp_dir().join("unused-video-recorder-cancel.mp4"),
            width: 320, height: 240, synthetic: true, ..Options::default() };
        let controls = ControlState::default();
        controls.cancel();
        let mut count = 0;
        record(&options, &controls, &mut |event| {
            let Event::Cancelled(stats) = event else { panic!("Unexpected session event") };
            assert_eq!(stats.frames, 0);
            count += 1;
            Ok(())
        }).unwrap();
        assert_eq!(count, 1);
    }

    #[test]
    fn cancelled_observer_failure_is_returned_without_followup_events() {
        let options = Options { output: std::env::temp_dir().join("unused-video-recorder-observer.mp4"),
            width: 320, height: 240, synthetic: true, ..Options::default() };
        let controls = ControlState::default();
        controls.stop();
        let mut calls = 0;
        let error = record(&options, &controls, &mut |_| {
            calls += 1;
            Err(Failure::new("observer", "Observer rejected cancellation"))
        }).unwrap_err();
        assert_eq!(error.code, "observer");
        assert_eq!(calls, 1);
    }

    /// 录一段合成画面，返回事件、录下的统计和实际用的是不是硬件编码器。
    fn record_synthetic(name: &str, controls: &ControlState, change: impl FnOnce(&mut Options)) -> (Vec<&'static str>, Statistics, bool) {
        let output = std::env::temp_dir().join(format!("jietuba-record-{name}-{}.mp4", std::process::id()));
        let _ = std::fs::remove_file(&output);
        let mut options = Options { output: output.clone(), width: 640, height: 480, synthetic: true, audio: false,
            duration: Some(0.6), ..Options::default() };
        change(&mut options);
        let (mut events, mut statistics, mut encoder_is_hardware) = (Vec::new(), Statistics::default(), false);
        record(&options, controls, &mut |event| {
            events.push(match event {
                Event::Ready { hardware, .. } => { encoder_is_hardware = hardware; "ready" }
                Event::Progress { .. } => "progress",
                Event::Paused(at) => { statistics = at; controls.stop(); "paused" }
                Event::Resumed(_) => "resumed",
                Event::Cancelled(at) => { statistics = at; "cancelled" }
                Event::Complete { statistics: done, .. } => { statistics = done; "complete" }
            });
            Ok(())
        }).unwrap();
        assert_eq!(output.exists(), events.last() == Some(&"complete"));
        if output.exists() {
            assert!(std::fs::metadata(&output).unwrap().len() > 1000);
            std::fs::remove_file(output).unwrap();
        }
        (events, statistics, encoder_is_hardware)
    }

    #[test]
    fn hardware_and_software_recordings_both_complete() {
        for hardware in [true, false] {
            let (events, statistics, used) = record_synthetic(if hardware { "hardware" } else { "software" },
                &ControlState::default(), |options| options.hardware = hardware);
            assert_eq!((events.first(), events.last()), (Some(&"ready"), Some(&"complete")));
            assert!(statistics.frames > 5 && (hardware || !used), "{statistics:?}");
        }
    }

    /// 显存路径在第 4 帧失败并从头再录，重录开始前执行 `act`；没有硬件编码器的机器上返回空。
    fn restart_with(name: &str, act: fn(&ControlState)) -> Option<(Vec<&'static str>, Statistics)> {
        let (controls, restarts) = (Rc::new(ControlState::default()), Rc::new(std::cell::Cell::new(0)));
        let hook = (controls.clone(), restarts.clone());
        ON_RESTART.set(Some(Box::new(move || { hook.1.set(hook.1.get() + 1); act(&hook.0); })));
        let (events, statistics, hardware) = record_synthetic(name, &controls, |options| options.fail_gpu_at = Some(3));
        ON_RESTART.set(None);
        assert_eq!(restarts.get(), u32::from(hardware), "hardware encoding must start on the GPU path and restart once");
        hardware.then_some((events, statistics))
    }

    #[test]
    fn an_early_gpu_failure_starts_over_without_repeating_what_was_reported() {
        let Some((events, statistics)) = restart_with("restart", |_| {}) else { return };
        // 从头录满整段；第一次已报过的进度不再报。
        assert_eq!(events, ["ready", "progress", "complete"]);
        assert!(statistics.elapsed_ms >= 600 && statistics.frames > 5, "{statistics:?}");
    }

    #[test]
    fn stopping_or_pausing_during_the_restart_still_saves_a_recording() {
        let Some((events, statistics)) = restart_with("restart-stop", ControlState::stop) else { return };
        assert_eq!((events.last(), statistics.frames), (Some(&"complete"), 1));
        let (events, statistics) = restart_with("restart-pause", ControlState::pause).unwrap();
        assert_eq!((&events[events.len() - 2..], statistics.frames), (&["paused", "complete"][..], 1));
        let (events, _) = restart_with("restart-cancel", ControlState::cancel).unwrap();
        assert_eq!(events.last(), Some(&"cancelled"));
    }
}
