#pragma once
#include <QColor>
#include <QElapsedTimer>
#include <QFrame>
#include <QPixmap>
#include <QPointer>

class QPainter;
class QToolButton;

namespace jietuba {

// 拼图窗口的醒目蓝：选中框、选中环、主按钮和勾都用它。value 是明度，按钮的悬停、按下用低一点的。
QColor collage_accent(const QWidget *widget, double value = 0.80);
// 拼图窗口里的图标小按钮：平时没有底，悬停浅灰，勾选时是淡淡的强调色。主题变了要重套。
void style_collage_tool(QToolButton *button);
// 勾选时的那层淡强调色。
QColor collage_checked_fill(const QWidget *widget);
// 预览区的底：比两侧的栏深一点，白底的画布才托得出来。
QColor collage_stage_color(const QWidget *widget);
// 透明区的棋盘格贴图，固定的中性色，不随主题。
QPixmap collage_checker(int cell);
// 在 panel 外面铺一圈往外渐淡的阴影，最远伸到 spread，略往下偏。
void paint_soft_shadow(QPainter &painter, const QRectF &panel, double radius, double spread, bool dark);

// 从按钮展开的弹层：白底圆角加柔和阴影，点别处收起。内容放进 body()。
class CollagePopup : public QFrame {
    Q_OBJECT
public:
    explicit CollagePopup(QWidget *parent = nullptr);
    QWidget *body() const { return body_; }
    // 阴影以内、看得见的那块（屏幕坐标）。
    QRect panel_geometry() const;
    // 开在 anchor 下面、左边对齐；放不下就移进屏幕或开到上面。
    void popup_below(QWidget *anchor);
    // 开在 anchor 右边、底边对齐。
    void popup_beside(QWidget *anchor);
    // 点开着的弹层的按钮会先收起弹层，同一次点击随后又送到按钮；为真时这次点击只算收起。问一次就清掉。
    bool take_closed_by(const QWidget *anchor);
    // 内容高度变了：重新取大小，左上角不动。
    void refit();

signals:
    void closed();

protected:
    void paintEvent(QPaintEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void prepare();
    void show_at(QPoint panel_top_left, const QRect &anchor);
    QWidget *body_;
    QPointer<QWidget> anchor_;
    QElapsedTimer closed_;
    bool closed_by_anchor_ = false;
};
}
