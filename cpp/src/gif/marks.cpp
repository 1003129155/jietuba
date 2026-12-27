#include "gif/marks.h"
#include "gif/cursor_overlay.h"
#include <QPainter>
#include <algorithm>

namespace jietuba {
void PictureMarks::append(const PictureMarks &other) {
    const int first = static_cast<int>(images.size());
    images.insert(images.end(), other.images.begin(), other.images.end());
    const auto middle = static_cast<std::ptrdiff_t>(marks.size());
    for (auto mark : other.marks) {
        mark.image += first;
        marks.push_back(mark);
    }
    std::inplace_merge(marks.begin(), marks.begin() + middle, marks.end(), [](const auto &a, const auto &b) { return a.start < b.start; });
}

MarkOverlay::MarkOverlay(PictureMarks marks, double density) : density_(density), marks_(std::move(marks)) { make_see_through_layer(*this); }

void MarkOverlay::set_marks(PictureMarks marks) {
    marks_ = std::move(marks);
    current_.clear();
    refresh();
    update();
}

void MarkOverlay::set_time(qint64 time) {
    time_ = time;
    refresh();
}

void MarkOverlay::set_shown(bool shown) {
    shown_ = shown;
    refresh();
}

void MarkOverlay::refresh() {
    std::vector<PictureMark> current;
    if (shown_) {
        for (const auto &mark : marks_.marks) {
            if (mark.start > time_) break;
            if (time_ < mark.end) current.push_back(mark);
        }
    }
    const auto same = [](const PictureMark &a, const PictureMark &b) { return a.image == b.image && a.position == b.position; };
    if (std::equal(current.begin(), current.end(), current_.begin(), current_.end(), same)) return;
    current_ = std::move(current);
    update();
}

void MarkOverlay::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    if (density_ != 1) {
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.scale(1 / density_, 1 / density_);
    }
    for (const auto &mark : current_) painter.drawImage(mark.position, marks_.images[static_cast<size_t>(mark.image)]);
}
}
