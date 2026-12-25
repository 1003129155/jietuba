#pragma once
#include "gif/camera_feed.h"
#include "gif/cameras.h"
#include <QImage>
#include <QPointF>
#include <QRect>
#include <QTimer>
#include <QWidget>
#include <optional>

// The camera's picture in a small window over the recording area, where it is recorded with everything else there.
// It is dragged to move and scrolled over to resize, and stays inside the area.
namespace jietuba {
class ToolSettingsManager;

class CameraBubble : public QWidget {
    Q_OBJECT
public:
    // Of the area's shorter side: the picture's height.
    static constexpr double MIN_SIZE = 0.1;
    static constexpr double MAX_SIZE = 0.6;
    // In pixels; a smaller area gets a smaller one.
    static constexpr int SMALLEST = 64;
    // Between the default place, the lower right, and the area's edges.
    static constexpr int BASE_MARGIN = 16;
    explicit CameraBubble(QStringList command = default_command(), QWidget *parent = nullptr);
    static QStringList default_command();

    // Shows the window at once; its picture follows when the camera has opened.
    void open(const Camera &camera);
    // Hides it and turns the camera off.
    void close_camera();
    bool on() const { return !camera_.id.isEmpty(); }
    const Camera &camera() const { return camera_; }
    // What is recorded; the bubble keeps its place and size relative to it.
    void set_area(const QRect &area);
    // Reads the shape, mirroring, size and place from the settings again.
    void apply_look();
signals:
    // The camera is off by then.
    void failed(const QString &code, const QString &message);
protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
private:
    QSize wanted_size() const;
    // Puts it where its place in the area says.
    void place();
    // Moves it inside the area and remembers the place.
    void move_to(QPoint top_left);
    ToolSettingsManager *config_;
    CameraFeed feed_;
    Camera camera_;
    QRect area_;
    QImage picture_;
    // Turns until the first picture.
    QTimer waiting_;
    int angle_ = 0;
    std::optional<QPoint> grabbed_;
    int wheel_ = 0;
    bool circle_ = true;
    bool mirror_ = false;
    double size_ = 0;
    // From 0, the area's left or top, to 1; negative until it has been moved.
    QPointF position_;
};
}
