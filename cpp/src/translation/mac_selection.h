#pragma once
#include <QString>
#include <memory>

// Reading what is selected in the program in front, and borrowing the clipboard to copy it. Implemented in
// mac_selection.mm; needs the accessibility permission.
namespace jietuba::mac {
struct FocusSelection {
    // A password field has the focus: its text is not to be touched.
    bool secure = false;
    QString text;
};
// The selected text of the element with the keyboard in that process. Blocks while it answers, for a
// fraction of a second at most; not for the GUI thread.
FocusSelection focused_selection(qint64 process);

// The clipboard as it was when this was made. GUI thread only.
class PasteboardSnapshot {
public:
    PasteboardSnapshot();
    ~PasteboardSnapshot();
    PasteboardSnapshot(const PasteboardSnapshot &) = delete;
    PasteboardSnapshot &operator=(const PasteboardSnapshot &) = delete;
    // Whether something has been written since.
    bool changed() const;
    // The text there now; empty for none and for copied files.
    QString text() const;
    // Puts back what was there, every item in every format, marked as transient. Leaves the clipboard alone
    // once it may be someone else's: a key or a click since this was made, or a write by this program.
    void restore();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
