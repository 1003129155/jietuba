#include "gif/click_effects.h"
#include "gif/cursor_overlay.h"
#include <QPainter>
#include <algorithm>

namespace jietuba {
namespace {
// Milliseconds a picture of the burst lasts, and a wheel turn's arrows.
constexpr int BURST_MS = 40;
constexpr int ARROWS_MS = 150;
constexpr qint64 TICKS_PER_MS = 10000;
// Images: the left button's burst, the right button's, then the arrows.
constexpr int ARROWS_UP = 2 * BURST_FRAMES;

QImage to_image(const gifrecorder::Sprite &sprite) {
    return QImage(reinterpret_cast<const uchar *>(sprite.data.constData()), sprite.w, sprite.h, sprite.w * 4, QImage::Format_RGBA8888_Premultiplied).copy();
}

// Ends whatever still runs at time.
void cut_at(std::vector<VideoMark> &marks, qint64 time) {
    while (!marks.empty() && marks.back().start >= time) marks.pop_back();
    if (!marks.empty()) marks.back().end = std::min(marks.back().end, time);
}
}

ClickEffects click_effects(const std::vector<CursorSample> &samples) {
    ClickEffects effects;
    const auto sprites = rasterize_cursor_sprites();
    for (const auto *burst : {sprites.burst_left, sprites.burst_right})
        for (int i = 0; i < BURST_FRAMES; ++i) effects.images.push_back(to_image(burst[i]));
    effects.images.push_back(to_image(sprites.scroll_up));
    effects.images.push_back(to_image(sprites.scroll_down));
    const auto &images = effects.images;

    // Times in milliseconds until the end.
    std::vector<VideoMark> bursts, arrows;
    int held = 0;
    qint64 pressed_at = 0;
    for (const auto &[time, cursor] : samples) {
        const QPoint at(cursor.x, cursor.y);
        const int press = cursor.visible ? cursor.press : 0;
        if (press) {
            const bool begins = !held;
            if (begins) {
                held = press;
                pressed_at = time;
            }
            const int image = (held - 1) * BURST_FRAMES;
            const QPoint corner = at + QPoint(CursorOverlay::DOT_R, CursorOverlay::DOT_R) - QPoint(images[image].width() / 2, images[image].height() / 2);
            if (!begins) bursts.back().end = time;
            else cut_at(bursts, time);
            if (begins || bursts.back().position != corner) bursts.push_back({time, 0, image, corner});
            bursts.back().end = time + CursorTracker::INTERVAL;
        } else if (held) {
            auto last = bursts.back();
            qint64 end = std::max<qint64>(time, pressed_at + BURST_MS);
            bursts.back().end = end;
            for (int frame = 1; frame < BURST_FRAMES; ++frame, end += BURST_MS) bursts.push_back({end, end + BURST_MS, last.image + frame, last.position});
            held = 0;
        }
        if (cursor.scroll && cursor.visible) {
            const int image = cursor.scroll > 0 ? ARROWS_UP : ARROWS_UP + 1;
            const QPoint corner = at + QPoint(CursorOverlay::CURSOR_SIZE + 10, CursorOverlay::CURSOR_SIZE / 2 - images[image].height() / 2);
            cut_at(arrows, time);
            arrows.push_back({time, time + ARROWS_MS, image, corner});
        }
    }

    auto &marks = effects.marks;
    marks = std::move(bursts);
    marks.insert(marks.end(), arrows.begin(), arrows.end());
    std::stable_sort(marks.begin(), marks.end(), [](const auto &a, const auto &b) { return a.start < b.start; });
    for (auto &mark : marks) {
        mark.start *= TICKS_PER_MS;
        mark.end *= TICKS_PER_MS;
    }
    return effects;
}

ClickOverlay::ClickOverlay(ClickEffects effects) : effects_(std::move(effects)) { make_see_through_layer(*this); }

void ClickOverlay::set_time(qint64 time) {
    time_ = time;
    refresh();
}

void ClickOverlay::set_shown(bool shown) {
    shown_ = shown;
    refresh();
}

void ClickOverlay::refresh() {
    std::vector<VideoMark> current;
    if (shown_) {
        for (const auto &mark : effects_.marks) {
            if (mark.start > time_) break;
            if (time_ < mark.end) current.push_back(mark);
        }
    }
    const auto same = [](const VideoMark &a, const VideoMark &b) { return a.image == b.image && a.position == b.position; };
    if (std::equal(current.begin(), current.end(), current_.begin(), current_.end(), same)) return;
    current_ = std::move(current);
    update();
}

void ClickOverlay::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    for (const auto &mark : current_) painter.drawImage(mark.position, effects_.images[static_cast<size_t>(mark.image)]);
}
}
