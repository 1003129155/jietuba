#include "collage/collage_mode_switch.h"
#include "core/i18n.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/motion.h"
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>
#include <algorithm>

namespace jietuba {
namespace {
QString tr_panel(const char *text) { return i18n_tr(text, "CollageSettingsPanel"); }

constexpr int SWITCH_HEIGHT = 34;
constexpr int SWITCH_RADIUS = 8;
constexpr int SWITCH_INSET = 3;
constexpr int ITEM_PADDING = 13;
constexpr int ICON_SIZE = 16;
constexpr int ICON_GAP = 7;

const collage::Mode MODES[] = {collage::Mode::Vertical, collage::Mode::Horizontal, collage::Mode::Free};
}

CollageModeSwitch::CollageModeSwitch(QWidget *parent) : QWidget(parent) {
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    slide_anim_.setEasingCurve(motion::decelerate());
    connect(&slide_anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        slide_ = value.toDouble();
        update();
    });
}

QRectF CollageModeSwitch::thumb_rect() const {
    QRectF rect = item_rect(mode_);
    rect.moveLeft(slide_from_ + (rect.left() - slide_from_) * slide_);
    return rect;
}

void CollageModeSwitch::set_mode(collage::Mode mode) {
    if (mode_ == mode) return;
    slide_from_ = thumb_rect().left();
    mode_ = mode;
    slide_anim_.stop();
    slide_ = 1;
    if (const int length = motion::duration(motion::MID_MS); isVisible() && length > 0) {
        slide_anim_.setDuration(length);
        slide_anim_.setStartValue(0.0);
        slide_anim_.setEndValue(1.0);
        slide_anim_.start();
    }
    update();
}

void CollageModeSwitch::set_compact(bool compact) {
    if (compact_ == compact) return;
    compact_ = compact;
    updateGeometry();
    update();
}

QString CollageModeSwitch::item_text(int index) const {
    switch (MODES[index]) {
    case collage::Mode::Vertical: return tr_panel("Vertical");
    case collage::Mode::Horizontal: return tr_panel("Horizontal");
    case collage::Mode::Free: return tr_panel("Free");
    }
    return {};
}

QIcon CollageModeSwitch::item_icon(int index) const {
    const auto &t = ui_tokens(this);
    static const char *const files[ITEM_COUNT] = {"collage_vertical.svg", "collage_horizontal.svg", "collage_free.svg"};
    return tinted_icon(ResourceManager::get_icon_path(files[index]), MODES[index] == mode_ ? t.fg : t.fg_muted);
}

int CollageModeSwitch::item_width() const {
    const int icon = 2 * dialog_scaled(ITEM_PADDING) + dialog_scaled(ICON_SIZE);
    if (compact_) return icon;
    int widest = 0;
    for (int i = 0; i < ITEM_COUNT; ++i) widest = std::max(widest, fontMetrics().horizontalAdvance(item_text(i)));
    return icon + dialog_scaled(ICON_GAP) + widest;
}

QSize CollageModeSwitch::sizeHint() const { return QSize(ITEM_COUNT * item_width() + 2 * dialog_scaled(SWITCH_INSET), dialog_scaled(SWITCH_HEIGHT)); }

QRect CollageModeSwitch::item_rect(collage::Mode mode) const {
    const int inset = dialog_scaled(SWITCH_INSET);
    const int width = (this->width() - 2 * inset) / ITEM_COUNT;
    for (int i = 0; i < ITEM_COUNT; ++i)
        if (MODES[i] == mode) return QRect(inset + i * width, inset, width, height() - 2 * inset);
    return {};
}

int CollageModeSwitch::item_at(const QPoint &pos) const {
    for (int i = 0; i < ITEM_COUNT; ++i)
        if (item_rect(MODES[i]).contains(pos)) return i;
    return -1;
}

bool CollageModeSwitch::event(QEvent *event) {
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event);
        const int index = compact_ ? item_at(help->pos()) : -1;
        if (index >= 0) QToolTip::showText(help->globalPos(), item_text(index), this, item_rect(MODES[index]));
        else event->ignore();
        return true;
    }
    return QWidget::event(event);
}

void CollageModeSwitch::mousePressEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) return;
    const int index = item_at(event->position().toPoint());
    if (index >= 0) emit mode_requested(MODES[index]);
}

void CollageModeSwitch::mouseMoveEvent(QMouseEvent *event) {
    const int index = item_at(event->position().toPoint());
    if (index == hovered_) return;
    hovered_ = index;
    update();
}

void CollageModeSwitch::leaveEvent(QEvent *) {
    hovered_ = -1;
    update();
}

void CollageModeSwitch::paintEvent(QPaintEvent *) {
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const double radius = dialog_scaled_f(SWITCH_RADIUS);
    const double inner = radius - dialog_scaled_f(SWITCH_INSET);
    painter.setPen(Qt::NoPen);
    painter.setBrush(css_color(t.item_hover));
    painter.drawRoundedRect(QRectF(rect()), radius, radius);
    if (hovered_ >= 0 && MODES[hovered_] != mode_) {
        painter.setBrush(css_color(t.item_hover));
        painter.drawRoundedRect(QRectF(item_rect(MODES[hovered_])), inner, inner);
    }
    painter.setPen(QPen(css_color(t.control_border), 1.0));
    painter.setBrush(css_color(t.popup_background));
    painter.drawRoundedRect(thumb_rect().adjusted(0.5, 0.5, -0.5, -0.5), inner, inner);
    for (int i = 0; i < ITEM_COUNT; ++i) {
        const QRectF box = item_rect(MODES[i]);
        const bool selected = MODES[i] == mode_;
        // 图标和文字作为一组在格子里居中。
        const int icon = dialog_scaled(ICON_SIZE);
        const int text_width = compact_ ? 0 : fontMetrics().horizontalAdvance(item_text(i));
        const int group = compact_ ? icon : icon + dialog_scaled(ICON_GAP) + text_width;
        const int left = int(box.left() + (box.width() - group) / 2);
        item_icon(i).paint(&painter, QRect(left, int(box.center().y() - icon / 2.0 + 0.5), icon, icon));
        if (compact_) continue;
        painter.setPen(css_color(selected ? t.fg : t.fg_muted));
        painter.drawText(QRect(left + icon + dialog_scaled(ICON_GAP), int(box.top()), text_width + 2, int(box.height())), Qt::AlignVCenter | Qt::AlignLeft, item_text(i));
    }
}
}
