//! pyclipboard for C. Mirrors the reference Python binding's ClipboardManager and the
//! module functions the application uses (set_clipboard_text, MAX_STITCHED_PIXELS).
//! Items and groups cross as JSON with the binding's attribute names; failures return
//! false with the binding's exception message in the error buffer.

use std::ffi::{c_char, c_void, CString};
use std::sync::Arc;

use pyclipboard::database::CaptureFailure;
use pyclipboard::group_kind::{self, FilterRule};
use pyclipboard::manager::{self, ClipboardManager, MultiPasteOptions};
use pyclipboard::multi_paste;
use pyclipboard::text_kind;
use pyclipboard::types::{PyClipboardItem, PyGroup};

use crate::panic::{guard, guard_error};
use crate::text::{owned_text, str_arg, write_text};

pub struct JbClipboard {
    inner: ClipboardManager,
}

/// Receives each recorded item as JSON on the watcher thread; the text is valid only during the call.
pub type JbClipboardItemCallback = Option<unsafe extern "C" fn(item_json: *const c_char, user: *mut c_void)>;

/// Told on the watcher thread of a copy that could not be recorded; the text is valid only during the call.
pub type JbClipboardFailureCallback = Option<unsafe extern "C" fn(disk_full: bool, message: *const c_char, user: *mut c_void)>;

struct CallbackTarget<F> {
    callback: F,
    user: *mut c_void,
}

// SAFETY: the caller keeps `user` valid and callable from the watcher thread until
// jb_clipboard_stop_monitor returns.
unsafe impl<F> Send for CallbackTarget<F> {}
unsafe impl<F> Sync for CallbackTarget<F> {}

impl CallbackTarget<unsafe extern "C" fn(*const c_char, *mut c_void)> {
    fn notify(&self, item: &PyClipboardItem) {
        if let Ok(json) = CString::new(item_json(item).replace('\0', "")) {
            // SAFETY: see the Send impl above.
            unsafe { (self.callback)(json.as_ptr(), self.user) };
        }
    }
}

impl CallbackTarget<unsafe extern "C" fn(bool, *const c_char, *mut c_void)> {
    fn notify(&self, failure: &CaptureFailure) {
        if let Ok(message) = CString::new(failure.message.replace('\0', "")) {
            // SAFETY: see the Send impl above.
            unsafe { (self.callback)(failure.disk_full, message.as_ptr(), self.user) };
        }
    }
}

fn item_json(item: &PyClipboardItem) -> String {
    serde_json::to_string(item).unwrap_or_else(|_| "null".to_string())
}

fn group_json(group: &PyGroup) -> serde_json::Value {
    serde_json::json!({
        "id": group.id,
        "name": group.name,
        "color": group.color,
        "icon": group.icon,
        "item_order": group.item_order,
        "created_at": group.created_at,
        "group_type": group.group_type,
        "filter_rule": group.filter_rule,
    })
}

unsafe fn opt_i64(ptr: *const i64) -> Option<i64> {
    ptr.as_ref().copied()
}

unsafe fn opt_string(ptr: *const c_char) -> Option<String> {
    str_arg(ptr).map(str::to_owned)
}

/// A filter rule passed as JSON; null means none. Its conditions are checked by the core.
unsafe fn rule_arg(ptr: *const c_char) -> Result<Option<FilterRule>, String> {
    match str_arg(ptr) {
        Some(json) => serde_json::from_str(json).map(Some).map_err(|e| format!("invalid filter rule: {e}")),
        None => Ok(None),
    }
}

unsafe fn put_text(text: &str, out: *mut *mut c_char) {
    if let Some(slot) = out.as_mut() {
        *slot = owned_text(text);
    }
}

/// Reports a result: Ok stores the value through `store`, Err writes the message.
unsafe fn finish<T>(result: Result<T, String>, error: *mut c_char, error_len: usize, store: impl FnOnce(T)) -> bool {
    match result {
        Ok(value) => {
            store(value);
            true
        }
        Err(message) => {
            write_text(&message, error, error_len);
            false
        }
    }
}

