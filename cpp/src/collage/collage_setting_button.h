#pragma once
#include "collage/collage_document.h"
#include <QAbstractButton>
#include <optional>

namespace jietuba {

// 工具栏上的一项设置：名字、当前值和一个向下的箭头，按下展开弹层。
// 分体的（自动排列）点名字直接执行，点箭头才展开。
class CollageSettingButton : public QAbstractButton {
    Q_OBJECT
public:
    explicit CollageSettingButton(QWidget *parent = nullptr, bool split = false);
    void set_name(const QString &name);
    void set_value(const QString &value);
    // 值是颜色：画一个小色块。
    void set_background(const collage::Background &background);
    // 一行放不下时只留名字，当前值放进悬停提示。
    void set_compact(bool compact);
    // 弹层开着时保持按下的样子。
    void set_open(bool open);
    void set_description(const QString &text);
    QString name() const { return name_; }
    QString value() const { return value_; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
    // 箭头那一块；分体的只有点这里才展开。
    QRect arrow_rect() const;

signals:
    void menu_requested();

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    void changed();
    bool split_;
    bool compact_ = false;
    bool open_ = false;
    bool over_arrow_ = false;
    QString name_, value_, description_;
    std::optional<collage::Background> background_;
};

// 弹层里的一个选项：左边打勾，右边文字。
class CollageOptionRow : public QAbstractButton {
    Q_OBJECT
public:
    explicit CollageOptionRow(const QString &text, QWidget *parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
};
}
