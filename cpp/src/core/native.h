#pragma once
// C ABI of native/ (the reference Rust libraries); see native/src for the contracts.
#include <cstddef>
#include <cstdint>

extern "C" {
// A panic returns the export's failure value; its report goes here (null: stderr).
void jb_set_panic_handler(void (*handler)(const char *report));

// PP-OCR. ONNX Runtime is loaded at run time from the PP-OCR pack (jb_ppocr_init_runtime).
struct JbPpocr;
// Where one character sits along the line's reading direction, the line's length being 1.
struct JbOcrChar {
    float start, center, end;
};
// Four corners from top-left clockwise. Reading runs from the top-right corner down when
// vertical, else from the top-left corner right; chars has one entry per character of
// text (Unicode scalar), or none.
struct JbOcrLine {
    double points[8];
    char *text;
    double score;
    bool vertical;
    JbOcrChar *chars;
    size_t char_count;
};
bool jb_ppocr_init_runtime(const char *dll_path, char *error, size_t error_len);
// 初始化运行库后串行复用同一个句柄。RGB888 行尾允许对齐填充。
// cancelled 可为空；在预处理和每次推理之间检查，取消时返回 false 并清空 output。
void *jb_formula_open(const char *dir, char *error, size_t error_len);
bool jb_formula_recognize(void *handle, const uint8_t *rgb, int32_t width, int32_t height, int32_t stride,
                          bool (*cancelled)(const void *context), const void *context, char *output, size_t output_len, char *error, size_t error_len);
void jb_formula_close(void *handle);
// dict_path may be null: the dictionary then comes from the rec model's metadata.
JbPpocr *jb_ppocr_open(const char *det_path, const char *rec_path, const char *dict_path, char *error, size_t error_len);
void jb_ppocr_free(JbPpocr *engine);
void jb_ppocr_close(const JbPpocr *engine);
// cancelled may be null; it is asked with context before each detection tile and each line, and
// once it returns true recognition stops and succeeds with no lines.
bool jb_ppocr_recognize(const JbPpocr *engine, const uint8_t *data, size_t len, size_t w, size_t h, size_t stride, bool (*cancelled)(const void *context),
                        const void *context, JbOcrLine **lines, size_t *count, char *error, size_t error_len);
void jb_ppocr_lines_free(JbOcrLine *lines, size_t count);
// PP-OCR models in a models/ folder (ppocr_rust::models). Lists and models are JSON strings
// freed with jb_ppocr_text_free; a null return means none, or failure with error set.
void jb_ppocr_text_free(char *text);
char *jb_ppocr_models_catalog();
bool jb_ppocr_formula_installed(const char *root);
char *jb_ppocr_models_discover(const char *root);
char *jb_ppocr_models_resolve(const char *root, const char *id);
char *jb_ppocr_models_auto_choice(const char *root);
char *jb_ppocr_models_import(const char *root, const char *name, const char *det_path, const char *rec_path, const char *dict_path, char *error,
                             size_t error_len);
char *jb_ppocr_models_finish_download(const char *root, const char *catalog_id, char *error, size_t error_len);
bool jb_ppocr_models_finish_runtime_download(const char *root, char *error, size_t error_len);
bool jb_ppocr_models_remove(const char *root, const char *id, char *error, size_t error_len);
void jb_ppocr_models_clean_staging(const char *root);

// smart_erase: fills the masked pixels of a rectangle from their surroundings. Pixels are BGRA
// when bgra, else RGBA; mask and out cover the rectangle, packed. Returns the solver (0 unchanged,
// 1 surface, 2 periodic, 3 membrane, 4 patches), -1 cancelled, -2 invalid, -3 nothing to sample.
int32_t jb_smart_erase(const uint8_t *pixels, size_t len, uint32_t width, uint32_t height, size_t stride, bool bgra, uint32_t hole_x, uint32_t hole_y,
                       uint32_t hole_width, uint32_t hole_height, const uint8_t *mask, bool (*cancelled)(const void *context), const void *context,
                       uint8_t *out, size_t out_len);

// longstitch's incremental StitchSession.
struct JbStitchSession;
struct JbPushResult {
    size_t head_cut;
    size_t head_rows;
    size_t keep;
    size_t skip;
    size_t height;
    size_t top;
};
JbStitchSession *jb_stitch_session_new(uint32_t width, uint32_t height, uint32_t ignore_right_pixels, uint32_t ignore_top_pixels, float min_overlap_ratio,
                                       char *error, size_t error_len);
void jb_stitch_session_free(JbStitchSession *session);
uint32_t jb_stitch_session_width(const JbStitchSession *session);
size_t jb_stitch_session_height(const JbStitchSession *session);
// 0 down, 1 up, -1 none.
int32_t jb_stitch_session_last_move(const JbStitchSession *session);
// heading: 0 down, 1 up, -1 unknown. Returns 1 pushed, 0 no overlap, -1 error.
int32_t jb_stitch_session_push(JbStitchSession *session, const uint8_t *bgra, size_t len, int32_t heading, float ignore_img1_top_ratio,
                               float ignore_img1_bottom_ratio, bool debug, JbPushResult *result, char *error, size_t error_len);
size_t jb_stitch_session_crop_top(JbStitchSession *session);
size_t jb_stitch_session_crop_bottom(JbStitchSession *session);
size_t jb_stitch_session_byte_len(const JbStitchSession *session);
bool jb_stitch_session_export(const JbStitchSession *session, uint8_t *out, size_t len);
void jb_stitch_session_close(JbStitchSession *session);

// hdrcapture: DXGI desktop duplication with tone mapping to sRGB BGRA8. A capture is
// used only on the thread that created it.
struct JbHdrCapture;
struct JbHdrMonitor {
    size_t index;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    bool is_virtual_desktop;
    bool hdr_enabled;
    bool hdr_supported;
};
struct JbHdrFrameInfo {
    size_t index;
    bool has_peak;
    float tone_map_peak;
};
struct JbHdrFrame {
    uint8_t *bgra;
    size_t len;
    uint32_t width;
    uint32_t height;
    JbHdrFrameInfo *infos;
    size_t info_count;
};
// Error classes returned by the grab functions (0 is success).
enum JbHdrError : int32_t {
    JB_HDR_OK = 0,
    JB_HDR_CAPTURE_ERROR = 1,
    JB_HDR_INITIAL_FRAME_TIMEOUT = 2,
    JB_HDR_ACCESS_LOST = 3,
    JB_HDR_DIMENSIONS_CHANGED = 4,
    JB_HDR_INVALID_MONITOR_INDEX = 5,
};
JbHdrCapture *jb_hdr_capture_new(uint32_t timeout_ms, char *error, size_t error_len, int32_t *error_kind);
void jb_hdr_capture_free(JbHdrCapture *capture);
uint32_t jb_hdr_capture_timeout_ms(const JbHdrCapture *capture);
size_t jb_hdr_capture_monitors(const JbHdrCapture *capture, JbHdrMonitor *out, size_t capacity);
// timeout_ms below zero uses the capture's default.
int32_t jb_hdr_capture_grab(JbHdrCapture *capture, size_t monitor_index, int64_t timeout_ms, bool adaptive, JbHdrFrame *out, char *error, size_t error_len);
int32_t jb_hdr_capture_grab_region(JbHdrCapture *capture, int32_t x, int32_t y, uint32_t width, uint32_t height, int64_t timeout_ms, bool adaptive,
                                   JbHdrFrame *out, char *error, size_t error_len);
void jb_hdr_frame_free(JbHdrFrame *frame);
bool jb_hdr_displays(JbHdrMonitor *out, size_t capacity, size_t *count, char *error, size_t error_len);

// gifrecorder: JPEG frame store, background playback decoder and capture session.
struct JbFrameStore;
struct JbFrameDecoder;
struct JbRecordSession;
struct JbSprite {
    const uint8_t *data;
    size_t len;
    uint32_t w;
    uint32_t h;
};
struct JbCursorSprites {
    JbSprite cursor;
    JbSprite burst_left[3];
    JbSprite burst_right[3];
    JbSprite scroll_up;
    JbSprite scroll_down;
};
struct JbCursorInfo {
    bool present;
    int32_t x;
    int32_t y;
    uint8_t press;
    int8_t scroll;
    uint8_t burst_frame;
    uint8_t burst_side;
};
typedef bool (*JbProgressCallback)(size_t current, size_t total, void *user);
void jb_gif_bytes_free(uint8_t *ptr, size_t len);
JbFrameStore *jb_frame_store_new(uint32_t width, uint32_t height, uint32_t fps, int32_t jpeg_quality);
// For tests: keeps memory bytes in memory, lets max_backlog wait for the disk and leaves keep_free free on it. Each access
// to the temporary file asks before(writing) first, which may hold it up, or fail it by returning false.
JbFrameStore *jb_frame_store_new_for_test(uint32_t width, uint32_t height, uint32_t fps, uint64_t memory, uint64_t max_backlog, uint64_t keep_free, bool (*before)(bool writing));
void jb_frame_store_free(JbFrameStore *store);
uint32_t jb_frame_store_width(const JbFrameStore *store);
uint32_t jb_frame_store_height(const JbFrameStore *store);
uint32_t jb_frame_store_fps(const JbFrameStore *store);
size_t jb_frame_store_frame_count(const JbFrameStore *store);
uint32_t jb_frame_store_total_duration_ms(const JbFrameStore *store);
// Why recording has to stop, what is recorded being safe: 0 no reason, 1 the disk is full, 2 the temporary file
// cannot be written, 3 the disk is too slow. detail is for the log.
int32_t jb_frame_store_trouble(const JbFrameStore *store, char *detail, size_t detail_len);
size_t jb_frame_store_frame_timestamps(const JbFrameStore *store, uint32_t *out, size_t capacity);
bool jb_frame_store_get_elapsed_ms(const JbFrameStore *store, size_t index, uint32_t *out);
bool jb_frame_store_is_recording(const JbFrameStore *store);
bool jb_frame_store_is_paused(const JbFrameStore *store);
bool jb_frame_store_set_state(const JbFrameStore *store, uint8_t state);
uint8_t jb_frame_store_state(const JbFrameStore *store);
int32_t jb_frame_store_push_bgra(const JbFrameStore *store, const uint8_t *bgra, size_t len, uint32_t elapsed_ms, char *error, size_t error_len);
int32_t jb_frame_store_push_rgb(const JbFrameStore *store, const uint8_t *rgb, size_t len, uint32_t elapsed_ms, char *error, size_t error_len);
bool jb_frame_store_get_frame_rgb(const JbFrameStore *store, size_t index, uint32_t display_w, uint32_t display_h, uint8_t **out, size_t *out_len, char *error,
                                  size_t error_len);
// For the frames from start_frame up to end_frame. Stopping or freeing it does not wait for its threads.
JbFrameDecoder *jb_frame_store_start_decoder(const JbFrameStore *store, uint32_t display_w, uint32_t display_h, size_t prefetch, size_t start_frame,
                                             size_t end_frame);
// images[image] with its top-left corner at x, y, over the frames recorded from start_ms up to end_ms.
struct JbAnimationMark {
    uint32_t start_ms, end_ms;
    uint32_t image;
    int32_t x, y;
};
typedef void (*JbByteSink)(void *sink, const uint8_t *data, size_t len);
// Compresses RGBA32 pixels into a WebP file and hands it to write(sink, ...); called from several threads at once.
typedef bool (*JbPictureEncoder)(const uint8_t *rgba, uint32_t width, uint32_t height, bool opaque, JbByteSink write, void *sink);
// A GIF, or an animated WebP when webp_encoder is given.
bool jb_frame_store_export_animation(const JbFrameStore *store, const char *path, JbPictureEncoder webp_encoder, uint32_t width, uint32_t height, uint16_t repeat,
                                     size_t frame_start, size_t frame_end, JbProgressCallback progress, void *progress_user, const JbCursorSprites *sprites,
                                     const JbCursorInfo *infos, size_t info_count, const JbSprite *images, size_t image_count, const JbAnimationMark *marks,
                                     size_t mark_count, float speed, char *error, size_t error_len);
void jb_frame_store_cancel_export(const JbFrameStore *store);
void jb_frame_decoder_free(JbFrameDecoder *decoder);
// 1 with a frame, 0 when all frames are taken (or none ready for try_), -1 once stopped.
int32_t jb_frame_decoder_next_frame(JbFrameDecoder *decoder, uint8_t **out, size_t *out_len, uint32_t *elapsed_ms);
int32_t jb_frame_decoder_try_next_frame(JbFrameDecoder *decoder, uint8_t **out, size_t *out_len, uint32_t *elapsed_ms);
int32_t jb_frame_decoder_newest_frame(JbFrameDecoder *decoder, size_t wanted, uint8_t **out, size_t *out_len, size_t *index);
size_t jb_frame_decoder_buffered_count(const JbFrameDecoder *decoder);
bool jb_frame_decoder_is_finished(const JbFrameDecoder *decoder);
size_t jb_frame_decoder_total_frames(const JbFrameDecoder *decoder);
size_t jb_frame_decoder_fetched_count(const JbFrameDecoder *decoder);
size_t jb_frame_decoder_skip(JbFrameDecoder *decoder, size_t n);
void jb_frame_decoder_stop(JbFrameDecoder *decoder);
#ifndef _WIN32
// Where recordings take their pictures from. Called on the recording thread: open returns null with the
// reason in error, and otherwise once the first picture is there; grab fills bgra tightly, or returns false
// to skip the frame. The functions stay callable until the program ends.
struct JbScreenSource {
    void *(*open)(int32_t left, int32_t top, int32_t width, int32_t height, uint32_t fps, char *error, size_t error_len);
    bool (*grab)(void *source, uint8_t *bgra, size_t len);
    void (*close)(void *source);
};
void jb_record_set_screen_source(JbScreenSource functions);
#endif
JbRecordSession *jb_record_session_new(const JbFrameStore *store, int32_t left, int32_t top, int32_t width, int32_t height, uint32_t fps, bool prefer_dxgi,
                                       char *error, size_t error_len);
JbRecordSession *jb_record_session_prepare(bool prefer_dxgi);
bool jb_record_session_begin(JbRecordSession *session, const JbFrameStore *store, int32_t left, int32_t top, int32_t width, int32_t height, uint32_t fps,
                             char *error, size_t error_len);
bool jb_record_session_pause(const JbRecordSession *session);
bool jb_record_session_resume(const JbRecordSession *session);
void jb_record_session_stop(JbRecordSession *session);
// 1 dxgi, 2 gdi, 0 before any frame.
int32_t jb_record_session_backend(const JbRecordSession *session);
uint32_t jb_record_session_elapsed_ms(const JbRecordSession *session);
void jb_record_session_diagnostics(const JbRecordSession *session, char *out, size_t out_len);
uint8_t jb_record_session_state(const JbRecordSession *session);
bool jb_record_session_is_stopped(const JbRecordSession *session);
void jb_record_session_free(JbRecordSession *session);
// Microphones: a null id means none, an empty one the system default; the name finds a device whose id has changed.
// jb_microphones returns [{"id", "name"}]; jb_microphone_probe opens one briefly, which is when Windows asks for permission.
char *jb_microphones(char *error, size_t error_len);
void jb_microphones_free(char *list);
bool jb_microphone_probe(const char *id, const char *name, char *code, size_t code_len, char *message, size_t message_len);
// video_recorder: MP4 recording with Media Foundation; run once, controls from any thread.
struct JbVideoRecorder;
typedef bool (*JbVideoEventCallback)(const char *name, const char *json, void *user);
JbVideoRecorder *jb_video_recorder_new(const char *output, int32_t left, int32_t top, uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrate,
                                       bool system_audio, float system_gain, const char *microphone, const char *microphone_name, float microphone_gain,
                                       bool hardware, bool cursor, bool prefer_dxgi);
void jb_video_recorder_free(JbVideoRecorder *recorder);
void jb_video_recorder_pause(const JbVideoRecorder *recorder);
void jb_video_recorder_resume(const JbVideoRecorder *recorder);
void jb_video_recorder_stop(const JbVideoRecorder *recorder);
void jb_video_recorder_cancel(const JbVideoRecorder *recorder);
bool jb_video_recorder_run(const JbVideoRecorder *recorder, JbVideoEventCallback callback, void *user, char *code, size_t code_len, char *message,
                           size_t message_len);
// video_recorder: playing an MP4 and exporting it again, on the thread that calls run; controls from
// any thread. Times are in 100 ns units of the recording. Events are described in native/src/playback.rs.
struct JbVideoPlayer;
JbVideoPlayer *jb_video_player_new();
void jb_video_player_free(JbVideoPlayer *player);
void jb_video_player_play(const JbVideoPlayer *player, bool playing);
void jb_video_player_seek(const JbVideoPlayer *player, int64_t time);
void jb_video_player_set_range(const JbVideoPlayer *player, int64_t start, int64_t end);
void jb_video_player_set_rate(const JbVideoPlayer *player, double rate);
void jb_video_player_set_muted(const JbVideoPlayer *player, bool muted);
void jb_video_player_close(const JbVideoPlayer *player);
bool jb_video_player_run(const JbVideoPlayer *player, const char *path, JbVideoEventCallback callback, void *user, char *code, size_t code_len,
                         char *message, size_t message_len);
// Tightly packed premultiplied RGBA.
struct JbVideoImage {
    uint32_t width, height;
    const uint8_t *rgba;
};
// images[image] with its top-left corner at (x, y) on the pictures from start up to end.
struct JbVideoMark {
    int64_t start, end;
    uint32_t image;
    int32_t x, y;
};
struct JbVideoExportTask {
    const char *source, *output;
    int64_t start, end;
    double rate;
    uint32_t fps, bitrate;
    bool audio, hardware;
    const JbVideoImage *images;
    size_t image_count;
    const JbVideoMark *marks;
    size_t mark_count;
};
struct JbVideoExport;
JbVideoExport *jb_video_export_new(const JbVideoExportTask *task);
void jb_video_export_free(JbVideoExport *task);
void jb_video_export_cancel(const JbVideoExport *task);
bool jb_video_export_run(const JbVideoExport *task, JbVideoEventCallback callback, void *user, char *code, size_t code_len, char *message,
                         size_t message_len);
// pyclipboard: history database, watcher thread and writing items back. Items and groups
// are JSON; returned text, bytes and id lists are freed by their _free function.
struct JbClipboard;
typedef void (*JbClipboardItemCallback)(const char *item_json, void *user);
typedef void (*JbClipboardFailureCallback)(bool disk_full, const char *message, void *user);
JbClipboard *jb_clipboard_open(const char *db_path, char *error, size_t error_len);
void jb_clipboard_free(JbClipboard *clipboard);
void jb_clipboard_text_free(char *text);
void jb_clipboard_bytes_free(uint8_t *data, size_t len);
void jb_clipboard_ids_free(int64_t *ids, size_t len);
uint64_t jb_clipboard_max_stitched_pixels();
bool jb_clipboard_group_accepts(int64_t group_type, const char *content_type, const char *sub_kind);
bool jb_clipboard_parse_color(const char *text, uint8_t *out_rgba);
const char *jb_clipboard_color_marker_format();
char *jb_clipboard_text_paths(const char *text);
char *jb_clipboard_filter_kinds();
bool jb_clipboard_set_text(const char *text, char *error, size_t error_len);
bool jb_clipboard_set_text_unrecorded(const char *text, char *error, size_t error_len);
char *jb_clipboard_db_path(const JbClipboard *clipboard);
char *jb_clipboard_images_dir(const JbClipboard *clipboard);
void jb_clipboard_set_history_limit(const JbClipboard *clipboard, int64_t limit);
int64_t jb_clipboard_history_limit(const JbClipboard *clipboard);
void jb_clipboard_set_record_private(const JbClipboard *clipboard, bool on);
#ifdef __APPLE__
// The sounds of a recording on one 48 kHz timeline; positions are its frames, with the pauses.
typedef struct JbSoundMixer JbSoundMixer;
// One lane for each volume; 1 leaves a sound as it is.
JbSoundMixer *jb_sound_mixer_new(const float *gains, size_t count);
void jb_sound_mixer_free(JbSoundMixer *mixer);
// Interleaved stereo. begin is where the device says it belongs, NaN when it does not say; arrived goes by its arrival.
// reopened: nothing ties it to what came before.
void jb_sound_mixer_place(JbSoundMixer *mixer, size_t lane, const float *pcm, size_t frames, double begin, double arrived, bool reopened);
void jb_sound_mixer_pause(JbSoundMixer *mixer, int64_t at);
void jb_sound_mixer_resume(JbSoundMixer *mixer, int64_t at);
// Whether the lane has all the sound a recording that ends at end needs.
bool jb_sound_mixer_complete(const JbSoundMixer *mixer, size_t lane, int64_t end);
// The next sound before until, up to JB_SOUND_CHUNK frames of interleaved stereo; start is its first frame without the
// pauses. Returns its frames, 0 when there is none left.
#define JB_SOUND_CHUNK 960
size_t jb_sound_mixer_next(JbSoundMixer *mixer, int64_t until, int16_t *pcm, int64_t *start);
// What happened to a lane's sound, as JSON fields for the log.
void jb_sound_mixer_counts(const JbSoundMixer *mixer, size_t lane, char *text, size_t text_len);
// A sound played faster or slower at its own pitch, as 48 kHz interleaved stereo.
typedef struct JbSoundTempo JbSoundTempo;
JbSoundTempo *jb_sound_tempo_new(double rate);
void jb_sound_tempo_free(JbSoundTempo *tempo);
// Both return the count frames that are ready, valid until the next call. After finish all of them together are as
// long as what was taken divided by the speed.
const int16_t *jb_sound_tempo_push(JbSoundTempo *tempo, const int16_t *pcm, size_t frames, size_t *count);
const int16_t *jb_sound_tempo_finish(JbSoundTempo *tempo, size_t *count);
#endif
#ifdef __APPLE__
bool jb_pasteboard_begin_turn();
void jb_pasteboard_end_turn();
#endif
bool jb_clipboard_start_monitor(const JbClipboard *clipboard, JbClipboardItemCallback callback, JbClipboardFailureCallback on_failure, void *user, char *error,
                                size_t error_len);
void jb_clipboard_stop_monitor(const JbClipboard *clipboard);
bool jb_clipboard_is_monitoring(const JbClipboard *clipboard);
bool jb_clipboard_pause_for_update(const JbClipboard *clipboard);
void jb_clipboard_resume_after_update(const JbClipboard *clipboard);
size_t jb_clipboard_pending_writes(const JbClipboard *clipboard);
bool jb_clipboard_get_history(const JbClipboard *clipboard, int64_t offset, int64_t limit, const char *search, const char *kind, const char *app,
                              const int64_t *start_time, const int64_t *end_time, bool ungrouped_only, char **out_json, char *error, size_t error_len);
bool jb_clipboard_source_apps(const JbClipboard *clipboard, char **out_json, char *error, size_t error_len);
bool jb_clipboard_get_count(const JbClipboard *clipboard, int64_t *out, char *error, size_t error_len);
bool jb_clipboard_get_item(const JbClipboard *clipboard, int64_t id, char **out_json, char *error, size_t error_len);
bool jb_clipboard_delete_item(const JbClipboard *clipboard, int64_t id, char *error, size_t error_len);
bool jb_clipboard_clear_history(const JbClipboard *clipboard, bool keep_grouped, char *error, size_t error_len);
bool jb_clipboard_clear_unpinned_ungrouped(const JbClipboard *clipboard, bool vacuum, char *error, size_t error_len);
bool jb_clipboard_single_file(const JbClipboard *clipboard);
bool jb_clipboard_set_single_file(const JbClipboard *clipboard, bool on, char *error, size_t error_len);
bool jb_clipboard_toggle_pin(const JbClipboard *clipboard, int64_t id, bool *out_pinned, char *error, size_t error_len);
bool jb_clipboard_add_item(const JbClipboard *clipboard, const char *content, const char *content_type, const char *title, int64_t *out_id, char *error,
                           size_t error_len);
bool jb_clipboard_update_item(const JbClipboard *clipboard, int64_t id, const char *content, const char *title, char *error, size_t error_len);
bool jb_clipboard_move_item_between(const JbClipboard *clipboard, int64_t id, const int64_t *before_id, const int64_t *after_id, char *error, size_t error_len);
bool jb_clipboard_create_group(const JbClipboard *clipboard, const char *name, const char *color, const char *icon, int64_t group_type,
                               const char *filter_rule, int64_t *out_id, char *error, size_t error_len);
bool jb_clipboard_get_groups(const JbClipboard *clipboard, char **out_json, char *error, size_t error_len);
bool jb_clipboard_group_contents(const JbClipboard *clipboard, int64_t id, char **out_json, char *error, size_t error_len);
bool jb_clipboard_delete_group(const JbClipboard *clipboard, int64_t id, const int64_t *move_to, bool at_top, char *error, size_t error_len);
bool jb_clipboard_rename_group(const JbClipboard *clipboard, int64_t id, const char *name, char *error, size_t error_len);
bool jb_clipboard_update_group(const JbClipboard *clipboard, int64_t id, const char *name, const char *color, const char *icon, int64_t group_type,
                               const char *filter_rule, char *error, size_t error_len);
bool jb_clipboard_move_items_to_group(const JbClipboard *clipboard, const int64_t *ids, size_t count, const int64_t *group_id, bool at_top, char *error, size_t error_len);
bool jb_clipboard_move_group_between(const JbClipboard *clipboard, int64_t id, const int64_t *before_id, const int64_t *after_id, char *error, size_t error_len);
bool jb_clipboard_get_by_group(const JbClipboard *clipboard, const int64_t *group_id, int64_t offset, int64_t limit, char **out_json, char *error,
                               size_t error_len);
bool jb_clipboard_get_group_items(const JbClipboard *clipboard, int64_t group_id, int64_t offset, int64_t limit, const char *search, const char *kind,
                                  const char *app, const int64_t *start_time, const int64_t *end_time, char **out_json, char *error, size_t error_len);
bool jb_clipboard_paste_item(const JbClipboard *clipboard, int64_t id, bool with_html, bool move_to_top, bool *out_ok, char *error, size_t error_len);
bool jb_clipboard_paste_as_files(const JbClipboard *clipboard, int64_t id, bool *out_ok, char *error, size_t error_len);
bool jb_clipboard_paste_items(const JbClipboard *clipboard, const int64_t *ids, size_t count, bool with_html, bool move_to_top, const char *separator,
                              bool plain_text, const char *layout, bool keep_in_history, int64_t **out_ids, size_t *out_count, char *error, size_t error_len);
bool jb_clipboard_get_image_data(const JbClipboard *clipboard, const char *image_id, uint8_t **out, size_t *out_len, char *error, size_t error_len);
}
