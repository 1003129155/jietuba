#pragma once
#include <QtGlobal>
#include <functional>

// Hotkeys the system reports to this program while any other is in front; no permission is needed.
// Implemented in mac_hotkeys.mm. Modifiers and keys are those of core/global_hotkey, named as Qt names
// them here: ctrl is Command, win is Control, alt is Option. GUI thread only.
namespace jietuba::mac {
// False when another program holds the combination or the keyboard has no such key.
bool register_hotkey(int id, int mods, int vk);
void unregister_hotkey(int id);
// Called with the id of a hotkey as it is pressed, from inside the event dispatch.
void set_hotkey_handler(std::function<void(int)> handler);
// Whether a Mac keyboard has the key.
bool has_key(int vk);
// Whether an enabled system shortcut uses the combination. Registering it succeeds all the same, and one
// press then does both.
bool system_uses_hotkey(int mods, int vk);
// The virtual key at a native key code, whatever is held with it; 0 for a key global_hotkey has no name for.
int virtual_key(quint32 key_code);
}
