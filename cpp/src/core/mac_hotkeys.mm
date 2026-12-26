#include "core/mac_hotkeys.h"
#include "core/global_hotkey.h"
#include <map>
#include <optional>
#include <utility>
#include <vector>
#import <Carbon/Carbon.h>
#import <Foundation/Foundation.h>

namespace jietuba::mac {
namespace {
constexpr OSType SIGNATURE = 'jtba';

// Keys at the same place in every keyboard layout.
constexpr std::pair<int, int> FIXED_KEYS[] = {
    {0x08, kVK_Delete}, {0x09, kVK_Tab}, {0x0C, kVK_ANSI_KeypadClear}, {0x0D, kVK_Return}, {0x1B, kVK_Escape}, {0x20, kVK_Space},
    {0x21, kVK_PageUp}, {0x22, kVK_PageDown}, {0x23, kVK_End}, {0x24, kVK_Home},
    {0x25, kVK_LeftArrow}, {0x26, kVK_UpArrow}, {0x27, kVK_RightArrow}, {0x28, kVK_DownArrow},
    {0x2D, kVK_Help}, {global_hotkey::VK_DELETE, kVK_ForwardDelete},
    {0x70, kVK_F1}, {0x71, kVK_F2}, {0x72, kVK_F3}, {0x73, kVK_F4}, {0x74, kVK_F5}, {0x75, kVK_F6}, {0x76, kVK_F7},
    {0x77, kVK_F8}, {0x78, kVK_F9}, {0x79, kVK_F10}, {0x7A, kVK_F11}, {0x7B, kVK_F12}, {0x7C, kVK_F13}, {0x7D, kVK_F14},
    {0x7E, kVK_F15}, {0x7F, kVK_F16}, {0x80, kVK_F17}, {0x81, kVK_F18}, {0x82, kVK_F19}, {0x83, kVK_F20},
};

struct CharacterKey {
    int vk;
    char character;
    int us_code;
};

// Keys known by what they type, with their place in the US layout.
constexpr CharacterKey CHARACTER_KEYS[] = {
    {'A', 'a', kVK_ANSI_A}, {'B', 'b', kVK_ANSI_B}, {'C', 'c', kVK_ANSI_C}, {'D', 'd', kVK_ANSI_D}, {'E', 'e', kVK_ANSI_E}, {'F', 'f', kVK_ANSI_F},
    {'G', 'g', kVK_ANSI_G}, {'H', 'h', kVK_ANSI_H}, {'I', 'i', kVK_ANSI_I}, {'J', 'j', kVK_ANSI_J}, {'K', 'k', kVK_ANSI_K}, {'L', 'l', kVK_ANSI_L},
    {'M', 'm', kVK_ANSI_M}, {'N', 'n', kVK_ANSI_N}, {'O', 'o', kVK_ANSI_O}, {'P', 'p', kVK_ANSI_P}, {'Q', 'q', kVK_ANSI_Q}, {'R', 'r', kVK_ANSI_R},
    {'S', 's', kVK_ANSI_S}, {'T', 't', kVK_ANSI_T}, {'U', 'u', kVK_ANSI_U}, {'V', 'v', kVK_ANSI_V}, {'W', 'w', kVK_ANSI_W}, {'X', 'x', kVK_ANSI_X},
    {'Y', 'y', kVK_ANSI_Y}, {'Z', 'z', kVK_ANSI_Z},
    {'0', '0', kVK_ANSI_0}, {'1', '1', kVK_ANSI_1}, {'2', '2', kVK_ANSI_2}, {'3', '3', kVK_ANSI_3}, {'4', '4', kVK_ANSI_4},
    {'5', '5', kVK_ANSI_5}, {'6', '6', kVK_ANSI_6}, {'7', '7', kVK_ANSI_7}, {'8', '8', kVK_ANSI_8}, {'9', '9', kVK_ANSI_9},
    {0xBA, ';', kVK_ANSI_Semicolon}, {0xBB, '=', kVK_ANSI_Equal}, {0xBC, ',', kVK_ANSI_Comma}, {0xBD, '-', kVK_ANSI_Minus},
    {0xBE, '.', kVK_ANSI_Period}, {0xBF, '/', kVK_ANSI_Slash}, {0xC0, '`', kVK_ANSI_Grave}, {0xDB, '[', kVK_ANSI_LeftBracket},
    {0xDC, '\\', kVK_ANSI_Backslash}, {0xDD, ']', kVK_ANSI_RightBracket}, {0xDE, '\'', kVK_ANSI_Quote},
};

// The keyboard layout in use, or the Latin one behind an input method or another script.
class Layout {
public:
    Layout() : source_(TISCopyCurrentASCIICapableKeyboardLayoutInputSource()) {
        if (source_) data_ = static_cast<CFDataRef>(TISGetInputSourceProperty(source_, kTISPropertyUnicodeKeyLayoutData));
    }
    ~Layout() {
        if (source_) CFRelease(source_);
    }
    Layout(const Layout &) = delete;
    Layout &operator=(const Layout &) = delete;