macro_rules! manager_or_fail {
    ($ptr:expr, $error:expr, $error_len:expr) => {
        match $ptr.as_ref() {
            Some(clipboard) => &clipboard.inner,
            None => {
                write_text("invalid argument", $error, $error_len);
                return false;
            }
        }
    };
}

/// Opens (creating when needed) the database at `db_path`. Null on failure.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_open(db_path: *const c_char, error: *mut c_char, error_len: usize) -> *mut JbClipboard {
    guard_error(std::ptr::null_mut(), error, error_len, || {
        let Some(path) = str_arg(db_path) else {
            write_text("invalid database path", error, error_len);
            return std::ptr::null_mut();
        };
        match ClipboardManager::new(Some(path.to_owned())) {
            Ok(inner) => Box::into_raw(Box::new(JbClipboard { inner })),
            Err(message) => {
                write_text(&message, error, error_len);
                std::ptr::null_mut()
            }
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_free(ptr: *mut JbClipboard) {
    guard((), || {
        if !ptr.is_null() {
            drop(Box::from_raw(ptr));
        }
    })
}

/// Frees text returned by this module.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_text_free(ptr: *mut c_char) {
    guard((), || {
        if !ptr.is_null() {
            drop(CString::from_raw(ptr));
        }
    })
}

/// Frees bytes returned by jb_clipboard_get_image_data.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_bytes_free(ptr: *mut u8, len: usize) {
    guard((), || {
        if !ptr.is_null() {
            drop(Box::from_raw(std::ptr::slice_from_raw_parts_mut(ptr, len)));
        }
    })
}

/// Frees ids returned by jb_clipboard_paste_items.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_ids_free(ptr: *mut i64, len: usize) {
    guard((), || {
        if !ptr.is_null() {
            drop(Box::from_raw(std::ptr::slice_from_raw_parts_mut(ptr, len)));
        }
    })
}

#[no_mangle]
pub extern "C" fn jb_clipboard_max_stitched_pixels() -> u64 {
    guard(0, || {
        multi_paste::MAX_STITCHED_PIXELS
    })
}

/// Reads a color item's text into `out_rgba` (4 bytes: red, green, blue, alpha); false when it is no color.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_parse_color(text: *const c_char, out_rgba: *mut u8) -> bool {
    guard(false, || match (str_arg(text).and_then(text_kind::parse_color), out_rgba.is_null()) {
        (Some(rgba), false) => {
            std::ptr::copy_nonoverlapping(rgba.as_ptr(), out_rgba, 4);
            true
        }
        _ => false,
    })
}

/// Name of the clipboard format the color picker adds to mark its text as a color; static, not freed.
#[no_mangle]
pub extern "C" fn jb_clipboard_color_marker_format() -> *const c_char {
    guard(std::ptr::null(), || {
        static NAME: std::sync::OnceLock<CString> = std::sync::OnceLock::new();
        NAME.get_or_init(|| CString::new(text_kind::COLOR_MARKER_FORMAT).unwrap_or_default()).as_ptr()
    })
}

/// The paths in a path item's text as a JSON array (free with jb_clipboard_text_free); empty for other text.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_text_paths(text: *const c_char) -> *mut c_char {
    guard(std::ptr::null_mut(), || {
        let paths = str_arg(text).map(text_kind::paths).unwrap_or_default();
        owned_text(&serde_json::to_string(&paths).unwrap_or_else(|_| "[]".to_string()))
    })
}

/// Every kind a filter rule can name, as a JSON array (free with jb_clipboard_text_free): the content types,
/// the text sub-kinds, then `file:` plus each file sub-kind.
#[no_mangle]
pub extern "C" fn jb_clipboard_filter_kinds() -> *mut c_char {
    guard(std::ptr::null_mut(), || {
        owned_text(&serde_json::to_string(&group_kind::filter_kinds()).unwrap_or_else(|_| "[]".to_string()))
    })
}

