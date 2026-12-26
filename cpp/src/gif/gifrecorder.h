#pragma once
#include "gif/marks.h"
#include <QByteArray>
#include <QString>
#include <climits>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct JbFrameStore;
struct JbFrameDecoder;
struct JbRecordSession;

// C++ handles over the native gifrecorder: what the reference imports as the
// gifrecorder extension module. Methods throw std::runtime_error where the
// reference's raise.
namespace jietuba::gifrecorder {
constexpr quint8 STATE_IDLE = 0;
constexpr quint8 STATE_RECORDING = 1;
constexpr quint8 STATE_PAUSED = 2;
constexpr quint8 STATE_STOPPED = 3;

class FrameDecoder;

enum class AnimationFormat { Gif, WebP };

// Why a recording has to stop: its frames no longer reach the temporary file, and memory only holds so many.
enum class StoreTrouble { None, DiskFull, WriteFailed, DiskTooSlow };

// One RGBA32 cursor sprite.
struct Sprite {
    QByteArray data;
    int w = 0;
    int h = 0;
};

struct CursorSprites {
    Sprite cursor;
    Sprite burst_left[3];
    Sprite burst_right[3];
    Sprite scroll_up;
    Sprite scroll_down;
};

// One frame's cursor in output coordinates: (x, y, press, scroll, burst_frame, burst_side).
struct CursorInfo {
    int x = 0, y = 0;
    int press = 0;
    int scroll = 0;
    int burst_frame = 0;
    int burst_side = 0;
};

// Frames stored as JPEG while recording, decoded on demand for playback and export. The first ones stay in
// memory, the rest go to a temporary file in the background.
class FrameStore {
public:
    FrameStore(int width, int height, int fps, int jpeg_quality = 95);
    explicit FrameStore(JbFrameStore *handle) : handle_(handle) {}
    ~FrameStore();
    FrameStore(const FrameStore &) = delete;
    FrameStore &operator=(const FrameStore &) = delete;
    int width() const;
    int height() const;
    int fps() const;
    int frame_count() const;
    int total_duration_ms() const;
    // What was recorded stays readable. detail receives the system's reason, for the log.
    StoreTrouble trouble(QString *detail = nullptr) const;
    std::vector<int> frame_timestamps() const;
    bool is_recording() const;
    bool is_paused() const;
    void set_state(quint8 state);
    quint8 state() const;
    // RGB24, display size 0 for the original.
    QByteArray get_frame_rgb(int index, int display_w = 0, int display_h = 0) const;
    // For the frames from start_frame up to end_frame, or to the last.
    std::unique_ptr<FrameDecoder> start_decoder(int display_w = 0, int display_h = 0, int prefetch = 4, int start_frame = 0, int end_frame = INT_MAX) const;
    // progress(current, total) returning false cancels; failures and cancellation throw. pictures go below the cursor.
    void export_animation(AnimationFormat format, const QString &path, int width = 0, int height = 0, int repeat = 0, int frame_start = 0, int frame_end = 0,
                          std::function<bool(size_t, size_t)> progress = {}, const CursorSprites *cursor_sprites = nullptr,
                          const std::vector<std::optional<CursorInfo>> *cursor_infos = nullptr, std::optional<double> speed = std::nullopt,
                          const PictureMarks &pictures = {}) const;
    void cancel_export() const;
    JbFrameStore *handle() const { return handle_; }
private:
    JbFrameStore *handle_;
};

// Decodes JPEG to RGB24 on threads of its own ahead of playback. Going away does not wait for them: they may be
// held up by the disk, and hold nothing but the store.
class FrameDecoder {
public:
    explicit FrameDecoder(JbFrameDecoder *handle) : handle_(handle) {}
    ~FrameDecoder();
    FrameDecoder(const FrameDecoder &) = delete;
    FrameDecoder &operator=(const FrameDecoder &) = delete;
    // Blocks for the next frame: (RGB24, elapsed_ms), nullopt when all are taken.
    std::optional<std::pair<QByteArray, int>> next_frame();
    std::optional<std::pair<QByteArray, int>> try_next_frame();
    // The newest decoded frame no later than this one with its index, dropping older ones, for a playback that is
    // late; nullopt when none is ready.
    std::optional<std::pair<QByteArray, int>> newest_frame(int wanted);
    int buffered_count() const;
    bool is_finished() const;
    int total_frames() const;
    int fetched_count() const;
    // Drops up to n frames without handing them out; returns how many.
    int skip(int n);
    void stop();
private:
    JbFrameDecoder *handle_;
    bool stopped_ = false;
};

// Screen capture on its own native thread (DXGI first, GDI fallback).
class RecordSession {
public:
    // Builds the DXGI session on the capture thread now; begin() starts capturing.
    static std::shared_ptr<RecordSession> prepare(bool prefer_dxgi = true);
    ~RecordSession();
    RecordSession(const RecordSession &) = delete;
    RecordSession &operator=(const RecordSession &) = delete;
    void begin(const FrameStore &store, int left, int top, int width, int height, int fps);
    void pause();
    void resume();
    // Waits for the capture thread to exit.
    void stop();
    // "dxgi" or "gdi"; empty before any frame. Kept after stopping.
    QString backend() const;
    // Recorded so far without pauses, on the clock that dates the frames; 0 once stopped.
    int elapsed_ms() const;
    // Why the capture path changed while recording, one reason a line; known once stopped.
    QString diagnostics() const;
    quint8 state() const;
    bool is_stopped() const;
private:
    explicit RecordSession(JbRecordSession *handle) : handle_(handle) {}
    JbRecordSession *handle_;
};
}
