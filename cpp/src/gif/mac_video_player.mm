#include "gif/video_player.h"
#include "gif/video_surface.h"
#include <algorithm>
#include <atomic>
#include <optional>
#include <utility>
#import <AVFoundation/AVFoundation.h>

namespace jietuba {
namespace {
constexpr qint64 TICKS = 10'000'000;
// Milliseconds.
constexpr int LOOK_INTERVAL = 10;
// How often it is looked for the first picture of a file that is ready otherwise.
constexpr int PICTURE_LOOKS = 100;
// A player that stands still so close to the end of the range has got there.
constexpr qint64 END_SLACK = TICKS / 20;

CMTime at(qint64 ticks) { return CMTimeMake(ticks, TICKS); }
qint64 ticks_of(CMTime time) { return CMTIME_IS_NUMERIC(time) ? CMTimeConvertScale(time, TICKS, kCMTimeRoundingMethod_Default).value : 0; }
}

struct VideoPlayer::Native {
    AVPlayer *player = [AVPlayer new];
    AVPlayerItem *item = nil;
    qint64 start = 0, end = 0;
    double rate = 1;
    // One seek at a time, so that each shows its picture; the newest one asked for meanwhile follows.
    std::optional<qint64> seeking, next_seek;
    // Set on any thread once the seek is done.
    std::shared_ptr<std::atomic_bool> arrived;
    // Standing at the end of the range.
    bool finished = false;
    int picture_looks = PICTURE_LOOKS;
};

VideoPlayer::VideoPlayer(QObject *parent, QStringList) : QObject(parent), open_timer_(this), look_timer_(this) {
    open_timer_.setSingleShot(true);
    connect(&open_timer_, &QTimer::timeout, this, [this] { fail("start_timeout", "The player did not answer"); });
    look_timer_.setTimerType(Qt::PreciseTimer);
    look_timer_.setInterval(LOOK_INTERVAL);
    connect(&look_timer_, &QTimer::timeout, this, &VideoPlayer::look);
}

VideoPlayer::~VideoPlayer() { let_go(); }

void VideoPlayer::open(const QString &path, VideoSurface *surface) {
    close();
    surface_ = surface;
    @autoreleasepool {
        native_ = std::make_unique<Native>();
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path.toNSString()] options:@{AVURLAssetPreferPreciseDurationAndTimingKey: @YES}];
        native_->item = [AVPlayerItem playerItemWithAsset:asset];
        // Its rate says whether it moves.
        native_->player.automaticallyWaitsToMinimizeStalling = NO;
        if (surface) surface->show_player((__bridge void *)native_->player);
        [native_->player replaceCurrentItemWithPlayerItem:native_->item];
    }
    open_timer_.start(OPEN_TIMEOUT);
    watch();
}

void VideoPlayer::let_go() {
    look_timer_.stop();
    const auto native = std::exchange(native_, nullptr);
    if (!native) return;
    @autoreleasepool {
        [native->player pause];
        [native->player replaceCurrentItemWithPlayerItem:nil];
    }
}

// An open file can be moved and deleted.
bool VideoPlayer::letting_go() const { return false; }

void VideoPlayer::play() {
    if (!is_open() || playing_) return;
    playing_ = true;
    if (native_->finished) seek(native_->start);
    // It starts where the seek ends.
    if (!native_->seeking) native_->player.rate = static_cast<float>(native_->rate);
    watch();
}

void VideoPlayer::pause() {
    if (!playing_) return;
    playing_ = false;
    [native_->player pause];
}

void VideoPlayer::seek(qint64 time) {
    if (!is_open()) return;
    native_->finished = false;
    native_->next_seek = std::clamp(time, native_->start, native_->end - 1);
    if (!native_->seeking) begin_seek();
    watch();
}

void VideoPlayer::begin_seek() {
    // It would throw; look() finds out why.
    if (native_->item.status != AVPlayerItemStatusReadyToPlay) return;
    @autoreleasepool {
        native_->seeking = std::exchange(native_->next_seek, std::nullopt);
        const auto arrived = std::make_shared<std::atomic_bool>(false);
        native_->arrived = arrived;
        [native_->player seekToTime:at(*native_->seeking)
                    toleranceBefore:kCMTimeZero
                     toleranceAfter:kCMTimeZero
                  completionHandler:^(BOOL) { *arrived = true; }];
    }
}

void VideoPlayer::set_range(qint64 start, qint64 end) {
    if (!is_open()) return;
    native_->start = std::clamp<qint64>(start, 0, duration_ - 1);
    native_->end = std::clamp(end, native_->start + 1, duration_);
    native_->item.forwardPlaybackEndTime = native_->end < duration_ ? at(native_->end) : kCMTimeInvalid;
}

void VideoPlayer::set_rate(double rate) {
    if (!native_) return;
    native_->rate = rate;
    // Another rate than 0 sets it going.
    if (native_->player.rate != 0) native_->player.rate = static_cast<float>(rate);
}

void VideoPlayer::set_muted(bool muted) {
    if (native_) native_->player.muted = muted;
}

void VideoPlayer::watch() {
    // Starting it again would put off the next look.
    if (!look_timer_.isActive()) look_timer_.start();
}

// Whoever hears of what is found may close this, so nothing follows that.
void VideoPlayer::look() {
    @autoreleasepool {
        if (native_->item.status == AVPlayerItemStatusFailed) {
            fail("playback", QString::fromNSString(native_->item.error.description ?: @"The video cannot be played"));
        } else if (!is_open()) {
            look_at_opening();
        } else if (!native_->seeking) {
            look_at_playing();
        } else if (*native_->arrived) {
            position_ = *std::exchange(native_->seeking, std::nullopt);
            if (native_->next_seek) begin_seek();
            emit frame_changed(position_);
        }
    }
}

void VideoPlayer::look_at_opening() {
    if (native_->item.status != AVPlayerItemStatusReadyToPlay || (surface_ && !surface_->has_picture() && native_->picture_looks-- > 0)) return;
    const CGSize size = native_->item.presentationSize;
    const qint64 duration = ticks_of(native_->item.duration);
    if (size.width < 1 || size.height < 1 || duration <= 0) return fail("playback", "The file has no video");
    open_timer_.stop();
    size_ = QSizeF(size.width, size.height).toSize();
    native_->end = duration_ = duration;
    for (AVPlayerItemTrack *track in native_->item.tracks) has_audio_ = has_audio_ || [track.assetTrack.mediaType isEqual:AVMediaTypeAudio];
    emit opened();
}

void VideoPlayer::look_at_playing() {
    const qint64 now = ticks_of(native_->player.currentTime), time = std::min(now, native_->end - 1);
    if (time > position_) {
        // It steps back a little when it starts.
        position_ = time;
        emit frame_changed(position_);
    } else if (!playing_) {
        look_timer_.stop();
    } else if (native_->player.rate != 0 && now < native_->end) {
        return;
    } else if (time < native_->end - END_SLACK) {
        // Not started yet, or it has stopped on the way.
        native_->player.rate = static_cast<float>(native_->rate);
    } else {
        // It goes on past an end that was moved behind it.
        [native_->player pause];
        playing_ = false;
        native_->finished = true;
        emit playback_finished();
    }
}
}