/// Whether a group of `group_type` stores items of `content_type` with text sub-kind `sub_kind` (null for none).
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_group_accepts(group_type: i64, content_type: *const c_char, sub_kind: *const c_char) -> bool {
    guard(false, || match str_arg(content_type) {
        Some(content_type) => group_kind::accepts(group_type, content_type, str_arg(sub_kind).unwrap_or("")),
        None => false,
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_set_text(text: *const c_char, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let Some(text) = str_arg(text) else {
            write_text("invalid argument", error, error_len);
            return false;
        };
        finish(manager::set_clipboard_text(text), error, error_len, |_| {})
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_set_text_unrecorded(text: *const c_char, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let Some(text) = str_arg(text) else {
            write_text("invalid argument", error, error_len);
            return false;
        };
        finish(manager::set_clipboard_text_unrecorded(text), error, error_len, |_| {})
    })
}

/// The database path; free with jb_clipboard_text_free.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_db_path(ptr: *const JbClipboard) -> *mut c_char {
    guard(std::ptr::null_mut(), || {
        ptr.as_ref().map_or(std::ptr::null_mut(), |clipboard| owned_text(&clipboard.inner.db_path()))
    })
}

/// The image folder beside the database (created when missing); free with jb_clipboard_text_free.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_images_dir(ptr: *const JbClipboard) -> *mut c_char {
    guard(std::ptr::null_mut(), || {
        ptr.as_ref().map_or(std::ptr::null_mut(), |clipboard| owned_text(&clipboard.inner.get_images_dir()))
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_set_history_limit(ptr: *const JbClipboard, limit: i64) {
    guard((), || {
        if let Some(clipboard) = ptr.as_ref() {
            clipboard.inner.set_history_limit(limit);
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_history_limit(ptr: *const JbClipboard) -> i64 {
    guard(0, || {
        ptr.as_ref().map_or(0, |clipboard| clipboard.inner.get_history_limit())
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_set_record_private(ptr: *const JbClipboard, on: bool) {
    guard((), || {
        if let Some(clipboard) = ptr.as_ref() {
            clipboard.inner.set_record_private(on);
        }
    })
}

/// The general pasteboard is one object for the whole program; begin before using it, on any thread.
/// True when a matching `jb_pasteboard_end_turn` is due.
#[cfg(target_os = "macos")]
#[no_mangle]
pub extern "C" fn jb_pasteboard_begin_turn() -> bool {
    guard(false, pyclipboard::mac_clipboard::begin_turn)
}

/// # Safety
/// This thread's `jb_pasteboard_begin_turn` returned true.
#[cfg(target_os = "macos")]
#[no_mangle]
pub unsafe extern "C" fn jb_pasteboard_end_turn() {
    guard((), || pyclipboard::mac_clipboard::end_turn())
}

/// No lock to take before the item callback, unlike the Python binding's GIL.
fn run_callback(call: &mut dyn FnMut()) {
    call();
}

/// Starts the watcher thread; a null callback records without notifying. Neither callback is called after jb_clipboard_stop_monitor.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_start_monitor(
    ptr: *const JbClipboard,
    callback: JbClipboardItemCallback,
    on_failure: JbClipboardFailureCallback,
    user: *mut c_void,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let callback = callback.map(|callback| {
            let target = CallbackTarget { callback, user };
            Arc::new(move |item: &PyClipboardItem| target.notify(item)) as manager::ItemCallback
        });
        let on_failure = on_failure.map(|callback| {
            let target = CallbackTarget { callback, user };
            Arc::new(move |failure: &CaptureFailure| target.notify(failure)) as manager::FailureCallback
        });
        finish(manager.start_monitor(callback, on_failure, run_callback), error, error_len, |_| {})
    })
}

/// Stops the watcher and waits for its thread; the callback is not called afterwards.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_stop_monitor(ptr: *const JbClipboard) {
    guard((), || {
        if let Some(clipboard) = ptr.as_ref() {
            clipboard.inner.stop_monitor(|join| join());
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_is_monitoring(ptr: *const JbClipboard) -> bool {
    guard(false, || {
        ptr.as_ref().is_some_and(|clipboard| clipboard.inner.is_monitoring())
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_pause_for_update(ptr: *const JbClipboard) -> bool {
    guard(false, || {
        ptr.as_ref().is_some_and(|clipboard| clipboard.inner.pause_for_update())
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_resume_after_update(ptr: *const JbClipboard) {
    guard((), || {
        if let Some(clipboard) = ptr.as_ref() {
            clipboard.inner.resume_after_update();
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_pending_writes(ptr: *const JbClipboard) -> usize {
    guard(0, || {
        ptr.as_ref().map_or(0, |clipboard| clipboard.inner.pending_writes())
    })
}

/// One page of history as a JSON array of items. `kind` (content type or text sub-kind) and `app`
/// (source exe name) narrow it; null for either means any. `ungrouped_only` leaves out items in a group.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn jb_clipboard_get_history(
    ptr: *const JbClipboard,
    offset: i64,
    limit: i64,
    search: *const c_char,
    kind: *const c_char,
    app: *const c_char,
    start_time: *const i64,
    end_time: *const i64,
    ungrouped_only: bool,
    out_json: *mut *mut c_char,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let filter = FilterRule { kind: opt_string(kind), app: opt_string(app) };
        let result = manager.get_history(offset, limit, opt_string(search), &filter, opt_i64(start_time), opt_i64(end_time), ungrouped_only);
        finish(result, error, error_len, |page| {
            put_text(&serde_json::to_string(&page).unwrap_or_else(|_| "[]".to_string()), out_json)
        })
    })
}

/// The source apps seen in the history as a JSON array of {"app", "count"}, most items first;
/// the application's own executables are merged into one "jietuba" entry.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_source_apps(ptr: *const JbClipboard, out_json: *mut *mut c_char, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.source_apps(), error, error_len, |apps| {
            let list: Vec<serde_json::Value> = apps.iter().map(|(app, count)| serde_json::json!({"app": app, "count": count})).collect();
            put_text(&serde_json::Value::Array(list).to_string(), out_json)
        })
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_get_count(ptr: *const JbClipboard, out: *mut i64, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.get_count(), error, error_len, |count| {
            if let Some(slot) = out.as_mut() {
                *slot = count;
            }
        })
    })
}

/// The item as JSON, or "null" when no such id.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_get_item(ptr: *const JbClipboard, id: i64, out_json: *mut *mut c_char, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.get_item(id), error, error_len, |item| {
            put_text(&item.as_ref().map_or_else(|| "null".to_string(), item_json), out_json)
        })
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_delete_item(ptr: *const JbClipboard, id: i64, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.delete_item(id), error, error_len, |_| {})
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_clear_history(ptr: *const JbClipboard, keep_grouped: bool, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.clear_history(keep_grouped), error, error_len, |_| {})
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_clear_unpinned_ungrouped(ptr: *const JbClipboard, vacuum: bool, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.clear_unpinned_ungrouped(vacuum), error, error_len, |_| {})
    })
}

/// Whether the database keeps everything in one file (not WAL); see Database::single_file.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_single_file(ptr: *const JbClipboard) -> bool {
    guard(false, || {
        ptr.as_ref().is_some_and(|clipboard| clipboard.inner.single_file())
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_set_single_file(ptr: *const JbClipboard, on: bool, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.set_single_file(on), error, error_len, |_| {})
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_toggle_pin(ptr: *const JbClipboard, id: i64, out_pinned: *mut bool, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.toggle_pin(id), error, error_len, |pinned| {
            if let Some(slot) = out_pinned.as_mut() {
                *slot = pinned;
            }
        })
    })
}

/// Adds an item; null content_type means "text", null title means none.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_add_item(
    ptr: *const JbClipboard,
    content: *const c_char,
    content_type: *const c_char,
    title: *const c_char,
    out_id: *mut i64,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let Some(content) = opt_string(content) else {
            write_text("invalid argument", error, error_len);
            return false;
        };
        finish(manager.add_item(content, opt_string(content_type), opt_string(title)), error, error_len, |id| {
            if let Some(slot) = out_id.as_mut() {
                *slot = id;
            }
        })
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_update_item(
    ptr: *const JbClipboard,
    id: i64,
    content: *const c_char,
    title: *const c_char,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let Some(content) = opt_string(content) else {
            write_text("invalid argument", error, error_len);
            return false;
        };
        finish(manager.update_item(id, content, opt_string(title)), error, error_len, |_| {})
    })
}

/// Null before/after ids mean the start/end of the list.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_move_item_between(
    ptr: *const JbClipboard,
    id: i64,
    before_id: *const i64,
    after_id: *const i64,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.move_item_between(id, opt_i64(before_id), opt_i64(after_id)), error, error_len, |_| {})
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_create_group(
    ptr: *const JbClipboard,
    name: *const c_char,
    color: *const c_char,
    icon: *const c_char,
    group_type: i64,
    filter_rule: *const c_char,
    out_id: *mut i64,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let Some(name) = opt_string(name) else {
            write_text("invalid argument", error, error_len);
            return false;
        };
        let result = rule_arg(filter_rule).and_then(|rule| manager.create_group(name, opt_string(color), opt_string(icon), group_type, rule));
        finish(result, error, error_len, |id| {
            if let Some(slot) = out_id.as_mut() {
                *slot = id;
            }
        })
    })
}

/// Every group as a JSON array.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_get_groups(ptr: *const JbClipboard, out_json: *mut *mut c_char, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.get_groups(), error, error_len, |groups| {
            let list: Vec<serde_json::Value> = groups.iter().map(group_json).collect();
            put_text(&serde_json::Value::Array(list).to_string(), out_json)
        })
    })
}

