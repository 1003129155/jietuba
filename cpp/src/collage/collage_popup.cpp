#include "collage/collage_popup.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/motion.h"
#include <QCursor>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QPainter>
#include <QScreen>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace jietuba {
namespace {
constexpr int SHADOW = 20;
constexpr int PADDING = 14;
constexpr int RADIUS = 10;
constexpr int GAP = 4;
// 点按钮收起弹层和随后重放给按钮的那次按下，相隔不会超过这么久。
constexpr int SAME_CLICK_MS = 500;
}

QColor collage_accent(const QWidget *widget, double value) {
    // 共用的强调色偏灰，用在画布上不够醒目：沿用它的色相，把饱和度提上去。
    return QColor::fromHsvF(css_color(ui_tokens(widget).accent_strong).hueF(), 0.76f, float(value));
}

QColor collage_checked_fill(const QWidget *widget) {
    QColor fill = collage_accent(widget);
    fill.setAlpha(ui_tokens(widget).is_dark() ? 90 : 40);
    return fill;
}

void style_collage_tool(QToolButton *button) {
    const auto &t = ui_tokens(button);
    button->setStyleSheet(QString("QToolButton { border: none; border-radius: %1px; background: transparent; color: %2; } "
                                  "QToolButton:hover { background: %3; } QToolButton:checked { background: %4; } QToolButton:disabled { color: %5; }")
                              .arg(dialog_scaled(6)).arg(t.fg_muted, t.item_hover, collage_checked_fill(button).name(QColor::HexArgb), t.fg_disabled));
}

QColor collage_stage_color(const QWidget *widget) {
    const auto &t = ui_tokens(widget);
    return css_color(t.page_background).darker(t.is_dark() ? 125 : 104);
}

QPixmap collage_checker(int cell) {
    QPixmap pixmap(cell * 2, cell * 2);
    pixmap.fill(Qt::white);
    QPainter painter(&pixmap);
    const QColor grey = QColor::fromRgb(220, 220, 220);
    painter.fillRect(0, 0, cell, cell, grey);
    painter.fillRect(cell, cell, cell, cell, grey);
    return pixmap;
}

void paint_soft_shadow(QPainter &painter, const QRectF &panel, double radius, double spread, bool dark) {
    constexpr int LAYERS = 16;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    QColor shade(Qt::black);
    shade.setAlpha(dark ? 6 : 2);
    painter.setBrush(shade);
    // 越靠近面板圈越密，颜色由深到浅过渡，外缘看不出边。
    for (int i = LAYERS; i >= 1; --i) {
        const double out = spread * std::pow(double(i) / LAYERS, 1.6);
        painter.drawRoundedRect(panel.adjusted(-out, -out, out, out).translated(0, spread * 0.2), radius + out, radius + out);
    }
    painter.restore();
}

CollagePopup::CollagePopup(QWidget *parent) : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint) {
    setAttribute(Qt::WA_TranslucentBackground, true);
    setProperty(motion::POPUP_FADE_PROPERTY, true);
    auto *layout = new QVBoxLayout(this);
    const int edge = dialog_scaled(SHADOW + PADDING);
    layout->setContentsMargins(edge, edge, edge, edge);
    layout->setSizeConstraint(QLayout::SetFixedSize);
    body_ = new QWidget(this);
    layout->addWidget(body_);
}

void CollagePopup::prepare() {
    // 弹层是单独的窗口，赶不上主窗口的缩放配置，每次打开都重配。
    scale_dialog_font(*this);
    configure_dialog_controls(*this);
    layout()->activate();
    adjustSize();
}

QRect CollagePopup::panel_geometry() const {
    const int shadow = dialog_scaled(SHADOW);
    return geometry().adjusted(shadow, shadow, -shadow, -shadow);
}

void CollagePopup::show_at(QPoint panel_top_left, const QRect &anchor) {
    auto *screen = QGuiApplication::screenAt(anchor.center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    const int shadow = dialog_scaled(SHADOW);
    const QSize panel = size() - QSize(2 * shadow, 2 * shadow);
    if (screen) {
        const QRect area = screen->availableGeometry();
        panel_top_left.setX(std::clamp(panel_top_left.x(), area.left(), std::max(area.left(), area.right() + 1 - panel.width())));
        panel_top_left.setY(std::clamp(panel_top_left.y(), area.top(), std::max(area.top(), area.bottom() + 1 - panel.height())));
    }
    move(panel_top_left - QPoint(shadow, shadow));
    show();
}

void CollagePopup::popup_below(QWidget *anchor) {
    anchor_ = anchor;
    prepare();
    const QRect box(anchor->mapToGlobal(QPoint(0, 0)), anchor->size());
    const int panel_height = height() - 2 * dialog_scaled(SHADOW);
    QPoint at(box.left(), box.bottom() + 1 + dialog_scaled(GAP));
    auto *screen = QGuiApplication::screenAt(box.center());
    if (screen && at.y() + panel_height > screen->availableGeometry().bottom() && box.top() - dialog_scaled(GAP) - panel_height >= screen->availableGeometry().top())
        at.setY(box.top() - dialog_scaled(GAP) - panel_height);
    show_at(at, box);
}

void CollagePopup::popup_beside(QWidget *anchor) {
    anchor_ = anchor;
    prepare();
    const QRect box(anchor->mapToGlobal(QPoint(0, 0)), anchor->size());
    const int panel_height = height() - 2 * dialog_scaled(SHADOW);
    show_at(QPoint(box.right() + 1 + 3 * dialog_scaled(GAP), box.bottom() + 1 - panel_height), box);
}

bool CollagePopup::take_closed_by(const QWidget *anchor) {
    const bool same = closed_by_anchor_ && anchor_ == anchor && !isVisible() && closed_.isValid() && closed_.elapsed() <= SAME_CLICK_MS;
    closed_by_anchor_ = false;
    return same;
}

void CollagePopup::refit() {
    layout()->activate();
    adjustSize();
}

void CollagePopup::keyPressEvent(QKeyEvent *event) {
    if (!enter_in_number_box(this, event)) QFrame::keyPressEvent(event);
}

void CollagePopup::hideEvent(QHideEvent *event) {
    QFrame::hideEvent(event);
    closed_.start();
    closed_by_anchor_ = anchor_ && (QGuiApplication::mouseButtons() & Qt::LeftButton) && QRect(anchor_->mapToGlobal(QPoint(0, 0)), anchor_->size()).contains(QCursor::pos());
    emit closed();
}

void CollagePopup::paintEvent(QPaintEvent *) {
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const int shadow = dialog_scaled(SHADOW);
    const QRectF panel = QRectF(rect()).adjusted(shadow, shadow, -shadow, -shadow);
    const double radius = dialog_scaled_f(RADIUS);
    paint_soft_shadow(painter, panel, radius, shadow * 0.8, t.is_dark());
    painter.setPen(QPen(css_color(t.card_border), 1.0));
    painter.setBrush(css_color(t.popup_background));
    painter.drawRoundedRect(panel.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
}
}
