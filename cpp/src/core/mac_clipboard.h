#pragma once
#include <QString>
#include <functional>

class QImage;

namespace jietuba::mac {
// Puts image on the clipboard as PNG and TIFF with its resolution, which QClipboard leaves out: without it
// a capture of a dense screen pastes larger than it was on the screen. file, called once the picture is
// encoded, names the image's file to go along; empty for none. Safe on any thread.
bool copy_image(const QImage &image, const std::function<QString()> &file = {});

// Hold one while using the general pasteboard: the clipboard history reads it on its own thread, and the one
// object there is breaks when two threads use it at once.
class PasteboardTurn {
public:
    PasteboardTurn();
    ~PasteboardTurn();
    PasteboardTurn(const PasteboardTurn &) = delete;
    PasteboardTurn &operator=(const PasteboardTurn &) = delete;

private:
    bool held_;
};
}
