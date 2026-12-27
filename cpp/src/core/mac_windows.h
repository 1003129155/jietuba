#pragma once
#include <QtGlobal>
#include <functional>
#include <memory>
#include <vector>

class QWindow;

// macOS window behaviour Qt has no setting for. Implemented in mac_windows.mm; the rest of the program
// goes through core/platform_utils.
namespace jietuba::mac {
// From now on every window that shows gets the behaviour the program expects of its kind: tool windows
// stay up while another application is in front and on every desktop, topmost ones above the menu bar and
// the Dock, and a window above the one that owns it. A frameless window is resized by its edges only when its
// widget has RESIZES_BY_EDGES, and a dialog that blocks its owner is a window rather than a sheet. Closing the
// window the user typed in gives the keys back to the application it came up over. Controls take the room in
// layouts that they take on Windows. Call once, before the first window shows.
void install_window_behavior();
// Whether this program is the one in front. NSApp.active also says so while a panel of it holds the keys over
// another program.
bool program_in_front();
// Brings the program to the front; false when it was there already.
bool come_forward();
// Gives the front back to the application that had it last, unless a window of the program is about to take it.
void go_back();
// Marks a window that covers the screen for a capture: it also covers open menus. When it hides, the
// application in front before gets the keys back, unless another window of the program took them. Call
// before it shows.
void set_covers_screen(QWindow &window);
// Marks a tool window whose clicks leave the application in front as it is, though they take its keys. With
// takes_keys showing the window takes them too. Call before it shows.
void set_keeps_front(QWindow &window, bool takes_keys);
// Marks a topmost tool window to have a level above the others. Call before it shows.
void set_above_topmost(QWindow &window);
bool set_topmost(quintptr view, bool topmost);
bool set_click_through(quintptr view, bool enabled);
// Whether the mouse goes through the view's window to what is below it.
bool is_click_through(quintptr view);
bool drop_shadow(quintptr view);
void raise_in_place(quintptr view);
// The program's windows on screen, by their views, the front one first.
std::vector<quintptr> views_front_to_back();
// Calls back when the user has dragged an edge of the view's window, until the returned handle is destroyed. The
// view is asked for each time, as showing can replace it.
std::shared_ptr<void> watch_edge_resize(std::function<quintptr()> view, std::function<void()> resized);
bool set_exclude_from_capture(quintptr view, bool exclude);
// The number the system knows the view's window by; 0 without one.
quint32 window_number(quintptr view);
// The window numbers set_exclude_from_capture() holds excluded. Safe on any thread.
std::vector<quint32> windows_excluded_from_capture();
}