/// {"count": items in the group, "accepted_by": ids of the other groups that take all of them}
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_group_contents(ptr: *const JbClipboard, id: i64, out_json: *mut *mut c_char, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.group_contents(id), error, error_len, |(count, accepted_by)| {
            put_text(&serde_json::json!({ "count": count, "accepted_by": accepted_by }).to_string(), out_json)
        })
    })
}

/// The group's items go to the group move_to, first there when at_top, else last; a null move_to puts them back in the history.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_delete_group(
    ptr: *const JbClipboard,
    id: i64,
    move_to: *const i64,
    at_top: bool,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.delete_group(id, opt_i64(move_to), at_top), error, error_len, |_| {})
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_rename_group(ptr: *const JbClipboard, id: i64, name: *const c_char, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let Some(name) = opt_string(name) else {
            write_text("invalid argument", error, error_len);
            return false;
        };
        finish(manager.rename_group(id, name), error, error_len, |_| {})
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_update_group(
    ptr: *const JbClipboard,
    id: i64,
    name: *const c_char,
    color: *const c_char,
    icon: *const c_char,
    group_type: i64,
    filter_rule: *const c_char,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let Some(name) = opt_string(name) else {
            write_text("invalid argument", error, error_len);
            return false;
        };
        let result = rule_arg(filter_rule).and_then(|rule| manager.update_group(id, name, opt_string(color), opt_string(icon), group_type, rule));
        finish(result, error, error_len, |_| {})
    })
}

