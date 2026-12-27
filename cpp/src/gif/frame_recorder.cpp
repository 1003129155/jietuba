#include "gif/frame_recorder.h"
#include "capture/capture_service.h"
#include "core/logger.h"
#include "gif/gifrecorder.h"
#include <QThread>
#ifndef Q_OS_WIN
#include "gif/mac_recording.h"
#endif

namespace jietuba {
namespace {
// The native recording thread has exited: logs which capture path (DXGI / GDI) it used.
void session_stopped(const std::shared_ptr<gifrecorder::RecordSession> &session) {
    const auto backend = session->backend();
    log_info(T("录制截取路径: {backend}", {{"backend", backend.isEmpty() ? QString("None") : backend}}), "GIF");
    if (const QString reasons = session->diagnostics(); !reasons.isEmpty()) log_info("GIF recorder:\n" + reasons, "GIF");
}

template <class T>
std::shared_future<T> completed(T value) {
    std::promise<T> done;
    done.set_value(std::move(value));
    return done.get_future().share();
}

std::shared_future<void> completed_void() {
    std::promise<void> done;
    done.set_value();
    return done.get_future().share();
}
}

QString record_state_name(RecordState state) {
    switch (state) {
    case RecordState::IDLE: return "IDLE";
    case RecordState::RECORDING: return "RECORDING";
    case RecordState::PAUSED: return "PAUSED";
    case RecordState::STOPPED: return "STOPPED";
    }
    return {};
}

FrameRecorder::FrameRecorder(QObject *parent) : QObject(parent), timer_(this), cursor_tracker_(this), key_tracker_(this) {
    timer_.setTimerType(Qt::PreciseTimer);
    timer_.setInterval(CursorTracker::INTERVAL);
    connect(&timer_, &QTimer::timeout, this, &FrameRecorder::tick);
}

int FrameRecorder::total_duration_ms() const {
    if (store_) return store_->total_duration_ms();
    if (frames_.empty()) return 0;
    return frames_.back().elapsed_ms;
}

void FrameRecorder::set_fps(int fps) { fps_ = fps; }

void FrameRecorder::prepare() {
    if (prepared_) return;
#ifdef Q_OS_WIN
    const bool prefer_dxgi = uses_hdr_engine();
#else
    mac::provide_recording_frames();
    const bool prefer_dxgi = false;
#endif
    auto make = [prefer_dxgi] { return gifrecorder::RecordSession::prepare(prefer_dxgi); };
    if (prefer_dxgi && !hdr_lent_) {
        hdr_lent_ = true;
        auto promise = std::make_shared<std::promise<std::shared_ptr<gifrecorder::RecordSession>>>();
        prepared_ = promise->get_future().share();
        const auto lent = lend_hdr_session([promise, make] {
            try {
                promise->set_value(make());
            } catch (...) {
                promise->set_exception(std::current_exception());
            }
        });
        // The session thread has stopped (exit): prepare here instead of waiting forever.
        if (!lent.valid()) promise->set_value(make());
    } else {
        prepared_ = completed(make());
    }
}

std::shared_future<void> FrameRecorder::release() {
    timer_.stop();
    cursor_tracker_.stop();
    key_tracker_.stop();
    auto prepared = std::move(prepared_);
    prepared_.reset();
    auto session = std::move(session_);
    session_.reset();
    auto stop_threads = [prepared, session] {
        for (const auto &pending : {prepared, std::optional<std::shared_future<std::shared_ptr<gifrecorder::RecordSession>>>(completed(session))}) {
            try {
                const auto running = pending ? pending->get() : nullptr;
                if (running) running->stop();
            } catch (const std::exception &e) {
                log_exception(e, T("停止 Rust 截屏会话"));
            }
        }
    };
    if (hdr_lent_) {
        hdr_lent_ = false;
        const auto returned = return_hdr_session(stop_threads);
        if (returned.valid()) return returned;
    }
    stop_threads();
    return completed_void();
}

void FrameRecorder::start() {
    if (state_ != RecordState::IDLE && state_ != RecordState::STOPPED) return;
    frames_.clear();
    store_.reset();
    session_.reset();

    // Insets 1 px on every side so the selection border is not recorded.
    const int inset = 1;
    int w = rect_.width() - inset * 2;
    int h = rect_.height() - inset * 2;
    const int left = rect_.x() + inset;
    const int top = rect_.y() + inset;
    w = std::max(w, 2);
    h = std::max(h, 2);
    rec_width_ = w;
    rec_height_ = h;

    try {
        store_ = std::make_shared<gifrecorder::FrameStore>(w, h, fps_, 90);
        store_->set_state(gifrecorder::STATE_RECORDING);
    } catch (const std::exception &e) {
        log_error(T("FrameStore 创建失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
        store_.reset();
        return;
    }

    // Takes the prepared capture thread; without one it is prepared now and the first frame comes later.
    prepare();
    auto prepared = std::move(*prepared_);
    prepared_.reset();
    try {
        session_ = prepared.get();
        session_->begin(*store_, left, top, w, h, fps_);
    } catch (const std::exception &e) {
        log_error(T("RecordSession 启动失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
        if (session_) session_->stop();
        store_.reset();
        session_.reset();
        return;
    }

    reported_ms_ = 0;
    state_ = RecordState::RECORDING;
    timer_.start();
    cursor_tracker_.start(QRect(left, top, w, h));
    key_tracker_.start(wanted_keys_, [this] { return session_ ? session_->elapsed_ms() : 0; });
    emit state_changed(record_state_name(state_));
    log_info(T("录制开始: {w}x{h} @ {fps}fps", {{"w", w}, {"h", h}, {"fps", fps_}}), "GIF");
}

void FrameRecorder::pause() {
    if (state_ != RecordState::RECORDING) return;
    timer_.stop();
    key_tracker_.set_paused(true);
    if (session_) session_->pause();
    if (store_) store_->set_state(gifrecorder::STATE_PAUSED);
    state_ = RecordState::PAUSED;
    emit state_changed(record_state_name(state_));
}

void FrameRecorder::resume() {
    if (state_ != RecordState::PAUSED) return;
    if (session_) session_->resume();
    if (store_) store_->set_state(gifrecorder::STATE_RECORDING);
    state_ = RecordState::RECORDING;
    key_tracker_.set_paused(false);
    timer_.start();
    emit state_changed(record_state_name(state_));
}

std::vector<FrameData> &FrameRecorder::stop() {
    timer_.stop();
    stop_session();
    if (store_) store_->set_state(gifrecorder::STATE_STOPPED);
    sync_frames_from_store();
    state_ = RecordState::STOPPED;
    emit state_changed(record_state_name(state_));
    return frames_;
}

void FrameRecorder::stop_async() {
    if (state_ != RecordState::RECORDING && state_ != RecordState::PAUSED) {
        emit stop_finished();
        return;
    }
    timer_.stop();
    cursor_tracker_.stop();
    key_tracker_.stop();
    auto session = std::move(session_);
    session_.reset();
    // The worker holds its own references and never this recorder: the window may close and
    // delete it while the capture thread is still stopping. Frames are synced on the GUI thread.
    auto *thread = QThread::create([session, store = store_] {
        try {
            if (session) {
                try {
                    session->stop();
                } catch (const std::exception &e) {
                    log_error(T("RecordSession.stop 异常: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
                }
                session_stopped(session);
            }
            if (store) store->set_state(gifrecorder::STATE_STOPPED);
        } catch (const std::exception &e) {
            log_error(T("StopWorker 异常: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
        }
    });
    connect(thread, &QThread::finished, this, &FrameRecorder::on_stop_worker_done);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void FrameRecorder::on_stop_worker_done() {
    // Background stop finished, back on the GUI thread.
    try {
        sync_frames_from_store();
    } catch (const std::exception &e) {
        log_error(T("StopWorker 异常: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
    }
    state_ = RecordState::STOPPED;
    emit state_changed(record_state_name(state_));
    emit stop_finished();
}

void FrameRecorder::reset() {
    timer_.stop();
    stop_session();
    store_.reset();
    frames_.clear();
    state_ = RecordState::IDLE;
    emit state_changed(record_state_name(state_));
}

void FrameRecorder::stop_session() {
    cursor_tracker_.stop();
    key_tracker_.stop();
    if (session_) {
        try {
            session_->stop();
        } catch (const std::exception &e) {
            log_exception(e, T("停止 Rust 截屏会话"));
        }
        session_stopped(session_);
        session_.reset();
    }
}

void FrameRecorder::sync_frames_from_store() {
    if (!store_) return;
    frames_.clear();
    const auto timestamps = store_->frame_timestamps();
    const auto cursors = cursors_at(timestamps, cursor_tracker_.samples());
    for (size_t i = 0; i < timestamps.size(); ++i) frames_.push_back(FrameData{timestamps[i], rec_width_, rec_height_, {}, cursors[i]});
}

void FrameRecorder::load_for_test(std::shared_ptr<gifrecorder::FrameStore> store) {
    store_ = std::move(store);
    rec_width_ = store_->width();
    rec_height_ = store_->height();
    sync_frames_from_store();
}

void FrameRecorder::tick() {
    if (!session_) return;
    const int elapsed_ms = session_->elapsed_ms();
    cursor_tracker_.sample(elapsed_ms);
    // The time shown has whole seconds.
    if (elapsed_ms / 1000 != reported_ms_ / 1000) {
        reported_ms_ = elapsed_ms;
        emit progress(elapsed_ms / 1000.0);
    }
    if (QString reason; store_->trouble(&reason) != gifrecorder::StoreTrouble::None) {
        timer_.stop();
        log_warning(T("录制自动停止: {reason}", {{"reason", reason}}), "GIF");
        emit limit_reached();
    }
}
}
