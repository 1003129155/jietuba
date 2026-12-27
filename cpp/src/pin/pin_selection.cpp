#include "pin/pin_selection.h"
#include "pin/pin_window.h"

namespace jietuba {
PinSelection &PinSelection::instance() {
    static PinSelection selection;
    return selection;
}

QList<PinWindow *> PinSelection::pins() const {
    QList<PinWindow *> found;
    for (const auto &pin : pins_)
        if (pin) found.append(pin);
    return found;
}

bool PinSelection::contains(const PinWindow *pin) const {
    for (const auto &selected : pins_)
        if (selected && selected == pin) return true;
    return false;
}

void PinSelection::toggle(PinWindow *pin) {
    if (contains(pin)) remove(pin);
    else pins_.append(pin);
    pin->image_transform()->refresh_border(pin);
}

bool PinSelection::clear() {
    const auto selected = pins();
    pins_.clear();
    for (auto *pin : selected) pin->image_transform()->refresh_border(pin);
    return !selected.isEmpty();
}

void PinSelection::remove(PinWindow *pin) {
    pins_.removeIf([pin](const QPointer<PinWindow> &selected) { return !selected || selected == pin; });
}
}
