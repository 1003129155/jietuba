#pragma once
#include <QString>
#include <QtGlobal>
#include <functional>
#include <memory>

// The programs in front and the keys sent to them, on macOS. A program is named by its process id.
// Implemented in mac_front_app.mm. Main thread only.
namespace jietuba::mac {
// The program in front; 0 when unknown.
quintptr front_application();
bool application_alive(quintptr pid);
QString application_bundle_id(quintptr pid);
// Whether pasted keys can go to the program: not a background one, and for this program only while
// the user is in one of its ordinary windows.
bool application_takes_keys(quintptr pid);
// Calls back with every program that comes to the front, until the returned handle is destroyed.
std::shared_ptr<void> watch_front_application(std::function<void(quintptr)> callback);
// Brings the program to the front; returns before it is there.
bool activate_application(quintptr pid);
// Over another program in front, gives the keys back to it: a panel of this program that holds them
// stays on screen without them.
void yield_keys();
// Whether Command, Control, Option or Shift is held down.
bool modifiers_held();
// The first key code whose typed text is the character; -1 when no key types it.
inline int key_code_typing(QChar character, const std::function<QString(int)> &typed) {
    // The codes of a keyboard fit in seven bits.
    for (int code = 0; code < 128; ++code)
        if (typed(code) == character) return code;
    return -1;
}
// Presses Command and the letter's key where the keys are now, C or V; false when the events could not be made.
bool post_command_key(QChar letter);
// Calls back on a mouse press in another program's window, until the returned handle is destroyed.
std::shared_ptr<void> watch_outside_press(std::function<void()> callback);
}
