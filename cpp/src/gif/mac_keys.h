#pragma once
#include <QString>

// What the keys of a Mac type and are called, for recordings that show them. A key is told by its key code.
// Implemented in mac_keys.mm. Main thread only: the system allows its keyboard layouts to be read there alone.
namespace jietuba::mac {
struct TypedKey {
    QString text;
    // A dead key; text is then the accent by itself.
    bool accent = false;
};
// What the key types on the layout in use, that of an input method included; nothing for keys that type no text.
TypedKey typed_by_key(int code, bool shift, bool option, bool caps_lock);
// What is printed on a key that types a character, for a shortcut with or without Command; empty for other keys.
QString key_character(int code, bool command);
bool caps_lock_on();
// Whether keys typed now go to this program, even while another is in front.
bool own_program_has_keys();
// Whether some program has the system keep what is typed from all others, as for a password.
bool keys_withheld();
}
