#include "gif/key_effects.h"
#include "core/ui_theme.h"
#include <QFontMetrics>
#include <QHash>
#include <QPainter>
#include <algorithm>
#include <limits>

namespace jietuba {
namespace {
constexpr int FADE_STEPS = 4;
// Of the plates before the newest.
constexpr double OLDER_OPACITY = 0.5;
// A plate's height as a share of the picture's shorter side, within limits in pixels of the screen.
constexpr double HEIGHT_SHARE = 0.065;
constexpr int MIN_HEIGHT = 30, MAX_HEIGHT = 72;

// Whole characters, not halves of one.
qsizetype first_character_size(const QString &text) { return text.size() > 1 && text[0].isHighSurrogate() ? 2 : 1; }
qsizetype last_character_size(const QString &text) { return text.size() > 1 && text.back().isLowSurrogate() ? 2 : 1; }

void type(QString &text, const QString &more) {
    text += more;
    while (text.toUcs4().size() > MAX_TYPED_CHARACTERS) text.remove(0, first_character_size(text));
}

void add_stroke(std::vector<KeyPlate> &plates, const KeyStroke &stroke) {
    // Modifiers held first become part of the shortcut.
    if (!plates.empty() && plates.back().only_modifiers) {
        const auto &held = plates.back().caps;
        if (std::all_of(held.begin(), held.end(), [&stroke](const QString &cap) { return stroke.caps.contains(cap); })) plates.pop_back();
    }
    KeyPlate *newest = plates.empty() ? nullptr : &plates.back();
    KeyPlate plate{stroke.caps, stroke.text, 1, stroke.only_modifiers};
    if (newest && !newest->text.isEmpty()) {
        if (!stroke.text.isEmpty()) {
            type(newest->text, stroke.text);
            return;
        }
        if (stroke.deletes) {
            newest->text.chop(last_character_size(newest->text));
            if (newest->text.isEmpty()) plates.pop_back();
            return;
        }
    } else if (stroke.text == " ") {
        // By itself it is a key, such as the one that plays and pauses.
        plate.caps = {key_label(' ')};
        plate.text.clear();
    }
    if (newest && !plate.caps.isEmpty() && newest->caps == plate.caps) {
        if (!stroke.repeat) ++newest->count;
        return;
    }
    plates.push_back(std::move(plate));
    if (plates.size() > MAX_KEY_PLATES) plates.erase(plates.begin());
}

// Draws plates in slices, one for each cap or character, so that a slice made once serves every plate it is on.
class PlatePainter {
public:
    PlatePainter(const QSize &picture, bool at_top, double density) : picture_(picture), edge_(density) {
        height_ = std::clamp(qRound(std::min(picture.width(), picture.height()) * HEIGHT_SHARE), qRound(MIN_HEIGHT * density), qRound(MAX_HEIGHT * density));
        margin_ = share(0.45);
        top_ = at_top ? margin_ : picture.height() - margin_ - height_;
        cap_font_.setPixelSize(share(0.36));
        text_font_.setPixelSize(share(0.4));
        for (QFont *font : {&cap_font_, &text_font_}) font->setWeight(QFont::DemiBold);
    }

    bool fits(const std::vector<KeyPlate> &plates) const { return width_of(plates) <= picture_.width() - 2 * margin_; }

    // Scenes come in order.
    void draw(const KeyScene &scene) {
        std::vector<size_t> now;
        int x = std::max(0, (picture_.width() - width_of(scene.plates)) / 2);
        for (size_t i = 0; i < scene.plates.size(); ++i) {
            const double opacity = scene.opacity * (i + 1 < scene.plates.size() ? OLDER_OPACITY : 1);
            for (const auto &slice : slices_of(scene.plates[i])) {
                now.push_back(place(scene, image_of(slice, opacity), {x, top_}));
                x += slice.width();
            }
            x += share(0.16);
        }
        shown_ = std::move(now);
    }

    PictureMarks take() {
        for (auto &mark : result_.marks) {
            mark.start *= TICKS_PER_MS;
            mark.end *= TICKS_PER_MS;
        }
        return std::move(result_);
    }

private:
    struct Slice {
        enum Kind { Cap, Character, Count } kind = Cap;
        QString label;
        // Of the label with the cap around it, and the plate left and right of that.
        int inner = 0, before = 0, after = 0;
        bool first = false, last = false;
        int width() const { return before + inner + after; }
    };

    int share(double of_height) const { return qRound(height_ * of_height); }
    const QFont &font_of(Slice::Kind kind) const { return kind == Slice::Character ? text_font_ : cap_font_; }

    static int advance_of(QHash<QString, int> &known, const QFont &font, const QString &label) {
        int &advance = known[label];
        if (!advance) advance = std::max(1, QFontMetrics(font).horizontalAdvance(label));
        return advance;
    }

    std::vector<Slice> slices_of(const KeyPlate &plate) const {
        std::vector<Slice> slices;
        const auto add = [&](Slice::Kind kind, const QString &label) {
            const int advance = advance_of(kind == Slice::Character ? text_advances_ : cap_advances_, font_of(kind), label);
            slices.push_back({kind, label, kind == Slice::Cap ? std::max(share(0.66), advance + 2 * share(0.2)) : advance});
        };
        for (const auto &cap : plate.caps) add(Slice::Cap, cap);
        const size_t caps = slices.size();
        for (const char32_t character : plate.text.toStdU32String()) add(Slice::Character, QString::fromUcs4(&character, 1));
        if (plate.count > 1)
            for (const QChar digit : QString::fromUtf8("\u00D7%1").arg(plate.count)) add(Slice::Count, digit);
        for (size_t i = 1; i < slices.size() && i <= caps; ++i) slices[i].before = share(0.13);
        const bool typed = caps == 0, counted = plate.count > 1;
        slices.front().before = share(typed ? 0.31 : 0.17);
        slices.back().after = share(typed ? 0.31 : counted ? 0.25 : 0.17);
        slices.front().first = slices.back().last = true;
        return slices;
    }

