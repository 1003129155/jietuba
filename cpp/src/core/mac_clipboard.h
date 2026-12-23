#pragma once
class QImage;

namespace jietuba::mac {
// Puts image on the clipboard with its resolution, which QClipboard leaves out: without it a capture of a
// dense screen pastes larger than it was on the screen. Main thread only.
bool copy_image(const QImage &image);
}
