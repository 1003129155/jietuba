#include "ui/fluent_lite/segmented.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/theme.h"
#include "ui/motion.h"
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QSignalBlocker>

namespace jietuba {
namespace {
int bold_text_width(const QString &text, int pixel_size) {
    QFont font;
    font.setFamilies(FONT_FAMILIES());
    font.setPixelSize(dialog_scaled(pixel_size));
    font.setWeight(QFont::DemiBold);
    return QFontMetrics(font).horizontalAdvance(text);
}

struct Metrics {
    int font, pad_v, pad_h, inset;
    int radius() const { return 4; }
};
Metrics metrics(bool large, bool compact, int compact_padding) {
    if (large) return {14, 7, 20, 3};
    return compact ? Metrics{12, 2, compact_padding, 2} : Metrics{12, 4, 14, 3};
}
}

SegmentedWidget::SegmentedWidget(QWidget *parent) : QWidget(parent), indicator_(ACCENT), group_(new QButtonGroup(this)), layout_(new QHBoxLayout(this)) {
    group_->setExclusive(true);
    slide_anim_.setEasingCurve(motion::decelerate());
    connect(&slide_anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        slide_ = value.toDouble();
        update();
    });
    _apply_theme();
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { _apply_theme(); });
}

QString SegmentedWidget::style() const {
    const auto &t = ui_tokens(this);
    const auto m = metrics(large_, compact_, compact_padding_);
    return QString(R"(
            QPushButton { padding: %1px %2px; color: %3; background: transparent;
                border: none; border-radius: %4px; font: %5px %6; }
            QPushButton:hover { color: %7; background: %8; }
            QPushButton:checked { color: %9; background: transparent; font-weight: 600; }
            QPushButton:disabled { color: %10; }
        )").arg(dialog_scaled(m.pad_v)).arg(dialog_scaled(m.pad_h)).arg(t.fg_muted).arg(dialog_scaled(m.radius())).arg(dialog_scaled(m.font))
        .arg(FONT_FAMILY, t.fg, t.item_hover, t.fg, t.fg_disabled);
}

QRectF SegmentedWidget::thumbRect() const {
    const auto *button = items_.value(current_);
    if (!button) return {};
    const QRectF to(button->geometry());
    if (slide_ >= 1) return to;
    const auto mix = [this](double from, double end) { return from + (end - from) * slide_; };
    return QRectF(mix(slide_from_.x(), to.x()), mix(slide_from_.y(), to.y()), mix(slide_from_.width(), to.width()), mix(slide_from_.height(), to.height()));
}

void SegmentedWidget::paintEvent(QPaintEvent *) {
    const QRectF thumb = thumbRect();
    if (thumb.isEmpty()) return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    const auto &t = ui_tokens(this);
    painter.setBrush(css_color(!isEnabled() ? t.control_pressed : t.is_dark() ? "rgba(255, 255, 255, 0.1)" : "#FFFFFF"));
    const double radius = dialog_scaled(metrics(large_, compact_, compact_padding_).radius());
    painter.drawRoundedRect(thumb, radius, radius);
}

void SegmentedWidget::_apply_theme() {
    const auto &t = ui_tokens(this);
    const auto m = metrics(large_, compact_, compact_padding_);
    const int inset = dialog_scaled(m.inset);
    layout_->setContentsMargins(inset, inset, inset, inset);
    layout_->setSpacing(inset);
    set_own_style(this, QString("background: %1; border: 1px solid %2; border-radius: %3px;")
                            .arg(floating_ ? t.popup_hover : t.control, t.control_border)
                            .arg(dialog_scaled(m.radius() + m.inset)));
    for (auto *button : items_) apply_style_sheet(button, style());
}

void SegmentedWidget::setFloating(bool floating) {
    if (floating_ == floating) return;
    floating_ = floating;
    // A QWidget subclass paints its style sheet background only with this attribute.
    setAttribute(Qt::WA_StyledBackground, floating);
    _apply_theme();
}

void SegmentedWidget::setLarge(bool large) {
    if (large_ == large) return;
    large_ = large;
    _apply_theme();
    refresh_items();
}

void SegmentedWidget::setCompact(bool compact, int horizontal_padding) {
    if (compact_ == compact && compact_padding_ == horizontal_padding) return;
    compact_ = compact;
    compact_padding_ = horizontal_padding;
    _apply_theme();
    refresh_items();
}

void SegmentedWidget::refresh_items() {
    const auto m = metrics(large_, compact_, compact_padding_);
    for (auto *button : items_) button->setMinimumWidth(bold_text_width(button->text(), m.font) + 2 * dialog_scaled(m.pad_h) + 2);
}

void SegmentedWidget::addItem(const QString &route_key, const QString &text, std::function<void()> on_click) {
    insertItem(static_cast<int>(items_.size()), route_key, text, std::move(on_click));
}

void SegmentedWidget::insertItem(int index, const QString &route_key, const QString &text, std::function<void()> on_click) {
    auto *button = new QPushButton(text, this);
    button->setCheckable(true);
    apply_style_sheet(button, style());
    // The checked item is bold; measure it bold so the text is not clipped.
    const auto m = metrics(large_, compact_, compact_padding_);
    button->setMinimumWidth(bold_text_width(text, m.font) + 2 * dialog_scaled(m.pad_h) + 2);
    connect(button, &QPushButton::clicked, this, [this, route_key] { setCurrentItem(route_key); });
    if (on_click) connect(button, &QPushButton::clicked, this, [on_click] { on_click(); });
    group_->addButton(button);
    layout_->insertWidget(index, button);
    items_[route_key] = button;
    order_.insert(index, route_key);
}

QString SegmentedWidget::itemText(const QString &route_key) const {
    auto *button = items_.value(route_key);
    return button ? button->text() : QString();
}

void SegmentedWidget::setCurrentItem(const QString &route_key) {
    if (!items_.contains(route_key)) return;
    items_[route_key]->setChecked(true);
    if (current_ != route_key) {
        const QRectF from = thumbRect();
        current_ = route_key;
        slide_anim_.stop();
        slide_ = 1;
        const int length = motion::duration(motion::MID_MS);
        if (isVisible() && length > 0 && !from.isEmpty()) {
            slide_from_ = from;
            slide_ = 0;
            {
                const QSignalBlocker quiet(&slide_anim_);
                slide_anim_.setDuration(length);
                slide_anim_.setStartValue(0.0);
                slide_anim_.setEndValue(1.0);
            }
            slide_anim_.start();
        }
        update();
        emit currentItemChanged(route_key);
    }
}
}
