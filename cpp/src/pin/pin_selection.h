#pragma once
#include <QList>
#include <QPointer>

namespace jietuba {
class PinWindow;

// The pins picked with Ctrl+click, which move, close and go to the collage together; each shows a checked
// corner. A plain click, or a press on any other pin, ends the selection. UI thread only.
class PinSelection {
public:
    static PinSelection &instance();
    // In the order they were picked.
    QList<PinWindow *> pins() const;
    bool contains(const PinWindow *pin) const;
    bool is_empty() const { return pins().isEmpty(); }
    void toggle(PinWindow *pin);
    // False when nothing was selected.
    bool clear();
    // For a pin that is closing.
    void remove(PinWindow *pin);
private:
    QList<QPointer<PinWindow>> pins_;
};
}
