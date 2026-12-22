#pragma once
#include "collage/collage_document.h"
#include <QIcon>
#include <QVariantAnimation>
#include <QWidget>

namespace jietuba {

// 纵向 / 横向 / 自由三选一：每项带图标，选中的一项浮起。
class CollageModeSwitch : public QWidget {
    Q_OBJECT
public:
    explicit CollageModeSwitch(QWidget *parent = nullptr);
    collage::Mode mode() const { return mode_; }
    void set_mode(collage::Mode mode);
    // 只留图标，名字放进悬停提示：一行放不下时用。
    void set_compact(bool compact);
    bool compact() const { return compact_; }
    // 某一项在控件里的矩形，测试用。
    QRect item_rect(collage::Mode mode) const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

signals:
    // 点了某一项；选中状态由调用方决定要不要改（自由切回线性要先确认）。
    void mode_requested(collage::Mode mode);

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    static constexpr int ITEM_COUNT = 3;
    int item_at(const QPoint &pos) const;
    int item_width() const;
    QString item_text(int index) const;
    QIcon item_icon(int index) const;
    collage::Mode mode_ = collage::Mode::Vertical;
    bool compact_ = false;
    int hovered_ = -1;
    // 浮起的那块现在的位置：换选项时滑过去。
    QRectF thumb_rect() const;
    double slide_from_ = 0;
    double slide_ = 1;
    QVariantAnimation slide_anim_;
};
}
