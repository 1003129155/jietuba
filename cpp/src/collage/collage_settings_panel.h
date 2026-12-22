#pragma once
#include "collage/collage_document.h"
#include "collage/collage_popup.h"
#include <QAbstractButton>
#include <QList>
#include <QStringList>
#include <QWidget>
#include <functional>
#include <optional>

class QToolButton;
class QVBoxLayout;

namespace jietuba {
class CheckBox;
class CollageModeSwitch;
class CollageOptionRow;
class CollageSettingButton;
class PushButton;
class SegmentedWidget;
class SpinBox;
class ValueSlider;

// 背景色块：透明（棋盘格）、自动、白、黑和各常用颜色；带说明文字时是「背景」弹层里的大色块，「更多」块点开常用颜色。
class CollageSwatch : public QAbstractButton {
    Q_OBJECT
public:
    CollageSwatch(const collage::Background &background, const QString &tip, QWidget *parent);
    // 大色块：色块下面写说明，占的高度也多一行字。
    void set_caption(const QString &caption);
    QString caption() const { return caption_; }
    // 「更多」块：没有自己的颜色，没选中时画一个彩色标记，选中了弹层里的颜色就画那个颜色。
    void set_more(bool more);
    bool is_more() const { return more_; }
    void set_shown_color(const QColor &color);
    collage::Background background_value() const { return background_; }
    QColor fill_color() const;
    // 在 box 里画出这种背景：棋盘格、「自动」的示意渐变或颜色。
    static void paint_fill(QPainter &painter, const QRectF &box, double radius, const collage::Background &background);
    // 色块本身（不含说明文字）在控件里的矩形。
    QRectF box_rect() const;
    QSize sizeHint() const override;
signals:
    void context_requested(const QPoint &global);
protected:
    void contextMenuEvent(QContextMenuEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
private:
    collage::Background background_;
    QString caption_;
    bool more_ = false;
    QColor shown_color_;
};

// 「更多」点开的弹层：常用颜色色块和「自定义…」。
class CollageColorPopup : public CollagePopup {
    Q_OBJECT
public:
    explicit CollageColorPopup(QWidget *parent = nullptr);
    QWidget *swatch_host() const { return host_; }
    PushButton *custom_button() const { return custom_; }
private:
    QWidget *host_;
    PushButton *custom_;
};

// 顶部工具栏：模式、各项设置和撤销重做。每项设置是一个按钮，当前值写在按钮上，按下展开弹层；改动直接写进文档。
class CollageSettingsPanel : public QWidget {
    Q_OBJECT
public:
    explicit CollageSettingsPanel(collage::CollageDocument *document, QWidget *parent = nullptr);
    // 按文档重设各控件，不触发改动。
    void sync();
    // 没有图时各项设置置灰，模式和撤销重做不受影响。
    void set_enabled_for_content(bool has_images);

    // 常用颜色：设置里存的，没有存过就用默认的几种。
    static QStringList default_favorite_colors();
    QStringList favorite_colors() const;
    void set_favorite_colors(const QStringList &colors);
    // 背景色的取色对话框能弹出来的窗口，测试里换成直接给颜色。
    std::function<std::optional<QColor>(const QColor &initial, QWidget *anchor)> pick_color;

    // 一行放不下时先收起模式的文字，再收起各项的当前值。0 为全部显示。
    int compact_level() const { return level_; }
    QSize minimumSizeHint() const override;
    // 点某一项设置按钮：打开它的弹层，已经开着就收起。
    void toggle_popup(CollageSettingButton *button);
    CollagePopup *popup_of(CollageSettingButton *button) const { return popups_.value(button); }
    void close_popups();

    CollageModeSwitch *mode_switch;
    QToolButton *undo_button;
    QToolButton *redo_button;

    // 图片宽度（横向时是高度）：统一成谁，和对齐方式。
    CollageSettingButton *size_button;
    CollageOptionRow *unify_row(collage::UnifyTarget target) const { return unify_rows_.value(int(target)); }
    SpinBox *unify_spin;
    SegmentedWidget *align_vertical_switch;
    SegmentedWidget *align_horizontal_switch;
    // 间距。
    CollageSettingButton *gap_button;
    SegmentedWidget *gap_mode_switch;
    ValueSlider *gap_slider;
    SpinBox *gap_spin;
    // 自由模式：点名字按顺序排开，箭头里是排列间距。
    CollageSettingButton *auto_arrange_button;
    SpinBox *arrange_gap_spin;
    // 背景。
    CollageSettingButton *background_button;
    // 四个固定的背景色块加弹层里的常用颜色。
    QList<CollageSwatch *> swatches() const { return swatches_; }
    CollageSwatch *more_block() const { return more_block_; }
    CollageColorPopup *color_popup() const { return color_popup_; }
    void show_color_popup();
    // 画布：固定尺寸和外边距。
    CollageSettingButton *canvas_button;
    CheckBox *fixed_width_check;
    CheckBox *fixed_height_check;
    SpinBox *fixed_width_spin;
    SpinBox *fixed_height_spin;
    QToolButton *lock_button;
    SpinBox *margin_spin;
    QToolButton *margin_more_button;
    SpinBox *margin_top_spin;
    SpinBox *margin_bottom_spin;
    SpinBox *margin_left_spin;
    SpinBox *margin_right_spin;

signals:
    // 点了模式按钮；由窗口决定要不要先确认。
    void mode_requested(collage::Mode mode);
    void undo_requested();
    void redo_requested();
    // 新建、编辑或删除了常用颜色，窗口要存。
    void favorites_changed(const QStringList &colors);

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    CollageSettingButton *add_setting(const QString &name, bool split = false);
    void build_size_popup();
    void build_gap_popup();
    void build_arrange_popup();
    void build_background_popup();
    void build_canvas_popup();
    void build_favorites();
    void rebuild_icons();
    void update_tooltips();
    void choose_background(const collage::Background &background);
    void add_favorite_color();
    void edit_favorite_color(int index);
    void update_fixed_controls();
    void update_visibility();
    void update_buttons();
    void apply_level(int level);
    void fit_level();
    collage::CollageDocument *document_;
    bool syncing_ = false;
    int level_ = 0;
    QList<CollageSettingButton *> settings_;
    QHash<CollageSettingButton *, CollagePopup *> popups_;
    QHash<int, CollageOptionRow *> unify_rows_;
    QList<CollageSwatch *> swatches_;
    QList<CollageSwatch *> favorite_swatches_;
    CollageSwatch *more_block_ = nullptr;
    CollageColorPopup *color_popup_ = nullptr;
    QWidget *gap_uniform_row_ = nullptr, *margin_sides_ = nullptr;
    // 分段控件外面的灰底；对齐有纵、横两套，按模式显示其一。
    QWidget *align_vertical_track_ = nullptr, *align_horizontal_track_ = nullptr;
    QStringList favorites_;
};
}
