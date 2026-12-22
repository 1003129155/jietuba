#pragma once
#include "clipboard/core/models.h"
#include "core/text_file.h"
#include <QImage>
#include <QList>
#include <QPoint>
#include <QStringList>
#include <functional>
#include <optional>

class QWidget;
namespace jietuba {
class PinWindow;
}

// Pins from the clipboard: a history item, what the system clipboard holds, or the newest image in history.
// The pin settings choose what the hotkey takes and whether text keeps its formatting.
namespace jietuba::clipboard {
class ClipboardController;
class ClipboardManager;

// get_item comes from the controller in the clipboard window and from the manager on the
// global hotkey path, which has no window. center, when given, is where the pin is centred
// (global coordinates); otherwise the centre of the screen. A file item, and path text while
// any of its paths exists, pins as its files would from the clipboard.
bool create_pin_from_clipboard_item(qint64 item_id, ClipboardController *controller, QWidget *clipboard_window = nullptr,
                                    std::optional<QPoint> center = std::nullopt);
bool create_pin_from_clipboard_item(qint64 item_id, ClipboardManager *manager, QWidget *clipboard_window = nullptr, std::optional<QPoint> center = std::nullopt);
// The pin that shows image: one already open when repeats are pointed out, else a new one. Null when the
// image is null or the user declined a small pin.
PinWindow *pin_image(const QImage &image, QWidget *clipboard_window = nullptr, std::optional<QPoint> center = std::nullopt);
// Both paths end here, so placement and the working set trim live in one place.
bool create_pin_from_image(const QImage &image, QWidget *clipboard_window = nullptr, std::optional<QPoint> center = std::nullopt);
// A pin per image and per text of items, in their order, and their files as the pin hotkey pins
// copied files: a pin per picture file, the rest together on one card that opens first. Path text
// counts as files while any of its paths exists. Pins step down and right from center. False when
// none of them can be pinned.
bool create_pins_from_clipboard_items(const QList<ClipboardItem> &items, QWidget *clipboard_window = nullptr, std::optional<QPoint> center = std::nullopt);
// A text-only pin, formatted as in html unless the settings turn formatting off; false for blank text.
bool create_pin_from_text(const QString &text, const QString &html, QWidget *clipboard_window = nullptr, std::optional<QPoint> center = std::nullopt);
// The files an Explorer menu entry handed over, at origin and stepping down and right from it: a pin per
// picture file (animations play) and per text file, in order. Files that are none of these or no longer
// exist are skipped; a toast says so when nothing is left to pin. False then. A text file is read up to
// text_limit bytes; a longer one ends with a note that it was cut.
bool pin_explorer_files(const QStringList &files, const QPoint &origin, qint64 text_limit = TEXT_FILE_LIMIT);
// Pins what the system clipboard holds, the first kind found of: PNG data, a bitmap, copied files
// (a pin per picture file, animations playing, the rest as cards), text. With none of them and
// no copied files, the newest image in history. The settings can leave out images, text or files.
// Pictures decode off the UI thread and pin as they are ready. False when there is nothing to
// pin; declining to pin many pictures at once counts as handled.
bool pin_latest_clipboard_image(std::optional<QPoint> center = std::nullopt);
}