    // What the key types with nothing held; 0 for more than one character.
    UniChar typed_by(int code) const {
        if (!data_) return 0;
        UInt32 dead_keys = 0;
        UniChar text[4];
        UniCharCount length = 0;
        const auto status = UCKeyTranslate(reinterpret_cast<const UCKeyboardLayout *>(CFDataGetBytePtr(data_)), static_cast<UInt16>(code), kUCKeyActionDisplay, 0,
                                           LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask, &dead_keys, std::size(text), &length, text);
        return status == noErr && length == 1 ? text[0] : 0;
    }

private:
    TISInputSourceRef source_;
    CFDataRef data_ = nullptr;
};

std::optional<UInt32> key_code(int vk) {
    for (const auto &[key, code] : FIXED_KEYS)
        if (key == vk) return code;
    for (const auto &key : CHARACTER_KEYS) {
        if (key.vk != vk) continue;
        const Layout layout;
        for (int code = 0; code <= kVK_ANSI_Grave; ++code)
            if (layout.typed_by(code) == key.character) return code;
        // Typed only with Shift in this layout, as the digits of a French one.
        return key.us_code;
    }
    return std::nullopt;
}

UInt32 carbon_modifiers(int mods) {
    UInt32 result = 0;
    if (mods & global_hotkey::MOD_CONTROL) result |= cmdKey;
    if (mods & global_hotkey::MOD_WIN) result |= controlKey;
    if (mods & global_hotkey::MOD_ALT) result |= optionKey;
    if (mods & global_hotkey::MOD_SHIFT) result |= shiftKey;
    return result;
}

struct Hotkey {
    int mods;
    int vk;
    UInt32 code;
    EventHotKeyRef ref;
};

std::map<int, Hotkey> &registered() {
    static std::map<int, Hotkey> hotkeys;
    return hotkeys;
}

std::function<void(int)> &hotkey_handler() {
    static std::function<void(int)> handler;
    return handler;
}

EventHotKeyRef take(int id, int mods, UInt32 code) {
    EventHotKeyRef ref = nullptr;
    const EventHotKeyID key{SIGNATURE, static_cast<UInt32>(id)};
    return RegisterEventHotKey(code, carbon_modifiers(mods), key, GetEventDispatcherTarget(), kEventHotKeyExclusive, &ref) == noErr ? ref : nullptr;
}

void release(EventHotKeyRef ref) {
    if (ref) UnregisterEventHotKey(ref);
}

OSStatus on_pressed(EventHandlerCallRef, EventRef event, void *) {
    EventHotKeyID key{};
    const auto status = GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(key), nullptr, &key);
    if (status != noErr || key.signature != SIGNATURE) return eventNotHandledErr;
    if (hotkey_handler()) hotkey_handler()(static_cast<int>(key.id));
    return noErr;
}

// The system holds a place on the keyboard, not the character there.
void follow_layout(CFNotificationCenterRef, void *, CFNotificationName, const void *, CFDictionaryRef) {
    std::vector<std::pair<int, Hotkey *>> moved;
    for (auto &[id, hotkey] : registered()) {
        const auto code = key_code(hotkey.vk);
        if (!code || *code == hotkey.code) continue;
        release(std::exchange(hotkey.ref, nullptr));
        hotkey.code = *code;
        moved.emplace_back(id, &hotkey);
    }
    // All released first: two hotkeys may have traded places.
    for (auto &[id, hotkey] : moved) hotkey->ref = take(id, hotkey->mods, hotkey->code);
}

void install_handlers() {
    static const bool installed = [] {
        const EventTypeSpec pressed{kEventClassKeyboard, kEventHotKeyPressed};
        InstallEventHandler(GetEventDispatcherTarget(), on_pressed, 1, &pressed, nullptr, nullptr);
        // Delivered at once: other notifications wait until the program is in front.
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), nullptr, follow_layout, kTISNotifySelectedKeyboardInputSourceChanged, nullptr,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
        return true;
    }();
    Q_UNUSED(installed);
}
}

