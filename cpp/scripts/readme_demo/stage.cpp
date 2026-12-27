#include "stage.h"
#include <QApplication>
#include <QCursor>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QThread>
#include <QWheelEvent>
#include <QWidget>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <qpa/qwindowsysteminterface.h>

namespace jietuba::demo {
namespace {
constexpr int FRAME_MS = 33;

QImage make_shadow(const QSize &size, int radius) {
    constexpr int BLUR = 26;
    QImage image(size + QSize(4 * BLUR, 4 * BLUR), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    // Rings from the outside in: together they fall off like a blurred edge.
    for (int i = BLUR; i > 0; --i) {
        const double part = 1.0 - double(i) / BLUR;
        painter.setBrush(QColor(8, 18, 48, static_cast<int>(1 + 7 * part * part)));
        painter.drawRoundedRect(QRectF(QPointF(2 * BLUR, 2 * BLUR), size).adjusted(-i, -i + 8, i, i + 8), radius + i, radius + i);
    }
    return image;
}

QPainterPath arrow_path() {
    QPainterPath path;
    path.moveTo(0, 0);
    path.lineTo(0, 17);
    path.lineTo(4, 13.2);
    path.lineTo(6.7, 19.4);
    path.lineTo(9.5, 18.2);
    path.lineTo(6.9, 12.1);
    path.lineTo(12.3, 12.1);
    path.closeSubpath();
    return path;
}
}

Stage::Stage(const QImage &image) : backdrop(image.convertToFormat(QImage::Format_ARGB32_Premultiplied)) {
    timer_.setTimerType(Qt::PreciseTimer);
    timer_.setInterval(FRAME_MS);
    connect(&timer_, &QTimer::timeout, this, &Stage::capture);
    // PNG files are packed beside the scene; half the cores keep it and the computer responsive.
    writers_.setMaxThreadCount(std::max(1, QThread::idealThreadCount() / 2));
    writers_.setThreadPriority(QThread::LowPriority);
    qApp->installEventFilter(this);
}

Stage::~Stage() { qApp->removeEventFilter(this); }

void Stage::add_shadow(QWidget *window, int radius) { shadows_.insert(window, radius); }

bool Stage::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::Show && watched->isWidgetType()) {
        auto *widget = static_cast<QWidget *>(watched);
        if (widget->isWindow()) raise(widget);
    }
    if (delivering_ || !watched->isWindowType()) return false;
    switch (event->type()) {
    case QEvent::Enter:
    case QEvent::Leave:
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease: return true;
    default: return false;
    }
}

void Stage::raise(QWidget *window) {
    order_.removeAll(QPointer<QWidget>());
    order_.removeAll(QPointer<QWidget>(window));
    order_.append(window);
}

QList<QWidget *> Stage::windows() const {
    QList<QWidget *> shown;
    for (const auto &window : order_)
        if (window && window->isVisible() && !window->isMinimized() && window->windowOpacity() > 0) shown.append(window);
    return shown;
}

QWidget *Stage::window_at(const QPointF &at) const {
    const auto shown = windows();
    for (auto it = shown.rbegin(); it != shown.rend(); ++it) {
        auto *window = *it;
        const QPoint local = at.toPoint() - window->geometry().topLeft();
        if (window->testAttribute(Qt::WA_TransparentForMouseEvents) || window->windowFlags().testFlag(Qt::WindowTransparentForInput)) continue;
        if (!window->rect().contains(local) || (!window->mask().isEmpty() && !window->mask().contains(local))) continue;
        return window;
    }
    return nullptr;
}

void Stage::send_mouse(QEvent::Type type, Qt::MouseButton button) {
    // The platform answers setPos with a move of its own to whichever window comes first, not the one on top: it is
    // taken off the queue here and dropped by the filter.
    QCursor::setPos(pointer_.toPoint());
    QWindowSystemInterface::flushWindowSystemEvents();
    QPointer<QWidget> window = grabber_ ? grabber_.data() : window_at(pointer_);
    delivering_ = true;
    if (window != hovered_) {
        auto *entered = window ? window->windowHandle() : nullptr;
        auto *left = hovered_ ? hovered_->windowHandle() : nullptr;
        hovered_ = window;
        if (left) QWindowSystemInterface::handleLeaveEvent<QWindowSystemInterface::SynchronousDelivery>(left);
        if (entered && window)
            QWindowSystemInterface::handleEnterEvent<QWindowSystemInterface::SynchronousDelivery>(entered, pointer_ - window->geometry().topLeft(), pointer_);
    }
    if (window && window->windowHandle()) {
        if (type == QEvent::MouseButtonPress) grabber_ = window;
        QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::SynchronousDelivery>(
            window->windowHandle(), pointer_ - window->geometry().topLeft(), pointer_, buttons_, button, type, modifiers_);
    }
    delivering_ = false;
    if (type == QEvent::MouseButtonRelease && !buttons_) grabber_.clear();
}

