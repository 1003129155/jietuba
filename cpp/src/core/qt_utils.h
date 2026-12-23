#pragma once
#include <QImage>
#include <QList>
#include <QMetaObject>
#include <QObject>

class QLayout;
class QWidget;

namespace jietuba {
// Disconnects without warning when the connection is already gone.
inline void safe_disconnect(QMetaObject::Connection &connection) {
    if (connection) QObject::disconnect(connection);
    connection = {};
}
// The image's size in the units of the screen it was taken from.
QSize size_on_screen(const QImage &image);
// The image with a device pixel ratio of 1, for files, the clipboard and recognition, which count pixels.
// The ratio it had goes into its resolution, by which other programs show it as large as it was on screen.
QImage as_pixels(QImage image);
// Widgets in a layout, in layout order.
QList<QWidget *> layout_widgets(QLayout *layout);
// The visible modal window blocking input to widget's window, or nullptr. With
// widget == nullptr this answers for a new parentless top-level window.
QWidget *blocking_modal(QWidget *widget = nullptr);
// Closes this process's open popups (menus, combo lists), submenus included.
void close_active_popups();
}
