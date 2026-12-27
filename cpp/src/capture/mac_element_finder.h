#pragma once
#include "capture/msaa_element_finder.h"
#include <QRect>
#include <QString>

// The controls of other programs on macOS, read through the accessibility interface. Rects are screen points.
namespace jietuba::mac {
struct ElementTarget {
    // 0 for a window whose controls are not read: our own, or without the Accessibility permission.
    int pid = 0;
    // The executable's file name.
    QString program;
    std::array<int, 4> window{};
};
// The bar of the Dock process, empty when it cannot be read. Safe on any thread.
QRect dock_bar(int pid);
// The program to ask about the window of that number. Safe on any thread.
ElementTarget element_target(quintptr window);
// The levels under the point, innermost first. timed_out: the program did not answer. Not on the GUI thread;
// every call to the program has a timeout.
std::vector<MSAAElementSnapshot> read_elements(const ElementTarget &target, int x, int y, bool &timed_out);
// Programs that build their control tree only on request are asked while a session is open, and told to
// drop it again once the last one ends. Safe on any thread; returns at once.
void begin_element_session();
void end_element_session();
}
