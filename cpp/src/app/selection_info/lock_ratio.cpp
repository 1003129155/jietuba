#include "app/selection_info/lock_ratio.h"
#include "canvas/items/selection_item.h"
#include "core/logger.h"
#include <cmath>

namespace jietuba {
LockRatioLogic::LockRatioLogic(SelectionItem *selection_item) : item_(selection_item) { install_hook(); }

void LockRatioLogic::set_enabled(bool enabled, const std::optional<QRectF> &current_rect) {
    enabled_ = enabled;
    if (enabled && current_rect && current_rect->height() > 0) {
        ratio_ = current_rect->width() / current_rect->height();
        log_debug(T("锁定纵横比: ON  ratio={ratio:.4f}", {{"ratio", *ratio_}}), "LockRatio");
    } else {
        ratio_.reset();
        if (!enabled) log_debug(T("锁定纵横比: OFF"), "LockRatio");
    }
}

void LockRatioLogic::install_hook() {
    item_->resize_constraint = [this](const QRectF &rect, const QRectF &, int handle) {
        if (enabled_ && ratio_ && *ratio_ > 0) return constrain(rect, handle);
        return rect;
    };
    installed_ = true;
}

QRectF LockRatioLogic::constrain(const QRectF &rect, int handle) const {
    const double ratio = *ratio_;
    QRectF r(rect);
    // The side that follows lands on whole pixels: a fractional selection is resampled on export
    // and masked a pixel off.
    if (handle == SelectionItem::HANDLE_TOP_LEFT || handle == SelectionItem::HANDLE_TOP_RIGHT || handle == SelectionItem::HANDLE_BOTTOM_LEFT ||
        handle == SelectionItem::HANDLE_BOTTOM_RIGHT) {
        // Corners: width leads; top handles keep the bottom fixed, bottom handles the top.
        const double h = std::round(ratio ? r.width() / ratio : r.height());
        if (handle == SelectionItem::HANDLE_TOP_LEFT || handle == SelectionItem::HANDLE_TOP_RIGHT) r.setTop(r.bottom() - h);
        else r.setBottom(r.top() + h);
    } else if (handle == SelectionItem::HANDLE_LEFT || handle == SelectionItem::HANDLE_RIGHT) {
        // Left/right: width leads, height follows around the centre.
        const double h = std::round(ratio ? r.width() / ratio : r.height());
        const double top = std::round(r.center().y() - h / 2);
        r.setTop(top);
        r.setBottom(top + h);
    } else if (handle == SelectionItem::HANDLE_TOP || handle == SelectionItem::HANDLE_BOTTOM) {
        // Top/bottom: height leads, width follows around the centre.
        const double w = std::round(ratio ? r.height() * ratio : r.width());
        const double left = std::round(r.center().x() - w / 2);
        r.setLeft(left);
        r.setRight(left + w);
    }
    return r;
}

void LockRatioLogic::uninstall() {
    if (installed_) {
        item_->resize_constraint = nullptr;
        installed_ = false;
    }
}
}