    int width_of(const std::vector<KeyPlate> &plates) const {
        int width = 0;
        for (const auto &plate : plates)
            for (const auto &slice : slices_of(plate)) width += slice.width();
        return width + static_cast<int>(std::max<size_t>(plates.size(), 1) - 1) * share(0.16);
    }

    int image_of(const Slice &slice, double opacity) {
        const int percent = qRound(opacity * 100);
        QString key = slice.label;
        for (const int part : {static_cast<int>(slice.kind), slice.before, slice.after, static_cast<int>(slice.first), static_cast<int>(slice.last), percent}) key += QChar(part);
        const auto known = images_.constFind(key);
        if (known != images_.constEnd()) return *known;
        const int index = static_cast<int>(result_.images.size());
        result_.images.push_back(paint(slice, percent));
        images_.insert(key, index);
        return index;
    }

    QImage paint(const Slice &slice, int percent) const {
        QImage image(slice.width(), height_, QImage::Format_RGBA8888_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto &colors = DARK_TOKENS();
        const auto tone = [](const QString &css, double alpha) {
            QColor color = css_color(css);
            color.setAlphaF(static_cast<float>(alpha));
            return color;
        };
        // Runs on past the sides where the plate does.
        const int beyond = 2 * height_;
        const double inset = edge_ / 2;
        const QRectF plate(slice.first ? inset : -beyond, inset, slice.width() + (slice.first ? -inset : beyond) + (slice.last ? -inset : beyond), height_ - edge_);
        painter.setPen(QPen(tone(colors.fg, 0.1), edge_));
        painter.setBrush(tone(colors.page_background, 0.86));
        painter.drawRoundedRect(plate, height_ * 0.28, height_ * 0.28);
        const QRect inner(slice.before, 0, slice.inner, height_);
        if (slice.kind == Slice::Cap) {
            const int cap = share(0.66);
            painter.setPen(Qt::NoPen);
            painter.setBrush(tone(colors.fg, 0.13));
            painter.drawRoundedRect(QRectF(inner.x(), (height_ - cap) / 2, inner.width(), cap), height_ * 0.15, height_ * 0.15);
        }
        painter.setFont(font_of(slice.kind));
        painter.setPen(css_color(slice.kind == Slice::Count ? colors.fg_muted : colors.fg));
        painter.drawText(inner, Qt::AlignCenter | Qt::TextDontClip | Qt::TextSingleLine, slice.label);
        if (percent < 100) {
            painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            painter.fillRect(image.rect(), tone(colors.fg, percent / 100.0));
        }
        return image;
    }

    // The mark for an image here, the one of the scene before if that goes on.
    size_t place(const KeyScene &scene, int image, const QPoint &position) {
        for (const size_t index : shown_) {
            auto &mark = result_.marks[index];
            if (mark.image != image || mark.position != position || mark.end != scene.start) continue;
            mark.end = scene.end;
            return index;
        }
        result_.marks.push_back({scene.start, scene.end, image, position});
        return result_.marks.size() - 1;
    }

    const QSize picture_;
    // How wide a plate's outline is.
    const double edge_;
    int height_ = 0, margin_ = 0, top_ = 0;
    QFont cap_font_, text_font_;
    mutable QHash<QString, int> cap_advances_, text_advances_;
    QHash<QString, int> images_;
    // Marks of the last scene.
    std::vector<size_t> shown_;
    PictureMarks result_;
};
}

std::vector<KeyScene> key_scenes(const std::vector<KeyStroke> &strokes, const std::function<bool(const std::vector<KeyPlate> &plates)> &fits) {
    std::vector<KeyScene> scenes;
    std::vector<KeyPlate> plates;
    qint64 since = 0, until = 0;
    // The plates as they are, until time at most.
    const auto show = [&](qint64 time) {
        if (plates.empty()) return;
        const auto add = [&](qint64 start, qint64 end, double opacity) {
            if (start < std::min(end, time)) scenes.push_back({start, std::min(end, time), plates, opacity});
        };
        add(since, until, 1);
        constexpr int STEP = KEYS_FADE_MS / FADE_STEPS;
        for (int i = 0; i < FADE_STEPS; ++i) add(until + i * STEP, until + (i + 1) * STEP, 1 - (i + 1.0) / (FADE_STEPS + 1));
    };
    for (const auto &stroke : strokes) {
        const qint64 start = std::max<qint64>(stroke.start, since);
        show(start);
        if (start >= until) plates.clear();
        add_stroke(plates, stroke);
        while (plates.size() > 1 && !fits(plates)) plates.erase(plates.begin());
        while (!plates.empty() && plates.back().text.size() > 2 && !fits(plates)) plates.back().text.remove(0, first_character_size(plates.back().text));
        since = start;
        until = std::max(until, std::max<qint64>(start, stroke.end) + KEYS_LINGER_MS);
    }
    show(std::numeric_limits<qint64>::max());
    return scenes;
}

PictureMarks key_effects(const std::vector<KeyStroke> &strokes, const QSize &picture, bool at_top, double density) {
    PlatePainter painter(picture, at_top, density);
    for (const auto &scene : key_scenes(strokes, [&painter](const auto &plates) { return painter.fits(plates); })) painter.draw(scene);
    return painter.take();
}
}
