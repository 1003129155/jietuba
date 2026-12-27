//! Playing and re-exporting a recorded MP4 for C. A handle runs once on the calling
//! thread; its control calls may come from any thread. Times are in 100 ns units of
//! the recording. Events are reported as in `video`.

use std::ffi::{c_char, c_void, CString};
use std::path::{Path, PathBuf};

use video_recorder::error::{Failure, Result};
use video_recorder::export::{export, CursorImage, Export, Mark};
use video_recorder::player::{Player, PlayerControls, PlayerEvent};
use video_recorder::session::ControlState;

use crate::panic::{guard, guard_with};
use crate::text::{str_arg, write_text};
use crate::video::JbVideoEventCallback;

/// Calls back with an event; a refusal becomes the failure "callback".
unsafe fn report(callback: JbVideoEventCallback, user: *mut c_void, name: &str, json: String) -> Result<()> {
    let callback = callback.ok_or_else(|| Failure::new("arguments", "callback must be callable"))?;
    let (name, json) = (CString::new(name).unwrap_or_default(), CString::new(json).unwrap_or_default());
    if callback(name.as_ptr(), json.as_ptr(), user) {
        return Ok(());
    }
    Err(Failure::new("callback", "The event was not taken"))
}

/// Runs `body`, writing a failure's code and message to the buffers.
unsafe fn run(code: *mut c_char, code_len: usize, message: *mut c_char, message_len: usize, body: impl FnOnce() -> Result<()>) -> bool {
    match body() {
        Ok(()) => true,
        Err(failure) => {
            write_text(failure.code, code, code_len);
            write_text(&failure.message, message, message_len);
            false
        }
    }
}

#[derive(Default)]
pub struct JbVideoPlayer {
    controls: PlayerControls,
}

#[no_mangle]
pub extern "C" fn jb_video_player_new() -> *mut JbVideoPlayer {
    guard(std::ptr::null_mut(), || Box::into_raw(Box::default()))
}

