#pragma once
#include <QImage>
#include <QPoint>
#include <QWidget>
#include <vector>

// Pictures over a recording for part of its time: the clicks and the pressed keys. The playback shows the
// very marks that are drawn into a saved file.
namespace jietuba {
// Times are in 100 ns units of the recording.
constexpr qint64 TICKS_PER_MS = 10000;

// images[image] with its top-left corner at position on the recorded picture, from start up to end.
struct PictureMark {
    qint64 start = 0, end = 0;
    int image = 0;
    QPoint position;
};

struct PictureMarks {
    // Premultiplied RGBA.
    std::vector<QImage> images;
    // In the order they start.
    std::vector<PictureMark> marks;
    void append(const PictureMarks &other);
};

// Shows marks over the playback, for the time of the picture under it.
class MarkOverlay : public QWidget {
    Q_OBJECT
public:
    explicit MarkOverlay(PictureMarks marks = {});
    const PictureMarks &marks() const { return marks_; }
    void set_marks(PictureMarks marks);
    void set_time(qint64 time);
    void set_shown(bool shown);
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    void refresh();
    PictureMarks marks_;
    std::vector<PictureMark> current_;
    qint64 time_ = 0;
    bool shown_ = false;
};
}
