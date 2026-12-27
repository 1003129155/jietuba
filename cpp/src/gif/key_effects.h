#pragma once
#include "gif/key_tracker.h"
#include "gif/marks.h"
#include <QSize>
#include <functional>

// The pressed keys of a recording as pictures over it.
namespace jietuba {
// What stands on one plate: the caps of a shortcut, pressed count times in a row, or a run of typed text.
struct KeyPlate {
    QStringList caps;
    QString text;
    int count = 1;
    bool only_modifiers = false;
};

// What is shown for a while: up to three plates, the newest last.
struct KeyScene {
    // Milliseconds of the recording.
    qint64 start = 0, end = 0;
    std::vector<KeyPlate> plates;
    double opacity = 1;
};

// Milliseconds the plates stay after the last key was let go, then the fading.
constexpr int KEYS_LINGER_MS = 2000, KEYS_FADE_MS = 200;
constexpr size_t MAX_KEY_PLATES = 3;
constexpr int MAX_TYPED_CHARACTERS = 24;

// The scenes one after the other; fits tells whether plates have room beside each other.
std::vector<KeyScene> key_scenes(const std::vector<KeyStroke> &strokes, const std::function<bool(const std::vector<KeyPlate> &plates)> &fits);

// Drawn in the middle of a picture of this size, near its bottom or top edge. density: how many of its pixels there are to
// one on the screen.
PictureMarks key_effects(const std::vector<KeyStroke> &strokes, const QSize &picture, bool at_top, double density = 1);
}
