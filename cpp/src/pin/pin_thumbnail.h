#pragma once
#include "pin/pin_state.h"
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <optional>

namespace jietuba {
class PinWindow;

// Thumbnail mode: entering, leaving and the view update. The window calls toggle()
// and, from resizeEvent, update_view().
class PinThumbnailMode {
public:
    explicit PinThumbnailMode(PinWindow *pin_window) : win_(pin_window) {}
    bool active() const { return active_; }
    int size() const { return size_; }
    void toggle();
    // Shows a region the user selected, without changing the source image.
    void enter_region(const QRectF &rect);
    // Goes back to a thumbnail state() gave, from the pin at its full size.
    void restore(const PinThumbnail &thumbnail);
    // nullopt when the pin shows at its full size.
    std::optional<PinThumbnail> state() const;
    // Where leaving puts the pin's top-left corner.
    QPoint return_position() const;
    // Shows the area around the scene centre point.
    void update_view();
private:
    void enter(const std::optional<QRectF> &region = std::nullopt);
    // From the window's current geometry to shown.
    void shrink_to(const QRect &shown);
    void exit();
    PinWindow *win_;
    bool active_ = false;
    int size_ = 100;
    std::optional<QRect> prev_geometry_;
    // Top-left of the thumbnail right after entering.
    QPoint entry_pos_;
    std::optional<QPointF> scene_center_;
    std::optional<QRectF> region_rect_;
};
}
