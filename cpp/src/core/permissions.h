#pragma once
#include <functional>

// What the system lets the program do only once the user agrees. Every kind is allowed where the system
// has no such rule.
namespace jietuba::permissions {
enum class Kind { ScreenRecording, Accessibility };

// Never asks. Safe on any thread, and cheap enough to call before each use.
bool allowed(Kind kind);
// allowed(), or else explains to the user what the permission is for and how to give it, and returns
// false. GUI thread, and only from something the user just did.
bool ensure(Kind kind);
// The system's own request, which also lists the program in the settings. GUI thread; returns at once.
void ask_system(Kind kind);
// Opens the page of the system settings that holds the switch.
void open_settings(Kind kind);
// The window that explains; without one ensure() falls back to ask_system() and open_settings().
void set_guide(std::function<void(Kind)> guide);
// Replaces the system's answer; empty restores it.
void set_allowed_for_test(std::function<bool(Kind)> probe);
}
