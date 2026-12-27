#include "gif/recording_session.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "gif/recording_settings.h"
#include <chrono>
#include <utility>

namespace jietuba {
RecordingSession::RecordingSession(RecordingBackend *gif, RecordingBackend *mp4, QObject *parent)
    : QObject(parent), settings_(new RecordingSettings(this)), gif_(gif), mp4_(mp4), backend_(settings_->is_mp4() ? mp4 : gif) {
    for (auto *backend : {gif_, mp4_}) {
        backend->setParent(this);
        connect(backend, &RecordingBackend::started, this, &RecordingSession::on_started);
        connect(backend, &RecordingBackend::progress, this, &RecordingSession::progress);
        connect(backend, &RecordingBackend::paused_changed, this, &RecordingSession::on_paused_changed);
        // It runs the same stop as the button.
        connect(backend, &RecordingBackend::limit_reached, this, &RecordingSession::stop);
        connect(backend, &RecordingBackend::finished, this, &RecordingSession::on_finished);
        connect(backend, &RecordingBackend::failed, this, &RecordingSession::on_failed);
    }
    connect(settings_, &RecordingSettings::format_changed, this, &RecordingSession::on_format_changed);
    countdown_timer_.setInterval(1000);
    connect(&countdown_timer_, &QTimer::timeout, this, &RecordingSession::advance_countdown);
    release_timer_.setInterval(25);
    connect(&release_timer_, &QTimer::timeout, this, &RecordingSession::check_capture);
    backend_->prepare();
}

void RecordingSession::set_phase(RecordingPhase phase) {
    status_.phase = phase;
    status_.switching = false;
    emit status_changed();
}

void RecordingSession::toggle() {
    switch (status_.phase) {
    case RecordingPhase::Idle:
        if (!status_.waiting) start();
        break;
    case RecordingPhase::Countdown:
        cancel();
        break;
    case RecordingPhase::Recording:
    case RecordingPhase::Paused:
        stop();
        break;
    default:
        break;
    }
}

void RecordingSession::start() {
    file_.clear();
    set_phase(RecordingPhase::Preparing);
    if (backend_->needs_file()) emit file_needed();
    else begin_countdown();
}

void RecordingSession::set_file(const QString &path) {
    if (status_.phase != RecordingPhase::Preparing || !file_.isEmpty()) return;
    file_ = path;
    if (!capture_release_.valid()) capture_release_ = gif_->release();
    wait_for_capture();
}

void RecordingSession::cancel() {
    const bool choosing = status_.phase == RecordingPhase::Preparing && file_.isEmpty();
    if (choosing || status_.phase == RecordingPhase::Countdown) enter_idle();
}

void RecordingSession::enter_idle() {
    countdown_timer_.stop();
    status_.waiting = false;
    status_.file.clear();
    file_.clear();
    set_phase(RecordingPhase::Idle);
    backend_->prepare();
}

void RecordingSession::on_format_changed() {
    auto *backend = settings_->is_mp4() ? mp4_ : gif_;
    if (backend == backend_) return;
    backend_ = backend;
    if (settings_->is_mp4()) {
        capture_release_ = gif_->release();
    } else if (capture_release_.valid()) {
        status_.waiting = true;
        emit status_changed();
        wait_for_capture();
    } else {
        gif_->prepare();
    }
}

void RecordingSession::wait_for_capture() {
    waited_.start();
    check_capture();
}

void RecordingSession::check_capture() {
    if (capture_release_.valid() && capture_release_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (!waited_.hasExpired(release_timeout)) {
            release_timer_.start();
            return;
        }
        release_timer_.stop();
        log_error("The capture session was not given back in time", "GIF");
        on_failed(i18n_tr("无法释放之前的录制会话，请稍后重试。", "RecordingSession"));
        return;
    }
    release_timer_.stop();
    try {
        if (const auto released = std::exchange(capture_release_, {}); released.valid()) released.get();
    } catch (const std::exception &error) {
        log_exception(error, T("释放 GIF 会话"));
        on_failed(i18n_tr("无法释放之前的录制会话，请稍后重试。", "RecordingSession"));
        return;
    }
    if (status_.phase == RecordingPhase::Preparing) begin_countdown();
    else enter_idle();
}

void RecordingSession::begin_countdown() {
    status_.countdown = settings_->start_delay();
    if (!status_.countdown) {
        launch();
        return;
    }
    countdown_timer_.start();
    set_phase(RecordingPhase::Countdown);
}

void RecordingSession::advance_countdown() {
    if (--status_.countdown > 0) {
        emit status_changed();
        return;
    }
    countdown_timer_.stop();
    set_phase(RecordingPhase::Preparing);
    launch();
}

void RecordingSession::launch() { backend_->start(area_, *settings_, file_); }

void RecordingSession::on_started() { set_phase(RecordingPhase::Recording); }

void RecordingSession::toggle_pause() {
    if ((status_.phase != RecordingPhase::Recording && status_.phase != RecordingPhase::Paused) || status_.switching) return;
    status_.switching = true;
    backend_->pause(status_.phase == RecordingPhase::Recording);
    // A backend that answers at once has cleared it.
    if (status_.switching) emit status_changed();
}

void RecordingSession::on_paused_changed(bool paused) { set_phase(paused ? RecordingPhase::Paused : RecordingPhase::Recording); }

void RecordingSession::stop() {
    if (status_.phase != RecordingPhase::Recording && status_.phase != RecordingPhase::Paused) return;
    set_phase(RecordingPhase::Stopping);
    backend_->stop();
}

void RecordingSession::on_finished() {
    if (closing_) {
        emit closed();
        return;
    }
    status_.file = file_;
    set_phase(RecordingPhase::Finished);
}

void RecordingSession::on_failed(const QString &message) {
    if (closing_) {
        emit closed();
        return;
    }
    enter_idle();
    emit failed(message);
}

void RecordingSession::reset() {
    if (status_.phase == RecordingPhase::Finished) enter_idle();
}

bool RecordingSession::close() {
    countdown_timer_.stop();
    release_timer_.stop();
    if (backend_->must_finish()) {
        closing_ = true;
        if (status_.phase != RecordingPhase::Stopping) {
            set_phase(RecordingPhase::Stopping);
            backend_->stop();
        }
        return false;
    }
    // A capture thread that is still stopping has nobody left to report to.
    for (auto *backend : {gif_, mp4_}) disconnect(backend, nullptr, this, nullptr);
    gif_->release();
    status_ = {};
    return true;
}
}
