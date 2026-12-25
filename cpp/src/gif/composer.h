#pragma once
#include "gif/gifrecorder.h"
#include <QFrame>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QThread>
#include <atomic>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

// Composes a GIF or an animated WebP with a progress overlay. FrameStore::export_animation decodes, scales,
// overlays the cursor and encodes in parallel natively, reporting progress by callback.
namespace jietuba {
class WaitBar;
constexpr int DEFAULT_GIF_WIDTH = 0;

// A file path, the file's bytes, or nothing (cancelled or failed).
using ComposeResult = std::variant<std::monostate, QString, QByteArray>;

struct ComposeOptions {
    gifrecorder::AnimationFormat format = gifrecorder::AnimationFormat::Gif;
    std::optional<QString> path;
    std::shared_ptr<gifrecorder::FrameStore> store;
    int gif_width = DEFAULT_GIF_WIDTH;
    int frame_start = 0;
    int frame_end = 0;
    std::optional<gifrecorder::CursorSprites> cursor_sprites;
    std::optional<std::vector<std::optional<gifrecorder::CursorInfo>>> cursor_infos;
    // Over the frames, in the recording's own time.
    PictureMarks pictures;
    double speed_multiplier = 1.0;
};

class ComposeWorker : public QObject {
    Q_OBJECT
public:
    explicit ComposeWorker(ComposeOptions options);
    void cancel();
    void run();
signals:
    void progress(int done, int total);
    // (ok, result); result "gifrecorder_not_found" when export is impossible.
    void finished(bool ok, const jietuba::ComposeResult &result, bool unavailable);
private:
    ComposeResult compose();
    bool do_compose(const QString &out_path);
    ComposeOptions options_;
    std::atomic_bool cancel_ = false;
};

// A top-level progress bar that deletes itself after the worker has stopped.
class ComposerProgressDialog : public QFrame {
    Q_OBJECT
public:
    explicit ComposerProgressDialog(QWidget *parent = nullptr);
    void start(ComposeOptions options, QPoint center);
    // composed() follows, with nothing unless the file is already there.
    void cancel();
    // Whether a composition thread is running (blocks updates).
    bool exporting() const { return thread_ && thread_->isRunning(); }
signals:
    void composed(const jietuba::ComposeResult &result);
private:
    void on_finished(bool ok, const ComposeResult &result, bool unavailable);
    WaitBar *bar_;
    QPointer<QThread> thread_;
    // Lives on that thread and goes with it.
    ComposeWorker *worker_ = nullptr;
};
}

Q_DECLARE_METATYPE(jietuba::ComposeResult)