/// Puts the items in the group as one block in the given order, first in the group when at_top, else last.
/// A null group id takes them out of their group.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_move_items_to_group(
    ptr: *const JbClipboard,
    ids: *const i64,
    count: usize,
    group_id: *const i64,
    at_top: bool,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let ids: &[i64] = if count == 0 || ids.is_null() { &[] } else { std::slice::from_raw_parts(ids, count) };
        finish(manager.move_items_to_group(ids, opt_i64(group_id), at_top), error, error_len, |_| {})
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_move_group_between(
    ptr: *const JbClipboard,
    id: i64,
    before_id: *const i64,
    after_id: *const i64,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.move_group_between(id, opt_i64(before_id), opt_i64(after_id)), error, error_len, |_| {})
    })
}

/// One page of a group (null id: ungrouped items) as a JSON array of items.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_get_by_group(
    ptr: *const JbClipboard,
    group_id: *const i64,
    offset: i64,
    limit: i64,
    out_json: *mut *mut c_char,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.get_by_group(opt_i64(group_id), offset, limit), error, error_len, |page| {
            put_text(&serde_json::to_string(&page).unwrap_or_else(|_| "[]".to_string()), out_json)
        })
    })
}

/// One page of a group after search, kind, app and time filters, which apply before paging;
/// null for any of them means no filter. Same order as jb_clipboard_get_by_group.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn jb_clipboard_get_group_items(
    ptr: *const JbClipboard,
    group_id: i64,
    offset: i64,
    limit: i64,
    search: *const c_char,
    kind: *const c_char,
    app: *const c_char,
    start_time: *const i64,
    end_time: *const i64,
    out_json: *mut *mut c_char,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let filter = FilterRule { kind: opt_string(kind), app: opt_string(app) };
        let result = manager.get_group_items(group_id, offset, limit, opt_string(search), &filter, opt_i64(start_time), opt_i64(end_time));
        finish(result, error, error_len, |page| {
            put_text(&serde_json::to_string(&page).unwrap_or_else(|_| "[]".to_string()), out_json)
        })
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_paste_item(
    ptr: *const JbClipboard,
    id: i64,
    with_html: bool,
    move_to_top: bool,
    out_ok: *mut bool,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.paste_item(id, with_html, move_to_top), error, error_len, |ok| {
            if let Some(slot) = out_ok.as_mut() {
                *slot = ok;
            }
        })
    })
}

