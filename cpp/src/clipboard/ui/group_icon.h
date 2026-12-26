#pragma once
#include <QColor>
#include <QIcon>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>

class QPainter;

// Drawing a group's icon, an emoji or a line icon (core/line_icons.h).
namespace jietuba::clipboard {
// A line icon in this color, side logical pixels square.
QPixmap line_icon_pixmap(const QString &icon, int side, const QColor &color, qreal ratio);
void paint_line_icon(QPainter *painter, const QRectF &box, int side, const QString &icon, const QColor &color);
// For menus, where emoji are drawn as pictures too so that every name starts at the same place.
QIcon group_menu_icon(const QString &icon, int side, const QColor &color, qreal ratio);
// Style sheet rules for a menu whose entries all have such an icon of this size.
QString group_menu_icon_style(int side);

// Shows either kind; a line icon takes the window's text color.
class GroupIconLabel : public QLabel {
    Q_OBJECT
public:
    // side is the size of a line icon; emoji follow the label's font.
    explicit GroupIconLabel(int side, QWidget *parent = nullptr) : QLabel(parent), side_(side) {}
    void set_icon(const QString &icon);
    const QString &icon() const { return icon_; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString icon_;
    int side_;
};

// A picker button showing a line icon in the window's text color.
class LineIconButton : public QPushButton {
    Q_OBJECT
public:
    LineIconButton(const QString &icon, int side, QWidget *parent = nullptr) : QPushButton(parent), icon_(icon), side_(side) {}
    const QString &line_icon() const { return icon_; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString icon_;
    int side_;
};
}
