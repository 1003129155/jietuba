#include "gif/click_effects.h"
#include "gif/cursor_overlay.h"
#include <algorithm>

namespace jietuba {
namespace {
// Milliseconds a picture of the burst lasts, and a wheel turn's arrows.
constexpr int BURST_MS = 40;
constexpr int ARROWS_MS = 150;
// Images: the left button's burst, the right button's, then the arrows.
constexpr int ARROWS_UP = 2 * BURST_FRAMES;

QImage to_image(const gifrecorder::Sprite &sprite) {
    return QImage(reinterpret_cast<const uchar *>(sprite.data.constData()), sprite.w, sprite.h, sprite.w * 4, QImage::Format_RGBA8888_Premultiplied).copy();
}

// Ends whatever still runs at time.
void cut_at(std::vector<PictureMark> &marks, qint64 time) {
    while (!marks.empty() && marks.back().start >= time) marks.pop_back();
    if (!marks.empty()) marks.back().end = std::min(marks.back().end, time);
}
}

PictureMarks click_effects(const std::vector<CursorSample> &samples, double density) {
    PictureMarks effects;
    const auto pixels = [density](int length) { return qRound(length * density); };
    const int dot = pixels(CursorOverlay::DOT_R), size = pixels(CursorOverlay::CURSOR_SIZE), gap = pixels(10);
    const auto sprites = rasterize_cursor_sprites(density);
    for (const auto *burst : {sprites.burst_left, sprites.burst_right})
        for (int i = 0; i < BURST_FRAMES; ++i) effects.images.push_back(to_image(burst[i]));
    effects.images.push_back(to_image(sprites.scroll_up));
    effects.images.push_back(to_image(sprites.scroll_down));
    const auto &images = effects.images;

    // Times in milliseconds until the end.
    std::vector<PictureMark> bursts, arrows;
    int held = 0;
    qint64 pressed_at = 0;
    for (const auto &[time, cursor] : samples) {
        const QPoint at(pixels(cursor.x), pixels(cursor.y));
        const int press = cursor.visible ? cursor.press : 0;
        if (press) {
            const bool begins = !held;
            if (begins) {
                held = press;
                pressed_at = time;
            }
            const int image = (held - 1) * BURST_FRAMES;
            const QPoint corner = at + QPoint(dot, dot) - QPoint(images[image].width() / 2, images[image].height() / 2);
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
            const QPoint corner = at + QPoint(size + gap, size / 2 - images[image].height() / 2);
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
}
