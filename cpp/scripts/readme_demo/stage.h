#pragma once
#include <QElapsedTimer>
#include <QEvent>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <functional>

class QPainter;
class QWidget;

namespace jietuba::demo {
// A pretend desktop: the program's own windows are shown on the offscreen platform, driven by a pretend
// pointer, and drawn together over a backdrop several times a second.
class Stage : public QObject {
    Q_OBJECT
public:
    explicit Stage(const QImage &backdrop);
    ~Stage() override;

    QImage backdrop;
    // Windows that get a shadow, as the desktop gives them one. The rest draw their own or have none.
    void add_shadow(QWidget *window, int radius = 8);
    // Drawn above the windows and below the pointer.
    std::function<void(QPainter &)> foreground;
    bool pointer_visible = true;

    // Frames go to folder as they are drawn; one the same as the last only makes that one last longer.
    void start(const QString &folder);
    // Waits for the files and writes the times beside them.
    bool stop();

    // Everything below runs the event loop while it lasts. Positions are the desktop's.
    void wait(int ms);
    void wait_until(const std::function<bool()> &done, int limit_ms = 15000);
    // Before the start: where the pointer is found. The last position makes the repeat seamless.
    void place(const QPointF &at) { pointer_ = at; }
    // Without a duration, one that suits the distance: quick, as someone who knows the program moves.
    void move(const QPointF &to, int ms = 0);
    void press(Qt::MouseButton button = Qt::LeftButton);
    void release(Qt::MouseButton button = Qt::LeftButton);
    void click(const QPointF &at, Qt::MouseButton button = Qt::LeftButton);
    void double_click(const QPointF &at);
    void click(QWidget *widget, Qt::MouseButton button = Qt::LeftButton);
    void drag(const QPointF &from, const QPointF &to, int ms = 0);
    // Through all the points, evenly fast.
    void draw(const QList<QPointF> &points, int ms);
    void wheel(int steps, int interval_ms = 45);
    void key(int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier, const QString &text = {});
    void type(const QString &text, int interval_ms = 38);
    void hold(Qt::KeyboardModifiers modifiers) { modifiers_ = modifiers; }

    static QPointF centre(QWidget *widget);
    QPointF pointer() const { return pointer_; }
    // Puts the window above the others, as clicking it does.
    void raise(QWidget *window);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QWidget *window_at(const QPointF &at) const;
    QList<QWidget *> windows() const;
    void send_mouse(QEvent::Type type, Qt::MouseButton button);
    void capture();
    void draw_pointer(QPainter &painter) const;

    QList<QPointer<QWidget>> order_;
    QHash<QWidget *, int> shadows_;
    mutable QHash<QString, QImage> shadow_cache_;
    QString folder_;
    QImage last_;
    QJsonArray times_;
    QThreadPool writers_;
    std::atomic<bool> failed_ = false;
    int captured_ = 0;
    // Mouse events that do not come from here are dropped (see send_mouse).
    bool delivering_ = false;
    QPointer<QWidget> hovered_;
    QTimer timer_;
    QElapsedTimer clock_;
    QPointF pointer_{40, 40};
    Qt::MouseButtons buttons_;
    Qt::KeyboardModifiers modifiers_;
    // The window that took the press gets the moves and the release too.
    QPointer<QWidget> grabber_;
};
}
