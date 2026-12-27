#include "gif/camera_bubble.h"
#include "core/platform_utils.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include <QCoreApplication>
#include <QIcon>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>
#include <utility>

namespace jietuba {
namespace {
constexpr double WIDE = 16.0 / 9.0;
// Of the picture's height.
constexpr double CORNER = 0.09;

QPixmap white_icon(double size) {
    const int side = qRound(size);
    QPixmap icon = ResourceManager::get_icon(ResourceManager::get_icon_path(QString::fromUtf8("摄像头.svg")), side).pixmap(side, side);
    QPainter painter(&icon);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(icon.rect(), Qt::white);
    return icon;
}
}

QStringList CameraBubble::default_command() { return {QCoreApplication::applicationFilePath(), "--camera-worker"}; }

CameraBubble::CameraBubble(QStringList command, QWidget *parent) : QWidget(parent), config_(get_tool_settings_manager()), feed_(std::move(command)) {
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool | Qt::WindowDoesNotAcceptFocus);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::OpenHandCursor);
    set_keeps_front(*this);
    waiting_.setInterval(33);
    connect(&waiting_, &QTimer::timeout, this, [this] {
        angle_ = (angle_ + 10) % 360;
        update();
    });
    connect(&feed_, &CameraFeed::picture, this, [this](const QImage &image) {
        waiting_.stop();
        picture_ = image;
        update();
    });
    connect(&feed_, &CameraFeed::failed, this, [this](const QString &code, const QString &message) {
        close_camera();
        emit failed(code, message);
    });
    apply_look();
}

void CameraBubble::open(const Camera &camera) {
    camera_ = camera;
    picture_ = {};
    waiting_.start();
    show();
    // Last: it may fail at once.
    ask_for_camera(this, [this, id = camera.id] {
        // The user may have chosen otherwise by the time of the answer.
        if (camera_.id == id) feed_.start(id);
    });
}

void CameraBubble::close_camera() {
    camera_ = {};
    feed_.stop();
    waiting_.stop();
    hide();
    picture_ = {};
}

void CameraBubble::set_area(const QRect &area) {
    area_ = area;
    place();
}

void CameraBubble::apply_look() {
    circle_ = config_->get_camera_circle();
    mirror_ = config_->get_camera_mirror();
    size_ = std::clamp(config_->get_camera_size(), MIN_SIZE, MAX_SIZE);
    position_ = {config_->get_camera_x(), config_->get_camera_y()};
    place();
}

QSize CameraBubble::wanted_size() const {
    const int side = std::min(area_.width(), area_.height());
    int height = std::max(qRound(side * size_), std::min(SMALLEST, side));
    if (circle_) return {height, height};
    height = std::min(height, static_cast<int>(area_.width() / WIDE));
    return {qRound(height * WIDE), height};
}

void CameraBubble::place() {
    if (area_.isEmpty()) return;
    const QSize size = wanted_size(), room = area_.size() - size;
    QPoint offset(qRound(room.width() * position_.x()), qRound(room.height() * position_.y()));
    if (position_.x() < 0 || position_.y() < 0) {
        const int margin = scaled(BASE_MARGIN);
        offset = {std::max(room.width() - margin, 0), std::max(room.height() - margin, 0)};
    }
    setFixedSize(size);
    move(area_.topLeft() + QPoint(std::clamp(offset.x(), 0, std::max(room.width(), 0)), std::clamp(offset.y(), 0, std::max(room.height(), 0))));
    feed_.set_shape(size * devicePixelRatioF(), mirror_);
    update();
}

void CameraBubble::move_to(QPoint top_left) {
    const QSize room = area_.size() - size();
    const QPoint offset = top_left - area_.topLeft();
    const auto share = [](int part, int whole) { return whole > 0 ? std::clamp(double(part) / whole, 0.0, 1.0) : 0.0; };
    position_ = {share(offset.x(), room.width()), share(offset.y(), room.height())};
    place();
}

void CameraBubble::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    const double line = std::max(1.5, height() / 90.0);
    const QRectF frame = QRectF(rect()).adjusted(line / 2, line / 2, -line / 2, -line / 2);
    const double radius = circle_ ? frame.height() / 2 : height() * CORNER;
    QPainterPath shape;
    shape.addRoundedRect(frame, radius, radius);
    if (picture_.isNull()) {
        painter.fillPath(shape, css_color(DARK_TOKENS().popup_background));
        const int icon = height() * 3 / 10;
        const QRect middle(QPoint((width() - icon) / 2, (height() - icon) / 2), QSize(icon, icon));
        painter.drawPixmap(middle, white_icon(icon * devicePixelRatioF()));
        const double ring = height() * 0.27;
        painter.setPen(QPen(css_color(DARK_TOKENS().fg_muted), line, Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(QRectF(rect().center() - QPointF(ring, ring) + QPointF(0.5, 0.5), QSizeF(2 * ring, 2 * ring)), -angle_ * 16, 90 * 16);
    } else {
        // The last picture stands in until one of a new size arrives.
        QBrush brush(picture_);
        brush.setTransform(QTransform::fromScale(double(width()) / picture_.width(), double(height()) / picture_.height()));
        painter.fillPath(shape, brush);
    }
    painter.setPen(QPen(Qt::white, line));
    painter.drawPath(shape);
}

void CameraBubble::mousePressEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) return;
    grabbed_ = event->position().toPoint();
    setCursor(Qt::ClosedHandCursor);
}

void CameraBubble::mouseMoveEvent(QMouseEvent *event) {
    if (grabbed_) move_to(event->globalPosition().toPoint() - *grabbed_);
}

void CameraBubble::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton || !grabbed_) return;
    grabbed_.reset();
    setCursor(Qt::OpenHandCursor);
    config_->set_camera_x(position_.x());
    config_->set_camera_y(position_.y());
}

void CameraBubble::wheelEvent(QWheelEvent *event) {
    event->accept();
    wheel_ += event->angleDelta().y();
    const int steps = wheel_ / 120;
    wheel_ -= steps * 120;
    if (!steps) return;
    const QPoint middle = geometry().center();
    size_ = std::clamp(size_ * std::pow(1.08, steps), MIN_SIZE, MAX_SIZE);
    const QSize size = wanted_size();
    setFixedSize(size);
    move_to(middle - QPoint(size.width() / 2, size.height() / 2));
    config_->set_camera_size(size_);
    config_->set_camera_x(position_.x());
    config_->set_camera_y(position_.y());
}
}
