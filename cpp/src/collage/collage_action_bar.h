#pragma once
#include "ui/fluent_lite/buttons.h"
#include <QString>
#include <QWidget>

class QAction;
class QMenu;
class QToolButton;

namespace jietuba {
class CaptionLabel;

// 拼图窗口的主按钮（复制拼图、添加图片、确认卡片）：和共用的主按钮同一套尺寸，底色用拼图窗口的醒目蓝，禁用时变灰。
class CollagePrimaryButton : public PrimaryPushButton {
    Q_OBJECT
public:
    explicit CollagePrimaryButton(const QString &text, QWidget *parent = nullptr);

protected:
    QString style_sheet() const override;
};

// 窗口底部通栏：左边张数和输出尺寸，右边缩放、标注、钉到屏幕、更多、保存和复制。
class CollageActionBar : public QWidget {
    Q_OBJECT
public:
    explicit CollageActionBar(QWidget *parent = nullptr);
    // 不能用时 reason 写进悬停提示。
    void set_output_enabled(QAbstractButton *button, bool enabled, const QString &reason);
    // 状态文字放不下时在末尾省略，完整内容放进悬停提示。空文字表示还没有图，缩放控件一起收起。
    void set_status(const QString &text);
    QString status_full() const { return status_full_; }
    CaptionLabel *status_label() const { return status_; }
    void set_zoom(double zoom);
    // 保存前还会打开保存窗口时，按钮文字带省略号。
    void set_save_asks(bool asks);
    // 已经在标注时不再显示「标注」。
    void set_annotating(bool on);
    // 一行放不下，标注和钉到屏幕只留图标。
    bool compact() const { return compact_; }
    QSize minimumSizeHint() const override;

    QToolButton *zoom_out_button;
    QToolButton *zoom_label;
    QToolButton *zoom_in_button;
    QToolButton *fit_button;
    PushButton *annotate_button;
    PushButton *pin_button;
    QToolButton *more_button;
    PushButton *save_button;
    CollagePrimaryButton *copy_button;
    // 「更多」菜单里的两个勾选项，读写原来的设置。
    QAction *close_after_copy_action;
    QAction *close_after_save_action;
    QMenu *more_menu;

signals:
    void zoom_out_requested();
    void actual_size_requested();
    void zoom_in_requested();
    void fit_requested();
    void copy_requested();
    void save_requested();
    void annotate_requested();
    void pin_requested();

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void rebuild_icons();
    void update_tooltips();
    void apply_compact(bool compact);
    void arrange();
    CaptionLabel *status_;
    QWidget *zoom_group_;
    QString status_full_;
    QString annotate_reason_, pin_reason_;
    bool compact_ = false;
};
}
