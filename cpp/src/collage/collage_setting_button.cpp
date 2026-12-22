#include "collage/collage_setting_button.h"
#include "collage/collage_popup.h"
#include "collage/collage_settings_panel.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QMouseEvent>
#include <QPainter>

namespace jietuba {
namespace {
constexpr int BUTTON_HEIGHT = 34;
constexpr int PADDING = 10;
constexpr int TEXT_GAP = 7;
constexpr int SWATCH = 18;
constexpr int ARROW = 9;
constexpr int RADIUS = 6;
constexpr int OPTION_HEIGHT = 32;
constexpr int OPTION_CHECK = 26;
}

CollageSettingButton::CollageSettingButton(QWidget *parent, bool split) : QAbstractButton(parent), split_(split) {
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(split);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void CollageSettingButton::changed() {
    // 名字和值收起来的那部分放进悬停提示。
    const QString summary = compact_ && !value_.isEmpty() ? name_ + ": " + value_ : QString();
    setToolTip(summary.isEmpty() ? description_ : description_.isEmpty() ? summary : summary + "\n" + description_);
    updateGeometry();
    update();
}

void CollageSettingButton::set_name(const QString &name) {
    if (name_ == name) return;
    name_ = name;
    changed();
}

void CollageSettingButton::set_value(const QString &value) {
    if (value_ == value) return;
    value_ = value;
    changed();
}

void CollageSettingButton::set_background(const collage::Background &background) {
    if (background_ && *background_ == background) return;
    background_ = background;
    changed();
}

void CollageSettingButton::set_compact(bool compact) {
    if (compact_ == compact) return;
    compact_ = compact;
    changed();
}

void CollageSettingButton::set_open(bool open) {
    if (open_ == open) return;
    open_ = open;
    update();
}

void CollageSettingButton::set_description(const QString &text) {
    if (description_ == text) return;
    description_ = text;
    changed();
}

QSize CollageSettingButton::sizeHint() const {
    int width = 2 * dialog_scaled(PADDING) + fontMetrics().horizontalAdvance(name_);
    if (background_) width += dialog_scaled(TEXT_GAP) + dialog_scaled(SWATCH);
    else if (!value_.isEmpty() && !compact_) width += dialog_scaled(TEXT_GAP) + fontMetrics().horizontalAdvance(value_);
    width += dialog_scaled(TEXT_GAP) + dialog_scaled(ARROW);
    return QSize(width + 2, dialog_scaled(BUTTON_HEIGHT));
}

QRect CollageSettingButton::arrow_rect() const {
    const int width = dialog_scaled(PADDING) + dialog_scaled(ARROW) + dialog_scaled(TEXT_GAP) / 2;
    return QRect(this->width() - width, 0, width, height());
}

void CollageSettingButton::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && (!split_ || arrow_rect().contains(event->position().toPoint()))) {
        emit menu_requested();
        event->accept();
        return;
    }
    QAbstractButton::mousePressEvent(event);
}

void CollageSettingButton::mouseMoveEvent(QMouseEvent *event) {
    const bool over = split_ && arrow_rect().contains(event->position().toPoint());
    if (over != over_arrow_) {
        over_arrow_ = over;
        update();
    }
    QAbstractButton::mouseMoveEvent(event);
}

void CollageSettingButton::enterEvent(QEnterEvent *) { update(); }
void CollageSettingButton::leaveEvent(QEvent *) {
    over_arrow_ = false;
    update();
}

void CollageSettingButton::paintEvent(QPaintEvent *) {
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const double radius = dialog_scaled_f(RADIUS);
    const QRectF whole(rect());
    const QRect arrow = arrow_rect();
    if (isEnabled() && (open_ || underMouse())) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(css_color(t.item_hover));
        painter.drawRoundedRect(whole, radius, radius);
        if (isDown() || open_) painter.drawRoundedRect(whole, radius, radius);
        if (split_) {
            if (over_arrow_) painter.drawRoundedRect(QRectF(arrow), radius, radius);
            painter.setPen(QPen(css_color(t.divider), 1.0));
            painter.drawLine(QPointF(arrow.left() - 0.5, height() * 0.25), QPointF(arrow.left() - 0.5, height() * 0.75));
        }
    }
    const bool has_value = background_ || (!value_.isEmpty() && !compact_);
    const QColor strong = css_color(isEnabled() ? t.fg : t.fg_disabled);
    const QColor muted = css_color(isEnabled() ? t.fg_muted : t.fg_disabled);
    int x = dialog_scaled(PADDING);
    const auto draw = [&](const QString &text, const QColor &color) {
        const int width = fontMetrics().horizontalAdvance(text);
        painter.setPen(color);
        painter.drawText(QRect(x, 0, width + 2, height()), Qt::AlignVCenter | Qt::AlignLeft, text);
        x += width + dialog_scaled(TEXT_GAP);
    };
    draw(name_, has_value ? muted : strong);
    if (background_) {
        const double edge = dialog_scaled(SWATCH);
        const QRectF box(x, (height() - edge) / 2, edge, edge);
        if (!isEnabled()) painter.setOpacity(0.5);
        CollageSwatch::paint_fill(painter, box, dialog_scaled_f(4), *background_);
        painter.setPen(QPen(css_color(t.control_border_bottom), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box, dialog_scaled_f(4), dialog_scaled_f(4));
        painter.setOpacity(1.0);
    } else if (has_value) {
        draw(value_, strong);
    }
    const double half = dialog_scaled_f(ARROW) / 2;
    const QPointF center(width() - dialog_scaled(PADDING) - half, height() / 2.0);
    painter.setPen(QPen(muted, dialog_scaled_f(1.4), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawPolyline(QList<QPointF>{center + QPointF(-half * 0.85, -half * 0.45), center + QPointF(0, half * 0.45), center + QPointF(half * 0.85, -half * 0.45)});
}

CollageOptionRow::CollageOptionRow(const QString &text, QWidget *parent) : QAbstractButton(parent) {
    setText(text);
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize CollageOptionRow::sizeHint() const { return QSize(dialog_scaled(OPTION_CHECK) + fontMetrics().horizontalAdvance(text()) + dialog_scaled(PADDING), dialog_scaled(OPTION_HEIGHT)); }

void CollageOptionRow::enterEvent(QEnterEvent *) { update(); }
void CollageOptionRow::leaveEvent(QEvent *) { update(); }

void CollageOptionRow::paintEvent(QPaintEvent *) {
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (underMouse() && isEnabled()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(css_color(t.item_hover));
        painter.drawRoundedRect(QRectF(rect()), dialog_scaled_f(RADIUS), dialog_scaled_f(RADIUS));
    }
    if (isChecked()) {
        painter.setPen(QPen(collage_accent(this), dialog_scaled_f(1.8), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        const QPointF center(dialog_scaled(OPTION_CHECK) / 2.0, height() / 2.0);
        const double unit = dialog_scaled_f(1);
        painter.drawPolyline(QList<QPointF>{center + QPointF(-4.5, 0.2) * unit, center + QPointF(-1.2, 3.5) * unit, center + QPointF(4.8, -3.2) * unit});
    }
    painter.setPen(css_color(isEnabled() ? t.fg : t.fg_disabled));
    painter.drawText(rect().adjusted(dialog_scaled(OPTION_CHECK), 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, text());
}
}
