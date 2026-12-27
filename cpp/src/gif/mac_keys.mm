#include "gif/mac_keys.h"
#include <algorithm>
#include <iterator>
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

namespace jietuba::mac {
namespace {
class Layout {
public:
    // The layout in use, or the one that types Latin letters next to it.
    explicit Layout(bool latin) : source_(latin ? TISCopyCurrentASCIICapableKeyboardLayoutInputSource() : TISCopyCurrentKeyboardLayoutInputSource()) {
        if (source_) data_ = static_cast<CFDataRef>(TISGetInputSourceProperty(source_, kTISPropertyUnicodeKeyLayoutData));
    }
    ~Layout() {
        if (source_) CFRelease(source_);
    }
    Layout(const Layout &) = delete;
    Layout &operator=(const Layout &) = delete;

    // dead carries the accent of a dead key on to the next one.
    QString translate(int code, UInt16 action, UInt32 modifiers, OptionBits options, UInt32 &dead) const {
        if (!data_ || code < 0) return {};
        UniChar text[8] = {};
        UniCharCount length = 0;
        const auto status = UCKeyTranslate(reinterpret_cast<const UCKeyboardLayout *>(CFDataGetBytePtr(data_)), static_cast<UInt16>(code), action, (modifiers >> 8) & 0xFF,
                                           LMGetKbdType(), options, &dead, std::size(text), &length, text);
        return status == noErr ? QString(reinterpret_cast<const QChar *>(text), static_cast<qsizetype>(length)) : QString();
    }

private:
    TISInputSourceRef source_;
    CFDataRef data_ = nullptr;
};

// Keys without text type control characters or, as the arrows do, characters of the private use area.
bool is_text(const QString &text) {
    return std::all_of(text.begin(), text.end(), [](QChar c) { return (c.isPrint() || c.isSurrogate()) && c.category() != QChar::Other_PrivateUse; });
}
}

TypedKey typed_by_key(int code, bool shift, bool option, bool caps_lock) {
    @autoreleasepool {
        const Layout layout(false);
        const UInt32 modifiers = (shift ? shiftKey : 0) | (option ? optionKey : 0) | (caps_lock ? alphaLock : 0);
        UInt32 dead = 0;
        QString text = layout.translate(code, kUCKeyActionDown, modifiers, 0, dead);
        const bool accent = text.isEmpty() && dead;
        // Space types the accent alone.
        if (accent) text = layout.translate(kVK_Space, kUCKeyActionDown, 0, 0, dead);
        // Option with Space, which types a space that looks the same, is a shortcut rather.
        if (!is_text(text) || (option && text.trimmed().isEmpty())) return {};
        return {text, accent};
    }
}

QString key_character(int code, bool command) {
    @autoreleasepool {
        QString other;
        for (const bool latin : {false, true}) {
            UInt32 dead = 0;
            const QString text = Layout(latin).translate(code, kUCKeyActionDisplay, command ? cmdKey : 0, kUCKeyTranslateNoDeadKeysMask, dead);
            if (text.trimmed().isEmpty() || !is_text(text)) continue;
            // Some letters, such as the German sharp s, become two.
            const QString upper = text.toUpper().size() == text.size() ? text.toUpper() : text;
            // Shortcuts are written in Latin letters, whatever script the keyboard types.
            if (std::all_of(upper.begin(), upper.end(), [](QChar c) { return !c.isLetter() || c.script() == QChar::Script_Latin; })) return upper;
            if (other.isEmpty()) other = upper;
        }
        return other;
    }
}

bool caps_lock_on() { return CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskAlphaShift; }

bool own_program_has_keys() { return NSApp.active; }

bool keys_withheld() { return IsSecureEventInputEnabled(); }
}
