#pragma once
#include "tools/toolbar.h"
#include <QObject>
#include <functional>
#include <memory>

class QGraphicsItem;
class QPainter;
class QToolButton;

namespace jietuba {
class CollagePreview;
class PushButton;

// 截图用的那套绘制工具，换上窗口的配色固定在画布左侧一栏；工具的设置排进窗口顶部那一条。撤销、重做在顶部条
// 右端，复制、保存、钉图在窗口底栏，这里都不放。
class CollageToolbar : public Toolbar {
public:
    // strip 是窗口顶部那一条，设置排在条里 lead 和 tail 之间；column 是工具栏所在的一栏。都是 window 的直接子控件。
    CollageToolbar(QWidget *window, QWidget *strip, QWidget *lead, QWidget *tail, QWidget *column, int strip_height);
    // 停到一栏里，窗口高矮变了时重排收进「…」的工具。
    void place();
    // 工具栏连同两侧留白占的宽度，也就是这一栏的宽度。
    int column_width() const;
    // 开着的设置，没有就是空。
    QWidget *open_panel() const;
    // 设置单占顶部条的第二行。
    bool panels_below() const { return panels_below_; }
    void reload_layout() override;

protected:
    QWidget *host_window() const override { return window(); }
    void reposition_self() override { place(); }
    void sync_panel_position(QWidget *panel, bool align_right = false) override;

private:
    // 按已建好的设置定顶部条的高度：最宽的排不进「返回拼图」那一行时单占下面，比窗口还宽的自己换行。
    void fit_strip();
    // 顶部条在窗口里的位置和宽度，高度另算。
    QRect strip_area() const;
    QWidget *strip_;
    QWidget *lead_;
    QWidget *tail_;
    QWidget *column_;
    int strip_height_;
    bool panels_below_ = false;
    // 太矮，收起了本该显示的工具。
    bool squeezed_ = false;
};

// 拼图窗口的标注工具：顶部条是「返回拼图」、当前工具的设置和撤销重做，画布左边一栏是工具。画布就是预览。
class CollageAnnotator : public QObject {
    Q_OBJECT
public:
    CollageAnnotator(CollagePreview *preview, int bar_height, QWidget *window);
    ~CollageAnnotator() override;
    CollageToolbar *toolbar() const { return toolbar_; }
    // 由窗口排进自己的布局。
    QWidget *top_bar() const { return top_bar_; }
    QWidget *column() const { return column_; }
    PushButton *back_button() const { return back_button_; }
    QToolButton *undo_button() const { return undo_button_; }
    QToolButton *redo_button() const { return redo_button_; }
    bool active() const { return active_; }
    // 显示或收起工具；收起时放下工具，落定没画完的。
    void set_active(bool active);
    // 换成画它的工具并选中它，文字直接开始改。
    void edit(QGraphicsItem *item);
    // 画出两块的底色和分隔线，由窗口在自己的 paintEvent 里调用。
    void paint(QPainter &painter) const;
    // 现在收不收快捷键：卡片开着时不收。
    std::function<bool()> accepts_keys;

signals:
    void back_requested();
    void undo_requested();
    void redo_requested();
    // 按了删除键，但没有选中标注。
    void delete_requested();
    void tool_changed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    class Shortcuts;
    // 按现在的主题给工具栏、设置和顶部条上色。
    void apply_theme();
    void sync_history();
    void on_tool_changed(const QString &tool_id);
    bool handle_escape();
    CollagePreview *preview_;
    QWidget *window_;
    QWidget *top_bar_;
    PushButton *back_button_;
    QWidget *history_buttons_;
    QToolButton *undo_button_;
    QToolButton *redo_button_;
    QWidget *column_;
    CollageToolbar *toolbar_;
    bool active_ = false;
    std::unique_ptr<Shortcuts> shortcuts_;
};
}