bool register_hotkey(int id, int mods, int vk) {
    const auto code = key_code(vk);
    if (!code) return false;
    install_handlers();
    unregister_hotkey(id);
    const auto ref = take(id, mods, *code);
    if (!ref) return false;
    registered()[id] = {mods, vk, *code, ref};
    return true;
}

void unregister_hotkey(int id) {
    const auto it = registered().find(id);
    if (it == registered().end()) return;
    release(it->second.ref);
    registered().erase(it);
}

void set_hotkey_handler(std::function<void(int)> handler) { hotkey_handler() = std::move(handler); }

bool has_key(int vk) { return key_code(vk).has_value(); }

bool system_uses_hotkey(int mods, int vk) {
    const auto code = key_code(vk);
    if (!code) return false;
    // Dashboard keeps F12 in the table on systems that no longer have it.
    if (*code == kVK_F12 && !(mods & (global_hotkey::MOD_CONTROL | global_hotkey::MOD_ALT | global_hotkey::MOD_WIN))) return false;
    CFArrayRef table = nullptr;
    if (CopySymbolicHotKeys(&table) != noErr) return false;
    const UInt32 wanted = carbon_modifiers(mods);
    // These keys carry the Fn flag themselves; on another key it is one more modifier to hold.
    const bool has_fn_flag = global_hotkey::is_function_key(vk) || (0x21 <= vk && vk <= 0x28) || vk == 0x2D || vk == global_hotkey::VK_DELETE;
    for (NSDictionary *key in (NSArray *)CFBridgingRelease(table)) {
        if (![key[(__bridge NSString *)kHISymbolicHotKeyEnabled] boolValue]) continue;
        if ([key[(__bridge NSString *)kHISymbolicHotKeyCode] unsignedIntValue] != *code) continue;
        const UInt32 used = [key[(__bridge NSString *)kHISymbolicHotKeyModifiers] unsignedIntValue];
        if (used == wanted || (has_fn_flag && (used & ~UInt32(kEventKeyModifierFnMask)) == wanted)) return true;
    }
    return false;
}

int virtual_key(quint32 key_code) {
    for (const auto &[key, code] : FIXED_KEYS)
        if (quint32(code) == key_code) return key;
    if (key_code <= kVK_ANSI_Grave) {
        const auto typed = Layout().typed_by(static_cast<int>(key_code));
        for (const auto &key : CHARACTER_KEYS)
            if (typed == key.character) return key.vk;
    }
    for (const auto &key : CHARACTER_KEYS)
        if (quint32(key.us_code) == key_code) return key.vk;
    return 0;
}
}
