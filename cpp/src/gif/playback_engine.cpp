#include "gif/playback_engine.h"
#include "core/logger.h"
#include "gif/gifrecorder.h"

namespace jietuba {
namespace {
constexpr int DECODER_POLL = 3;
}

PlaybackEngine::PlaybackEngine(QObject *parent) : QObject(parent), timer_(this) {
    timer_.setTimerType(Qt::PreciseTimer);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &PlaybackEngine::advance);
}

PlaybackEngine::~PlaybackEngine() { stop_decoder(); }

void PlaybackEngine::load(std::vector<FrameData> *frames, std::shared_ptr<gifrecorder::FrameStore> store) {
    stop_decoder();
    timer_.stop();
    frames_ = frames;
    store_ = std::move(store);
    current_ = 0;
    trim_start_ = 0;
    trim_end_ = std::max(0, frame_count() - 1);
    state_ = PlayState::IDLE;
}

void PlaybackEngine::set_display_size(int width, int height) {
    const bool changed = display_w_ != width || display_h_ != height;
    display_w_ = width;
    display_h_ = height;
    if (changed && state_ == PlayState::PLAYING) restart_decoder_from(current_);
}

void PlaybackEngine::play() {
    if (frame_count() == 0 || !store_) return;
    if (state_ == PlayState::PLAYING) return;
    state_ = PlayState::PLAYING;
    if (!decoder_) restart_decoder_from(current_);
    restart_clock();
}

void PlaybackEngine::pause() {
    timer_.stop();
    state_ = PlayState::PAUSED;
}

void PlaybackEngine::stop() {
    timer_.stop();
    stop_decoder();
    state_ = PlayState::IDLE;
}

void PlaybackEngine::cleanup(bool) {
    timer_.stop();
    stop_decoder();
    frames_ = nullptr;
    store_.reset();
    state_ = PlayState::IDLE;
    log_debug(T("PlaybackEngine cleanup 完成"), "PlaybackEngine");
}

void PlaybackEngine::seek(int index) {
    index = std::max(trim_start_, std::min(index, trim_end_));
    current_ = index;
    if (state_ == PlayState::PLAYING) {
        restart_decoder_from(index);
        restart_clock();
    } else {
        stop_decoder();
    }
    emit frame_changed(index);
}

void PlaybackEngine::set_speed(double speed) {
    speed = std::max(0.1, speed);
    if (speed_ == speed) return;
    speed_ = speed;
    if (state_ == PlayState::PLAYING) restart_clock();
}

void PlaybackEngine::set_trim(int start, int end) {
    trim_start_ = std::max(0, start);
    trim_end_ = std::min(frame_count() - 1, end);
    if (current_ < trim_start_) seek(trim_start_);
    else if (current_ > trim_end_) seek(trim_end_);
}

QImage PlaybackEngine::get_frame_image(int index, int display_width, int display_height) const {
    if (frame_count() == 0 || index >= frame_count()) return {};
    if (!store_) return {};
    QByteArray rgb;
    try {
        rgb = store_->get_frame_rgb(index, display_width, display_height);
    } catch (const std::exception &e) {
        log_error(T("get_frame_image 失败 idx={index}: {e}", {{"index", index}, {"e", QString::fromUtf8(e.what())}}), "PlaybackEngine");
        return {};
    }
    // copy() takes the pixels, so the buffer may go.
    return QImage(reinterpret_cast<const uchar *>(rgb.constData()), display_width, display_height, display_width * 3, QImage::Format_RGB888).copy();
}

void PlaybackEngine::restart_clock() {
    clock_.invalidate();
    timer_.start(0);
}

int PlaybackEngine::due_in(int index) const {
    return qRound(((*frames_)[static_cast<size_t>(index)].elapsed_ms - clock_from_ms_) / speed_) - static_cast<int>(clock_.elapsed());
}

void PlaybackEngine::stop_decoder() {
    if (decoder_) {
        decoder_->stop();
        decoder_.reset();
    }
}

void PlaybackEngine::restart_decoder_from(int index) {
    stop_decoder();
    if (!store_ || frame_count() == 0) return;
    const int w = display_w_ ? display_w_ : frames_->front().width;
    const int h = display_h_ ? display_h_ : frames_->front().height;
    if (w <= 0 || h <= 0) return;
    // Each frame is its own JPEG, so decoding starts right at the target.
    decoder_ = store_->start_decoder(w, h, 6, index);
    decoder_w_ = w;
    decoder_h_ = h;
    current_ = index;
}

void PlaybackEngine::advance() {
    if (!decoder_) return;
    // When late, the frames whose successor is due as well are left out, so the speed holds.
    int wanted = current_;
    while (clock_.isValid() && wanted < trim_end_ && due_in(wanted + 1) <= 0) ++wanted;
    const auto result = decoder_->newest_frame(wanted);
    if (!result) {
        // The decoder may be momentarily empty, or done.
        if (decoder_->is_finished()) {
            stop_decoder();
            timer_.stop();
            state_ = PlayState::IDLE;
            emit playback_finished();
        } else {
            timer_.start(DECODER_POLL);
        }
        return;
    }
    current_ = result->second;
    if (!clock_.isValid()) {
        clock_.start();
        clock_from_ms_ = (*frames_)[static_cast<size_t>(current_)].elapsed_ms;
    }
    const auto &rgb_data = result->first;
    // The display size may change while paused without restarting the decoder, so frames keep the size it was started with.
    const int w = decoder_w_, h = decoder_h_;
    if (rgb_data.size() == static_cast<qsizetype>(w) * h * 3) {
        const auto image = QImage(reinterpret_cast<const uchar *>(rgb_data.constData()), w, h, w * 3, QImage::Format_RGB888).copy();
        emit frame_ready(image, current_);
    } else {
        log_warning(T("播放帧大小不符 {w}x{h}: {len} 字节", {{"w", w}, {"h", h}, {"len", static_cast<qlonglong>(rgb_data.size())}}), "PlaybackEngine");
    }
    emit frame_changed(current_);
    // A receiver may have paused or closed the playback; the decoder has handed this frame out, so playing on needs a new one.
    if (state_ != PlayState::PLAYING) {
        stop_decoder();
        return;
    }
    const int next = current_ + 1;
    if (next > trim_end_) {
        stop_decoder();
        timer_.stop();
        state_ = PlayState::IDLE;
        emit playback_finished();
        return;
    }
    current_ = next;
    timer_.start(std::max(0, due_in(next)));
}
}