void Stage::wait(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

void Stage::wait_until(const std::function<bool()> &done, int limit_ms) {
    QElapsedTimer waited;
    waited.start();
    while (!done()) {
        if (waited.elapsed() > limit_ms) qFatal("demo: what the scene waits for did not come");
        wait(15);
    }
}

void Stage::move(const QPointF &to, int ms) {
    const QPointF from = pointer_;
    const double distance = QLineF(from, to).length();
    if (distance < 0.5) return;
    if (ms <= 0) ms = static_cast<int>(std::clamp(90 + distance * 0.42, 110.0, 340.0));
    QElapsedTimer moved;
    moved.start();
    for (;;) {
        const double t = std::min(1.0, double(moved.elapsed()) / ms);
        // Off at once and easing into the target.
        const double eased = t < 0.35 ? t * t / 0.35 * 0.9 : 1 - std::pow(1 - t, 2.6) * (1 - 0.35 * 0.9) / std::pow(0.65, 2.6);
        pointer_ = from + (to - from) * std::clamp(eased, 0.0, 1.0);
        if (t >= 1) pointer_ = to;
        send_mouse(QEvent::MouseMove, Qt::NoButton);
        if (t >= 1) break;
        wait(12);
    }
}

void Stage::press(Qt::MouseButton button) {
    buttons_ |= button;
    send_mouse(QEvent::MouseButtonPress, button);
}

void Stage::release(Qt::MouseButton button) {
    buttons_ &= ~Qt::MouseButtons(button);
    send_mouse(QEvent::MouseButtonRelease, button);
}

void Stage::click(const QPointF &at, Qt::MouseButton button) {
    move(at);
    wait(30);
    press(button);
    wait(55);
    release(button);
    wait(40);
}

void Stage::double_click(const QPointF &at) {
    move(at);
    wait(30);
    press();
    wait(35);
    release();
    wait(50);
    press();
    wait(35);
    release();
    wait(40);
}

void Stage::click(QWidget *widget, Qt::MouseButton button) {
    if (!widget || !widget->isVisible()) qFatal("demo: the widget to click is not shown");
    click(centre(widget), button);
}

void Stage::drag(const QPointF &from, const QPointF &to, int ms) {
    move(from);
    wait(25);
    press();
    wait(25);
    move(to, ms > 0 ? ms : static_cast<int>(std::clamp(160 + QLineF(from, to).length() * 0.55, 200.0, 520.0)));
    wait(35);
    release();
    wait(35);
}

void Stage::draw(const QList<QPointF> &points, int ms) {
    double length = 0;
    for (qsizetype i = 1; i < points.size(); ++i) length += QLineF(points[i - 1], points[i]).length();
    move(points.first());
    wait(25);
    press();
    QElapsedTimer drawn;
    drawn.start();
    for (;;) {
        const double t = std::min(1.0, double(drawn.elapsed()) / ms);
        double left = length * t;
        QPointF at = points.last();
        for (qsizetype i = 1; i < points.size(); ++i) {
            const QLineF part(points[i - 1], points[i]);
            if (left <= part.length()) {
                at = part.length() > 0 ? part.pointAt(left / part.length()) : part.p1();
                break;
            }
            left -= part.length();
        }
        pointer_ = at;
        send_mouse(QEvent::MouseMove, Qt::NoButton);
        if (t >= 1) break;
        wait(8);
    }
    wait(25);
    release();
    wait(35);
}

void Stage::wheel(int steps, int interval_ms) {
    const int direction = steps > 0 ? 1 : -1;
    for (int i = 0; i < std::abs(steps); ++i) {
        if (auto *window = window_at(pointer_); window && window->windowHandle()) {
            QWindowSystemInterface::handleWheelEvent(window->windowHandle(), pointer_ - window->geometry().topLeft(), pointer_, {}, {0, 120 * direction}, modifiers_);
            QWindowSystemInterface::flushWindowSystemEvents();
        }
        wait(interval_ms);
    }
}

void Stage::key(int key, Qt::KeyboardModifiers modifiers, const QString &text) {
    QWidget *target = QApplication::activePopupWidget();
    if (!target) target = QApplication::focusWidget();
    if (!target) target = QApplication::activeWindow();
    if (!target) qFatal("demo: nothing has the keyboard");
    QKeyEvent down(QEvent::KeyPress, key, modifiers, text);
    QApplication::sendEvent(target, &down);
    QKeyEvent up(QEvent::KeyRelease, key, modifiers, text);
    if (QPointer<QWidget> still = target) QApplication::sendEvent(still, &up);
    wait(30);
}

void Stage::type(const QString &text, int interval_ms) {
    for (const QChar c : text) {
        key(c.isLetterOrNumber() && c.unicode() < 128 ? c.toUpper().unicode() : c == ' ' ? int(Qt::Key_Space) : int(Qt::Key_unknown), Qt::NoModifier, c);
        wait(interval_ms);
    }
}

QPointF Stage::centre(QWidget *widget) { return widget->mapToGlobal(QPointF(widget->rect().center())); }

void Stage::start(const QString &folder) {
    folder_ = folder;
    clock_.start();
    capture();
    timer_.start();
}

bool Stage::stop() {
    timer_.stop();
    capture();
    writers_.waitForDone();
    QFile info(QDir(folder_).filePath("frames.json"));
    if (failed_ || !info.open(QIODevice::WriteOnly)) return false;
    info.write(QJsonDocument(QJsonObject{{"times", times_}, {"end", clock_.elapsed()}, {"captured", captured_}}).toJson());
    return true;
}

void Stage::capture() {
    QImage image = backdrop;
    QPainter painter(&image);
    for (auto *window : windows()) {
        const QPoint at = window->geometry().topLeft();
        if (const auto radius = shadows_.constFind(window); radius != shadows_.constEnd()) {
            const QString key = QString("%1x%2r%3").arg(window->width()).arg(window->height()).arg(*radius);
            if (!shadow_cache_.contains(key)) shadow_cache_.insert(key, make_shadow(window->size(), *radius));
            painter.drawImage(at - QPoint(52, 52), shadow_cache_.value(key));
        }
        QImage picture(window->size(), QImage::Format_ARGB32_Premultiplied);
        picture.fill(Qt::transparent);
        window->render(&picture, {}, {}, QWidget::DrawChildren | (window->testAttribute(Qt::WA_TranslucentBackground) ? QWidget::RenderFlags() : QWidget::DrawWindowBackground));
        painter.setOpacity(window->windowOpacity());
        if (!window->mask().isEmpty()) {
            painter.save();
            painter.setClipRegion(window->mask().translated(at));
            painter.drawImage(at, picture);
            painter.restore();
        } else {
            painter.drawImage(at, picture);
        }
        painter.setOpacity(1);
    }
    if (foreground) foreground(painter);
    if (pointer_visible) draw_pointer(painter);
    painter.end();
    ++captured_;
    if (image == last_) return;
    last_ = image;
    const QString path = QDir(folder_).filePath(QString("%1.png").arg(times_.size(), 4, 10, QChar('0')));
    times_.append(clock_.elapsed());
    writers_.start([this, path, image] {
        if (!image.save(path, "PNG", 80)) failed_ = true;
    });
}

void Stage::draw_pointer(QPainter &painter) const {
    Qt::CursorShape shape = Qt::ArrowCursor;
    QPixmap pixmap;
    QPoint hot;
    QWidget *window = grabber_ ? grabber_.data() : window_at(pointer_);
    if (const auto *forced = QApplication::overrideCursor()) {
        shape = forced->shape();
        pixmap = forced->pixmap();
        hot = forced->hotSpot();
    } else if (window) {
        auto *widget = window->childAt((pointer_ - window->geometry().topLeft()).toPoint());
        const QCursor cursor = (widget ? widget : window)->cursor();
        shape = cursor.shape();
        pixmap = cursor.pixmap();
        hot = cursor.hotSpot();
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(pointer_);
    if (shape == Qt::BitmapCursor && !pixmap.isNull()) {
        painter.drawPixmap(-hot, pixmap);
    } else if (shape == Qt::CrossCursor) {
        for (const auto &[color, width] : {std::pair(QColor(255, 255, 255, 230), 3.6), std::pair(QColor(20, 24, 40), 1.5)}) {
            painter.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(-10, 0), QPointF(10, 0));
            painter.drawLine(QPointF(0, -10), QPointF(0, 10));
        }
    } else if (shape == Qt::IBeamCursor) {
        for (const auto &[color, width] : {std::pair(QColor(255, 255, 255, 230), 3.6), std::pair(QColor(20, 24, 40), 1.5)}) {
            painter.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(0, -9), QPointF(0, 9));
            painter.drawLine(QPointF(-3.5, -9.5), QPointF(3.5, -9.5));
            painter.drawLine(QPointF(-3.5, 9.5), QPointF(3.5, 9.5));
        }
    } else if (shape != Qt::BlankCursor) {
        painter.scale(1.25, 1.25);
        QPainterPath path = arrow_path();
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 50));
        painter.drawPath(path.translated(1, 1.6));
        painter.setPen(QPen(QColor(20, 24, 40), 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::white);
        painter.drawPath(path);
    }
    painter.restore();
}
}