/// Writes the files a path item names to the clipboard; `*out_ok` is false when none of them exists.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_paste_as_files(ptr: *const JbClipboard, id: i64, out_ok: *mut bool, error: *mut c_char, error_len: usize) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        finish(manager.paste_as_files(id), error, error_len, |ok| {
            if let Some(slot) = out_ok.as_mut() {
                *slot = ok;
            }
        })
    })
}

/// Pastes several items as one; `*out_ids` (free with jb_clipboard_ids_free) holds the ids used.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn jb_clipboard_paste_items(
    ptr: *const JbClipboard,
    ids: *const i64,
    count: usize,
    with_html: bool,
    move_to_top: bool,
    separator: *const c_char,
    plain_text: bool,
    layout: *const c_char,
    keep_in_history: bool,
    out_ids: *mut *mut i64,
    out_count: *mut usize,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let ids = if count == 0 || ids.is_null() { Vec::new() } else { std::slice::from_raw_parts(ids, count).to_vec() };
        let result = MultiPasteOptions::new(with_html, move_to_top, opt_string(separator), plain_text, opt_string(layout).as_deref(), keep_in_history)
            .and_then(|options| manager.paste_items(&ids, &options));
        finish(result, error, error_len, |used| {
            let mut boxed = used.into_boxed_slice();
            if let Some(len) = out_count.as_mut() {
                *len = boxed.len();
            }
            if let Some(slot) = out_ids.as_mut() {
                *slot = boxed.as_mut_ptr();
                std::mem::forget(boxed);
            }
        })
    })
}

/// The stored PNG of an image item; `*out` stays null when the file is missing.
#[no_mangle]
pub unsafe extern "C" fn jb_clipboard_get_image_data(
    ptr: *const JbClipboard,
    image_id: *const c_char,
    out: *mut *mut u8,
    out_len: *mut usize,
    error: *mut c_char,
    error_len: usize,
) -> bool {
    guard_error(false, error, error_len, || {
        let manager = manager_or_fail!(ptr, error, error_len);
        let Some(image_id) = str_arg(image_id) else {
            write_text("invalid argument", error, error_len);
            return false;
        };
        if let Some(slot) = out.as_mut() {
            *slot = std::ptr::null_mut();
        }
        if let Some(len) = out_len.as_mut() {
            *len = 0;
        }
        finish(manager.get_image_data(image_id), error, error_len, |data| {
            if let Some(bytes) = data {
                let mut boxed = bytes.into_boxed_slice();
                if let Some(len) = out_len.as_mut() {
                    *len = boxed.len();
                }
                if let Some(slot) = out.as_mut() {
                    *slot = boxed.as_mut_ptr();
                    std::mem::forget(boxed);
                }
            }
        })
    })
}
