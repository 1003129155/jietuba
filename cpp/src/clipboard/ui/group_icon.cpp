#include "clipboard/ui/group_icon.h"
#include "clipboard/core/line_icons.h"
#include "core/resource_manager.h"
#include "core/ui_theme.h"
#include "ui/fluent_lite/theme.h"
#include <QPainter>
#include <QPixmapCache>

namespace jietuba::clipboard {
QPixmap line_icon_pixmap(const QString &icon, int side, const QColor &color, qreal ratio) {
    const QString path = line_icon_path(icon);
    const QString key = QString("group_icon|%1|%2|%3|%4").arg(path).arg(side).arg(color.name(QColor::HexArgb)).arg(ratio);
    QPixmap pixmap;
    if (QPixmapCache::find(key, &pixmap)) return pixmap;
    // Rendered at the device size: a larger copy scaled down blurs the thin strokes.
    const int device_side = qRound(side * ratio);
    pixmap = ResourceManager::get_icon(path, device_side).pixmap(QSize(device_side, device_side), 1.0);
    if (pixmap.isNull()) return pixmap;
    QPainter painter(&pixmap);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(pixmap.rect(), color);
    painter.end();
    pixmap.setDevicePixelRatio(ratio);
    QPixmapCache::insert(key, pixmap);
    return pixmap;
}

void paint_line_icon(QPainter *painter, const QRectF &box, int side, const QString &icon, const QColor &color) {
    const QPixmap pixmap = line_icon_pixmap(icon, side, color, painter->device()->devicePixelRatioF());
    // Whole pixels keep the strokes sharp.
    painter->drawPixmap(QPoint(qRound(box.center().x() - side / 2.0), qRound(box.center().y() - side / 2.0)), pixmap);
}

QIcon group_menu_icon(const QString &icon, int side, const QColor &color, qreal ratio) {
    if (is_line_icon(icon)) return QIcon(line_icon_pixmap(icon, side, color, ratio));
    QPixmap pixmap(QSize(side, side) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QFont font;
    font.setPixelSize(qRound(side * 0.8));
    QPainter painter(&pixmap);
    painter.setFont(font);
    painter.setPen(color);
    painter.drawText(QRect(0, 0, side, side), Qt::AlignCenter | Qt::TextDontClip, icon);
    painter.end();
    return QIcon(pixmap);
}

QString group_menu_icon_style(int side) {
    // The style adds the icon's width to the entry's left padding to place the text.
    return QString(" QMenu { icon-size: %1px; } QMenu::icon { left: %2px; } QMenu::item { padding-left: %1px; }").arg(side).arg(side * 2 / 3);
}

void GroupIconLabel::set_icon(const QString &icon) {
    icon_ = icon;
    setText(is_line_icon(icon) ? QString() : icon);
    updateGeometry();
    update();
}

QSize GroupIconLabel::sizeHint() const { return is_line_icon(icon_) ? QSize(side_, side_) : QLabel::sizeHint(); }

void GroupIconLabel::paintEvent(QPaintEvent *event) {
    QLabel::paintEvent(event);
    if (!is_line_icon(icon_)) return;
    QPainter painter(this);
    paint_line_icon(&painter, rect(), side_, icon_, css_color(ui_tokens(this).fg));
}

void LineIconButton::paintEvent(QPaintEvent *event) {
    QPushButton::paintEvent(event);
    QPainter painter(this);
    paint_line_icon(&painter, rect(), side_, icon_, css_color(ui_tokens(this).fg));
}
}
