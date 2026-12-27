#pragma once
#include <algorithm>
#include <QGraphicsPixmapItem>
#include <QImage>
#include <QPoint>
#include <QRectF>
#include <functional>
#include <optional>

namespace jietuba {
// The screenshot, z = 0. Keeps the QImage beside the pixmap so the magnifier
// never converts the pixmap back every frame.
class BackgroundItem : public QGraphicsPixmapItem {
public:
    BackgroundItem(const QImage &image, const QRectF &scene_rect);
    QImage image();
    // The size of image(), whatever size the display pixmap has.
    QSize image_size() const { return image_size_.isValid() ? image_size_ : pixmap().size(); }
    // Pixels of image() per scene unit, its device pixel ratio.
    qreal pixel_ratio() const { return pixel_ratio_; }
    void update_image(const QImage &image);
    // The same with image already made into pixmap, such as on a worker thread.
    void update_image(const QImage &image, const QPixmap &pixmap);
    // image() draws the original with source each time instead of keeping it, for a background that
    // can be drawn again, such as text; update_image() ends it.
    void set_image_source(std::function<QImage()> source);
    // Swaps only the rendered pixmap and its compensating transform (pin zoom
    // resamples for display); image() and reduced_image() keep the original
    // resolution so mosaic blocks stay aligned with scene coordinates.
    void set_display_pixmap(const QPixmap &pixmap, const QTransform &transform);
    // The background shrunk to one pixel per block of block_size scene units, with one replicated
    // edge pixel on every side, so pixel (1, 1) is the top-left block. Box averaging counts
    // only real pixels in the partial blocks at the right and bottom edges.
    QImage reduced_image(int block_size);
    // One pixel per block, the mean of the real pixels in it. Channels are averaged as they are, so rgba
    // is premultiplied when see-through pixels should not count. The result says RGBA8888 either way.
    static QImage average_blocks(const QImage &rgba, int block);
    // What reduced_image() makes of image, for making it ahead on a worker thread.
    static QImage reduce_image(const QImage &image, int block_size);
    // reduced is reduce_image() of the current image: the next reduced_image(block_size) returns it.
    void adopt_reduced_image(int block_size, const QImage &reduced);
    // reduced_image(block_size) returns at once.
    void release_image_cache();
    // A layer drawn over the image wherever the scene is shown or exported, at position in
    // image pixels: translations laid over their source text. image() stays the picture
    // underneath, so sampling it never reads the layer.
    void set_overlay(const QImage &layer, const QPoint &position);
    void set_overlay_visible(bool visible);
    bool overlay_visible() const { return overlay_visible_ && !overlay_.isNull(); }
    const QImage &overlay() const { return overlay_; }
    // The layer resampled like the display pixmap of display_size, at position in its pixels. It is
    // drawn while that pixmap is shown; otherwise the layer itself is stretched to the same place.
    // Both sizes and the position count pixels.
    void set_display_overlay(const QPixmap &layer, const QPoint &position, const QSize &display_size);
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override;
private:
    // When the pixmap took a converted copy of the image, its pixels serve as the image too, so the
    // picture is held once rather than in two formats.
    void hold_pixels_once();
    QRectF scene_rect_;
    QSize image_size_;
    qreal pixel_ratio_ = 1.0;
    QImage cached_image_;
    bool has_cached_image_ = true;
    std::function<QImage()> image_source_;
    std::optional<int> reduced_cache_key_;
    QImage reduced_cache_image_;
    QImage overlay_;
    QPoint overlay_position_;
    bool overlay_visible_ = true;
    QPixmap display_overlay_;
    QPoint display_overlay_position_;
    QSize display_overlay_for_;
};
}
