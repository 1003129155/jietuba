#pragma once
#include "gif/cursor_tracker.h"
#include "gif/marks.h"

// The clicks and wheel turns of a recording as pictures over its video.
namespace jietuba {
// A burst follows the pressed cursor and spreads once it is let go; arrows beside the cursor follow the wheel.
PictureMarks click_effects(const std::vector<CursorSample> &samples);
}
