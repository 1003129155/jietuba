#pragma once
#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QPixmap>
#include <QPointF>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <functional>

class QAbstractButton;
class QPainter;
class QTextEdit;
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
    // Windows the desktop gives its shadow and round corners. The rest draw their own or have none.
    void add_frame(QWidget *window, int radius = 8);
    // Called as a window is about to be seen, to place it where the picture has room.
    std::function<void(QWidget *)> shown;
    // Windows the system would hand clicks through.
    std::function<bool(QWidget *)> passes_through;
    // Where the pointer is after each step, and what its left button does then; for what listens to the system's mouse.
    std::function<void(const QPoint &, QEvent::Type)> followed;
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
    // A move the windows on the way do not notice, so that nothing in them opens and closes again.
    void pass_to(const QPointF &to);
    // A move with something of the scene's own done at each step.
    void follow(const QPointF &to, int ms, const std::function<void()> &step);
    void press(Qt::MouseButton button = Qt::LeftButton);
    void release(Qt::MouseButton button = Qt::LeftButton);
    void click(const QPointF &at, Qt::MouseButton button = Qt::LeftButton);
    void double_click(const QPointF &at);
    void click(QWidget *widget, Qt::MouseButton button = Qt::LeftButton);
    // For what holds the click up while it is open, as a menu does: inside runs meanwhile and has to close it.
    void click_into(const QPointF &at, Qt::MouseButton button, const std::function<void()> &inside);
    void drag(const QPointF &from, const QPointF &to, int ms = 0);
    // Drags what is at from out of its window, as into another program: the windows get no mouse meanwhile. dropped
    // runs as the button goes up.
    void drag_out(const QPointF &from, const QPointF &to, int ms, const std::function<void()> &dropped = {});
    // Through all the points, evenly fast.
    void draw(const QList<QPointF> &points, int ms);
    void wheel(int steps, int interval_ms = 45);
    void key(int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier, const QString &text = {});
    void type(const QString &text, int interval_ms = 38);
    // The entry with this text in the menu that is open.
    void click_action(const QString &text);
    void hold(Qt::KeyboardModifiers modifiers) { modifiers_ = modifiers; }

    static QPointF centre(QWidget *widget);
    // The visible button under parent with this text.
    static QAbstractButton *button(QWidget *parent, const QString &text);
    // Selects text in editor with the mouse; the line it is in has to hold all of it.
    void select_text(QTextEdit *editor, const QString &text, int ms = 400);
    // The first visible window of this type, once there is one.
    template <typename T>
    T *window_of() {
        T *found = nullptr;
        wait_until([&] {
            for (auto *widget : QApplication::topLevelWidgets())
                if (auto *typed = qobject_cast<T *>(widget); typed && typed->isVisible()) found = typed;
            return found != nullptr;
        });
        return found;
    }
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
    // What is being dragged out, and where the pointer holds it.
    QPixmap carried_;
    QPoint carried_at_;
    bool carrying_ = false;
    bool unnoticed_ = false;
    QTimer timer_;
    QElapsedTimer clock_;
    QPointF pointer_{40, 40};
    Qt::MouseButtons buttons_;
    Qt::KeyboardModifiers modifiers_;
    // The window that took the press gets the moves and the release too.
    QPointer<QWidget> grabber_;
};
}
