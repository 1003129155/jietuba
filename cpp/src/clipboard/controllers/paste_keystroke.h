#pragma once
#include "clipboard/controllers/foreground_tracker.h"
#include <QString>
#include <functional>

// Gives focus back to the target window, then presses Ctrl+V. Simulated keys have no
// recipient: they land wherever focus is at that moment, so activation comes first,
// retried on a timer because SetForegroundWindow returning does not mean it happened.
// On macOS the key is Command+V, sent once Command, Control, Option and Shift are all up, and it takes
// the accessibility permission; without it the content stays on the clipboard.
namespace jietuba::clipboard {
// Brings hwnd to the foreground, attaching to its input queue for the call.
bool set_foreground_window(Hwnd hwnd);
// Releases modifiers the user still holds from the hotkey that opened the window.
void release_modifiers();
// Presses Ctrl+V with a short gap between the key events; returns before they are all sent.
void send_ctrl_v();
// Waits for the window just brought to the front to settle, then releases modifiers and presses Ctrl+V.
void press_paste_keys();
// Ends an input method composition in progress in hwnd's thread, as losing the focus would, and keeps the
// input method's mode. Ctrl+V typed into a composition goes to the input method, not to the program.
void end_composition(Hwnd hwnd);
// Activates hwnd and pastes; with no target (closed window) pastes into the current
// foreground unless that is this application. kept_focus: hwnd kept the focus while the
// paste was chosen, so a composition there is ended first.
void paste_to_target(Hwnd hwnd, bool kept_focus = false);
// Hands every paste_to_target call to handler instead of pressing keys; empty restores.
void set_paste_to_target_for_test(std::function<void(Hwnd, bool)> handler);
// Hands every key event (virtual key, key up) to sender instead of the system; empty restores.
void set_key_sender_for_test(std::function<void(unsigned char, bool)> sender);
}