#[no_mangle]
pub unsafe extern "C" fn jb_video_player_free(ptr: *mut JbVideoPlayer) {
    guard((), || {
        if !ptr.is_null() {
            drop(Box::from_raw(ptr));
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_video_player_play(ptr: *const JbVideoPlayer, playing: bool) {
    guard((), || match ptr.as_ref() {
        Some(player) if playing => player.controls.play(),
        Some(player) => player.controls.pause(),
        None => {}
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_video_player_seek(ptr: *const JbVideoPlayer, time: i64) {
    guard((), || {
        if let Some(player) = ptr.as_ref() {
            player.controls.seek(time);
        }
    })
}

/// Only the pictures from `start` up to but not including `end` are played.
#[no_mangle]
pub unsafe extern "C" fn jb_video_player_set_range(ptr: *const JbVideoPlayer, start: i64, end: i64) {
    guard((), || {
        if let Some(player) = ptr.as_ref() {
            player.controls.set_range(start, end);
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_video_player_set_rate(ptr: *const JbVideoPlayer, rate: f64) {
    guard((), || {
        if let Some(player) = ptr.as_ref() {
            player.controls.set_rate(rate);
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_video_player_set_muted(ptr: *const JbVideoPlayer, muted: bool) {
    guard((), || {
        if let Some(player) = ptr.as_ref() {
            player.controls.set_muted(muted);
        }
    })
}

/// Ends jb_video_player_run.
#[no_mangle]
pub unsafe extern "C" fn jb_video_player_close(ptr: *const JbVideoPlayer) {
    guard((), || {
        if let Some(player) = ptr.as_ref() {
            player.controls.close();
        }
    })
}

/// Opens `path` paused on its first picture and plays as told until closed. Events: "ready"
/// (surface, a composition surface handle of this process; width; height; duration; audio),
/// "frame" (time) for each picture put on the surface, "finished" at the end of the range.
#[no_mangle]
pub unsafe extern "C" fn jb_video_player_run(
    ptr: *const JbVideoPlayer,
    path: *const c_char,
    callback: JbVideoEventCallback,
    user: *mut c_void,
    code: *mut c_char,
    code_len: usize,
    message: *mut c_char,
    message_len: usize,
) -> bool {
    guard_with(
        |text| run(code, code_len, message, message_len, || Err(Failure::new("backend", text))),
        || {
            run(code, code_len, message, message_len, || {
                let player = ptr.as_ref().ok_or_else(|| Failure::new("state", "The player is unavailable"))?;
                let path = str_arg(path).ok_or_else(|| Failure::new("arguments", "Path is not valid Unicode"))?;
                Player::open(Path::new(path))?.run(&player.controls, &mut |event| {
                    let (name, json) = match event {
                        PlayerEvent::Ready { surface, width, height, duration, audio } => (
                            "ready",
                            format!("{{\"surface\":{surface},\"width\":{width},\"height\":{height},\"duration\":{duration},\"audio\":{audio}}}"),
                        ),
                        PlayerEvent::Frame(time) => ("frame", format!("{{\"time\":{time}}}")),
                        PlayerEvent::Finished => ("finished", "{}".to_owned()),
                    };
                    report(callback, user, name, json)
                })
            })
        },
    )
}

/// Tightly packed premultiplied RGBA.
#[repr(C)]
pub struct JbVideoImage {
    width: u32,
    height: u32,
    rgba: *const u8,
}

/// Draws images[image] with its top-left corner at (x, y) on the pictures from start up to end.
#[repr(C)]
pub struct JbVideoMark {
    start: i64,
    end: i64,
    image: u32,
    x: i32,
    y: i32,
}

/// The pictures from start up to end of source go to output, a new file.
#[repr(C)]
pub struct JbVideoExportTask {
    source: *const c_char,
    output: *const c_char,
    start: i64,
    end: i64,
    rate: f64,
    fps: u32,
    bitrate: u32,
    audio: bool,
    hardware: bool,
    images: *const JbVideoImage,
    image_count: usize,
    marks: *const JbVideoMark,
    mark_count: usize,
}

pub struct JbVideoExport {
    task: Export,
    controls: ControlState,
}

unsafe fn items<'a, T>(first: *const T, count: usize) -> &'a [T] {
    if first.is_null() || count == 0 {
        return &[];
    }
    std::slice::from_raw_parts(first, count)
}

unsafe fn export_task(task: &JbVideoExportTask) -> Option<Export> {
    let images = items(task.images, task.image_count).iter().map(|image| {
        let pixels = items(image.rgba, image.width as usize * image.height as usize * 4);
        CursorImage::from_premultiplied(image.width, image.height, pixels)
    });
    let marks = items(task.marks, task.mark_count).iter();
    Some(Export {
        source: PathBuf::from(str_arg(task.source)?),
        output: PathBuf::from(str_arg(task.output)?),
        start: task.start,
        end: task.end,
        rate: task.rate,
        audio: task.audio,
        fps: task.fps,
        bitrate: task.bitrate,
        hardware: task.hardware,
        images: images.collect::<Option<_>>()?,
        marks: marks.map(|mark| Mark { start: mark.start, end: mark.end, image: mark.image as usize, x: mark.x, y: mark.y }).collect(),
    })
}

/// Copies the task; null when its paths or images are not valid.
#[no_mangle]
pub unsafe extern "C" fn jb_video_export_new(task: *const JbVideoExportTask) -> *mut JbVideoExport {
    guard(std::ptr::null_mut(), || match task.as_ref().and_then(|task| export_task(task)) {
        Some(task) => Box::into_raw(Box::new(JbVideoExport { task, controls: ControlState::default() })),
        None => std::ptr::null_mut(),
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_video_export_free(ptr: *mut JbVideoExport) {
    guard((), || {
        if !ptr.is_null() {
            drop(Box::from_raw(ptr));
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_video_export_cancel(ptr: *const JbVideoExport) {
    guard((), || {
        if let Some(export) = ptr.as_ref() {
            export.controls.cancel();
        }
    })
}

/// Events: "progress" (part, 0 to 1), then "complete" once the file is written, or
/// "cancelled"; without "complete" no file is left behind.
#[no_mangle]
pub unsafe extern "C" fn jb_video_export_run(
    ptr: *const JbVideoExport,
    callback: JbVideoEventCallback,
    user: *mut c_void,
    code: *mut c_char,
    code_len: usize,
    message: *mut c_char,
    message_len: usize,
) -> bool {
    guard_with(
        |text| run(code, code_len, message, message_len, || Err(Failure::new("backend", text))),
        || {
            run(code, code_len, message, message_len, || {
                let task = ptr.as_ref().ok_or_else(|| Failure::new("state", "The export is unavailable"))?;
                let done = export(&task.task, &task.controls, &mut |part| report(callback, user, "progress", format!("{{\"part\":{part:.4}}}")))?;
                report(callback, user, if done { "complete" } else { "cancelled" }, "{}".to_owned())
            })
        },
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::CStr;
    use std::ptr::{null, null_mut};

    unsafe extern "C" fn take(name: *const c_char, json: *const c_char, user: *mut c_void) -> bool {
        let events = &mut *user.cast::<Vec<(String, String)>>();
        let text = |ptr| CStr::from_ptr(ptr).to_string_lossy().into_owned();
        events.push((text(name), text(json)));
        true
    }

    const FIXTURE: &CStr = match CStr::from_bytes_with_nul(concat!(env!("CARGO_MANIFEST_DIR"), "/../tests/fixtures/numbered.mp4\0").as_bytes()) {
        Ok(path) => path,
        Err(_) => panic!(),
    };

    fn failure(run: impl FnOnce(*mut c_char, usize, *mut c_char, usize) -> bool) -> (bool, String) {
        let (mut code, mut message) = ([0 as c_char; 32], [0 as c_char; 256]);
        let done = run(code.as_mut_ptr(), code.len(), message.as_mut_ptr(), message.len());
        (done, unsafe { CStr::from_ptr(code.as_ptr()) }.to_str().unwrap().to_owned())
    }

    #[test]
    fn a_player_reports_what_it_opened_and_closes() {
        unsafe extern "C" fn close_at_once(name: *const c_char, json: *const c_char, user: *mut c_void) -> bool {
            let (player, events) = &mut *user.cast::<(*mut JbVideoPlayer, Vec<(String, String)>)>();
            jb_video_player_close(*player);
            take(name, json, std::ptr::from_mut(events).cast())
        }
        unsafe {
            let player = jb_video_player_new();
            jb_video_player_seek(null(), 0);
            jb_video_player_seek(player, 5_000_000);
            jb_video_player_play(player, true);
            jb_video_player_play(player, false);
            jb_video_player_set_range(player, 0, 10_000_000);
            jb_video_player_set_rate(player, 2.0);
            jb_video_player_set_muted(player, true);
            let mut seen: (*mut JbVideoPlayer, Vec<(String, String)>) = (player, Vec::new());
            let run = failure(|code, code_len, message, message_len| {
                jb_video_player_run(player, FIXTURE.as_ptr(), Some(close_at_once), std::ptr::from_mut(&mut seen).cast(), code, code_len, message, message_len)
            });
            assert_eq!(run, (true, String::new()));
            assert_eq!(seen.1.len(), 1);
            let ready: serde_json::Value = serde_json::from_str(&seen.1[0].1).unwrap();
            assert_eq!((seen.1[0].0.as_str(), &ready["width"], &ready["height"], &ready["audio"]), ("ready", &326.into(), &246.into(), &true.into()));
            assert!(ready["duration"].as_i64().unwrap() > 29_000_000 && ready["surface"].as_u64().unwrap() > 0);
            jb_video_player_free(player);
            jb_video_player_free(null_mut());
            let missing = failure(|code, code_len, message, message_len| {
                jb_video_player_run(null(), FIXTURE.as_ptr(), Some(take), null_mut(), code, code_len, message, message_len)
            });
            assert_eq!(missing, (false, "state".to_owned()));
        }
    }

    #[test]
    fn an_export_copies_its_task_and_reports_until_it_is_complete() {
        let output = std::env::temp_dir().join(format!("jietuba-native-export-{}.mp4", std::process::id()));
        let _ = std::fs::remove_file(&output);
        let path = CString::new(output.to_str().unwrap()).unwrap();
        let run = |change: &dyn Fn(&mut JbVideoExportTask), cancel: bool| unsafe {
            let pixels = vec![255u8; 16];
            let image = JbVideoImage { width: 2, height: 2, rgba: pixels.as_ptr() };
            let mark = JbVideoMark { start: 0, end: 10_000_000, image: 0, x: 4, y: 4 };
            let mut task = JbVideoExportTask {
                source: FIXTURE.as_ptr(), output: path.as_ptr(), start: 0, end: 5_000_000, rate: 1.0, fps: 30, bitrate: 1_000_000,
                audio: true, hardware: false, images: &image, image_count: 1, marks: &mark, mark_count: 1,
            };
            change(&mut task);
            let export = jb_video_export_new(&task);
            if export.is_null() { return (false, "null".to_owned(), vec![]); }
            if cancel { jb_video_export_cancel(export); }
            let mut events: Vec<(String, String)> = vec![];
            let (done, code) = failure(|code, code_len, message, message_len| {
                jb_video_export_run(export, Some(take), std::ptr::from_mut(&mut events).cast(), code, code_len, message, message_len)
            });
            jb_video_export_free(export);
            (done, code, events)
        };
        let (done, code, events) = run(&|_| {}, false);
        assert_eq!((done, code.as_str(), events.last().unwrap().0.as_str()), (true, "", "complete"));
        assert!(events.len() > 5 && events[..events.len() - 1].iter().all(|(name, _)| name == "progress"));
        assert!(std::fs::metadata(&output).unwrap().len() > 1000);
        assert_eq!(run(&|_| {}, false).1, "output_exists");
        std::fs::remove_file(&output).unwrap();
        let (done, _, events) = run(&|_| {}, true);
        assert_eq!((done, events), (true, vec![("cancelled".to_owned(), "{}".to_owned())]));
        assert!(!output.exists());
        assert_eq!(run(&|task| task.source = null(), false).1, "null");
        assert_eq!(run(&|task| task.rate = 0.0, false).1, "arguments");
        unsafe {
            assert!(jb_video_export_new(null()).is_null());
            jb_video_export_free(null_mut());
            jb_video_export_cancel(null());
        }
    }
}
