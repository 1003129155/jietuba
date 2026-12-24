#pragma once
#include "gif/cursor_tracker.h"
#include "gif/video_exporter.h"
#include <QWidget>

// The clicks and wheel turns of a recording as pictures over its video. The playback shows the
// very marks that are drawn into a saved file.
namespace jietuba {
struct ClickEffects {
    std::vector<QImage> images;
    // In the order they start.
    std::vector<VideoMark> marks;
};

// A burst follows the pressed cursor and spreads once it is let go; arrows beside the cursor follow the wheel.
ClickEffects click_effects(const std::vector<CursorSample> &samples);

// Shows the marks over the playback, for the time of the picture under it.
class ClickOverlay : public QWidget {
    Q_OBJECT
public:
    explicit ClickOverlay(ClickEffects effects);
    const ClickEffects &effects() const { return effects_; }
    void set_time(qint64 time);
    void set_shown(bool shown);
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    void refresh();
    ClickEffects effects_;
    std::vector<VideoMark> current_;
    qint64 time_ = 0;
    bool shown_ = false;
};
}
