#include "gif/playback_engine.h"
#include "core/logger.h"
#include "gif/gifrecorder.h"

namespace jietuba {
namespace {
constexpr int DECODER_POLL = 3;

QImage picture(const QByteArray &rgb, int w, int h) {
    if (rgb.size() != static_cast<qsizetype>(w) * h * 3) {
        log_warning(T("播放帧大小不符 {w}x{h}: {len} 字节", {{"w", w}, {"h", h}, {"len", static_cast<qlonglong>(rgb.size())}}), "PlaybackEngine");
        return {};
    }
    // copy() takes the pixels, so the buffer may go.
    return QImage(reinterpret_cast<const uchar *>(rgb.constData()), w, h, w * 3, QImage::Format_RGB888).copy();
}
}

PlaybackEngine::PlaybackEngine(QObject *parent) : QObject(parent), timer_(this) {
    timer_.setTimerType(Qt::PreciseTimer);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &PlaybackEngine::advance);
}

PlaybackEngine::~PlaybackEngine() = default;

void PlaybackEngine::load(std::shared_ptr<gifrecorder::FrameStore> store) {
    stop_decoder();
    timer_.stop();
    store_ = std::move(store);
    times_ = store_->frame_timestamps();
    current_ = 0;
    trim_start_ = 0;
    trim_end_ = std::max(0, frame_count() - 1);
    state_ = PlayState::IDLE;
}

void PlaybackEngine::set_display_size(int width, int height) {
    const bool changed = display_w_ != width || display_h_ != height;
    display_w_ = width;
    display_h_ = height;
    if (changed && state_ == PlayState::PLAYING) decode_from(current_);
}

void PlaybackEngine::play() {
    if (frame_count() == 0 || state_ == PlayState::PLAYING) return;
    state_ = PlayState::PLAYING;
    if (!decoder_ || starting_) decode_from(current_);
    else restart_clock();
}

void PlaybackEngine::pause() {
    // The frame being waited for is still shown.
    if (!starting_) timer_.stop();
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
    times_.clear();
    store_.reset();
    state_ = PlayState::IDLE;
    log_debug(T("PlaybackEngine cleanup 完成"), "PlaybackEngine");
}

void PlaybackEngine::seek(int index) {
    index = std::max(trim_start_, std::min(index, trim_end_));
    current_ = index;
    decode_from(index);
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
    try {
        return picture(store_->get_frame_rgb(index, display_width, display_height), display_width, display_height);
    } catch (const std::exception &e) {
        log_error(T("get_frame_image 失败 idx={index}: {e}", {{"index", index}, {"e", QString::fromUtf8(e.what())}}), "PlaybackEngine");
        return {};
    }
}

void PlaybackEngine::restart_clock() {
    clock_.invalidate();
    timer_.start(0);
}

int PlaybackEngine::due_in(int index) const {
    return qRound((times_[static_cast<size_t>(index)] - clock_from_ms_) / speed_) - static_cast<int>(clock_.elapsed());
}

void PlaybackEngine::stop_decoder() {
    decoder_.reset();
    starting_ = false;
    next_start_ = -1;
}

void PlaybackEngine::decode_from(int index) {
    if (starting_) next_start_ = index;
    else start_decoder(index);
}

void PlaybackEngine::start_decoder(int index) {
    stop_decoder();
    if (frame_count() == 0) return;
    decoder_start_ = index;
    decoder_w_ = display_w_ ? display_w_ : store_->width();
    decoder_h_ = display_h_ ? display_h_ : store_->height();
    // Each frame is its own JPEG, so decoding starts right at the target.
    if (state_ == PlayState::PLAYING) decoder_ = store_->start_decoder(decoder_w_, decoder_h_, 6, index);
    else decoder_ = store_->start_decoder(decoder_w_, decoder_h_, 1, index, index + 1);
    starting_ = true;
    restart_clock();
}

void PlaybackEngine::advance() {
    if (!decoder_) return;
    // Until the clock runs, whatever comes next is shown.
    int wanted = clock_.isValid() ? current_ : decoder_start_ + decoder_->fetched_count();
    // When late, the frames whose successor is due as well are left out, so the speed holds.
    while (clock_.isValid() && wanted < trim_end_ && due_in(wanted + 1) <= 0) ++wanted;
    const auto result = decoder_->newest_frame(wanted);
    if (!result && !decoder_->is_finished()) {
        timer_.start(DECODER_POLL);
        return;
    }
    // The display size may change while paused without restarting the decoder, so frames keep the size it was started with.
    const QImage image = result ? picture(result->first, decoder_w_, decoder_h_) : QImage();
    if (next_start_ >= 0) {
        // Dragged on since: a glimpse on the way.
        start_decoder(next_start_);
        if (!image.isNull()) emit frame_ready(image, result->second);
        return;
    }
    starting_ = false;
    if (!result) {
        // The end, or nothing that can be read.
        stop_decoder();
        if (state_ != PlayState::PLAYING) return;
        state_ = PlayState::IDLE;
        emit playback_finished();
        return;
    }
    current_ = result->second;
    if (!clock_.isValid()) {
        clock_.start();
        clock_from_ms_ = times_[static_cast<size_t>(current_)];
    }
    if (!image.isNull()) emit frame_ready(image, current_);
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
