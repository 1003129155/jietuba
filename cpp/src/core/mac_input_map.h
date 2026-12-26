#pragma once
#include "core/input_engine.h"
#include <cstdlib>

// What macOS input events mean to the engine. Plain values only, so it builds and is tested everywhere.
namespace jietuba::input::mac_map {

// Bits of CGEventFlags: the modifier held on either side, and below them which side.
constexpr uint64_t FLAG_SHIFT = 0x20000, FLAG_CONTROL = 0x40000, FLAG_OPTION = 0x80000, FLAG_COMMAND = 0x100000;

struct ModifierKey {
    uint32_t vk;
    uint64_t flag, side, other_side;
};

// Named as global hotkeys name them here: Command is ctrl, Control is win, Option is alt.
constexpr ModifierKey MODIFIER_KEYS[] = {
    {0xA2, FLAG_COMMAND, 0x8, 0x10}, {0xA3, FLAG_COMMAND, 0x10, 0x8},
    {0x5B, FLAG_CONTROL, 0x1, 0x2000}, {0x5C, FLAG_CONTROL, 0x2000, 0x1},
    {0xA4, FLAG_OPTION, 0x20, 0x40}, {0xA5, FLAG_OPTION, 0x40, 0x20},
    {0xA0, FLAG_SHIFT, 0x2, 0x4}, {0xA1, FLAG_SHIFT, 0x4, 0x2},
};

// Events made by programs often name no side: the left one stands for it.
constexpr bool held_by(const ModifierKey &key, uint64_t flags) {
    if (!(flags & key.flag)) return false;
    if (flags & key.side) return true;
    const bool left = key.side < key.other_side;
    return left && !(flags & key.other_side);
}

// The modifier keys down, as the engine was last told. Every event carries the flags, so a release
// nobody reported, as during secure input, is made up for by the next event.
class HeldModifiers {
public:
    bool held(uint32_t vk) const {
        for (size_t i = 0; i < std::size(MODIFIER_KEYS); ++i)
            if (MODIFIER_KEYS[i].vk == vk) return bits_ & (1u << i);
        return false;
    }
    // Calls changed(vk, pressed) for each difference, releases first; held() answers as before the
    // change until the call returns, as the system does while a Windows hook runs.
    template <class Changed>
    void update(uint64_t flags, Changed &&changed) {
        for (const bool pressing : {false, true}) {
            for (size_t i = 0; i < std::size(MODIFIER_KEYS); ++i) {
                const bool now = held_by(MODIFIER_KEYS[i], flags);
                if (now != pressing || now == bool(bits_ & (1u << i))) continue;
                changed(MODIFIER_KEYS[i].vk, now);
                bits_ ^= 1u << i;
            }
        }
    }

private:
    unsigned bits_ = 0;
};

// CGEvent button numbers.
inline std::optional<Button> button_of_number(int64_t number) {
    switch (number) {
    case 0: return Button::Left;
    case 1: return Button::Right;
    case 2: return Button::Middle;
    case 3: return Button::X1;
    case 4: return Button::X2;
    default: return std::nullopt;
    }
}

// Turns scrolling into notches of 120. A wheel moves by lines, each a notch; a trackpad sends a stream
// of point distances, which make one notch for every NOTCH_POINTS.
class ScrollNotches {
public:
    static constexpr int NOTCH_POINTS = 100;
    int32_t wheel(int64_t lines, int64_t points) const {
        if (lines) return static_cast<int32_t>(lines) * 120;
        return points > 0 ? 120 : points < 0 ? -120 : 0;
    }
    int32_t continuous(int64_t points) {
        // A turn back starts over.
        if ((points < 0 && sum_ > 0) || (points > 0 && sum_ < 0)) sum_ = 0;
        sum_ += points;
        const int64_t notches = sum_ / NOTCH_POINTS;
        sum_ -= notches * NOTCH_POINTS;
        return static_cast<int32_t>(notches) * 120;
    }

private:
    int64_t sum_ = 0;
};
}
