#pragma once
#include <QImage>
#include <QPoint>
#include <QRect>
#include <QString>
#include <utility>
#include <vector>

// Screen pixels on macOS. Coordinates are screen points; an image holds as many pixels per point as the
// display does and says so in its device pixel ratio. Failures throw std::runtime_error. Safe on any thread.
namespace jietuba::mac {
// The display the pointer is on and its rect.
std::pair<QImage, QRect> capture_pointer_display();
// A region, across displays when it spans several; black where no display is.
QImage capture_region(const QRect &region);
// The pointer now: its picture, empty when it cannot be read, and the screen position of its top-left corner.
std::pair<QImage, QPoint> pointer_image();

struct ScreenWindow {
    quint32 number;
    QRect rect;
    QString title;
};
// The windows on screen, top first, without the desktop, the menu bar, the Dock and what floats above windows.
std::vector<ScreenWindow> windows_on_screen();

// Whether this program may record the screen. The answer stays the same until the program starts again.
bool screen_recording_allowed();
// Puts the program on the system's list for it, which the first time also shows the system's own question,
// and opens that list.
void ask_for_screen_recording();
}
