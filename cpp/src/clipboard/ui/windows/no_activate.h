#pragma once
#include "core/shortcut_manager.h"
#include <QByteArray>
#include <QKeyEvent>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class QWidget;

// Showing the clipboard window without taking the focus: the program in front keeps it (a rename
// box stays open, a menu stays up) while the keys the window uses are taken by the input hook.
namespace jietuba::clipboard::no_activate {
// The window in front, which keeps the focus while the clipboard window shows; nullopt when it
// cannot: none, one of this process, the taskbar or desktop, a window that never takes the focus,
// or one running with higher rights, whose keys the hook never sees.
std::optional<quintptr> focus_host();
// Replaces focus_host(); empty restores it.
void set_focus_host_for_test(std::function<std::optional<quintptr>()> probe);
bool is_own_window(quintptr hwnd);
// Adds or removes WS_EX_NOACTIVATE on the native window without recreating it; nothing off Windows.
void set_style(QWidget *window, bool on);
// Activates the window although another program is in front; false when Windows refused.
bool bring_forward(QWidget *window);

// The keys the window takes: typing and navigation keys alone or with Shift, and the given in-app
// bindings, as (modifier names, virtual key).
std::vector<std::pair<QStringList, quint32>> claimed_keys(const QList<KeyBinding> &bindings);
// The key event the window would get with the focus; nullptr for a key it has no name for.
std::unique_ptr<QKeyEvent> key_event(quint32 vk, bool pressed, const QStringList &modifiers, bool repeat);

// WM_MOUSEACTIVATE, answered with mouse_activate_result() so a click does not activate the window.
bool is_mouse_activate(const QByteArray &event_type, void *message);
qintptr mouse_activate_result();

// Calls back after a mouse press on any widget of window, once Qt has moved the focus.
// Watches the whole application while it exists.
class PressFollower : public QObject {
public:
    PressFollower(QWidget *window, std::function<void()> callback);
    ~PressFollower() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QPointer<QWidget> window_;
    std::function<void()> callback_;
};
}
