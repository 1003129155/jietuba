#pragma once
#include "canvas/view.h"
#include "collage/collage_document.h"
#include "collage/collage_free.h"
#include "collage/collage_history.h"
#include "collage/collage_thumb.h"
#include <QHash>
#include <QPixmap>
#include <QSet>
#include <QTransform>
#include <memory>

class QLabel;
class QSpacerItem;
class QToolButton;

namespace jietuba {
class CollageCanvas;
class CollageHistoryGrid;
class LineEdit;
class PushButton;

// 预览区：整张拼图的画布。没选绘制工具时选图层、摆放图层、调缝隙，选了工具就在上面画标注。
class CollagePreview : public CanvasView {
    Q_OBJECT
public:
    static constexpr double MIN_ZOOM = 0.02;
    static constexpr double MAX_ZOOM = 8.0;
    explicit CollagePreview(collage::CollageDocument *document, QWidget *parent = nullptr);
    ~CollagePreview() override;
    CollageCanvas *canvas() const { return canvas_.get(); }
    // 选着绘制工具：鼠标画标注，不摆放图层。
    bool drawing_mode() const;
    // 换了绘制工具或放下工具之后调用。
    void tool_changed();
    // 没输完的文字、没画完的线和还按着方向键的移动都落定。
    void finish_editing();
    // 鼠标正按着拖图层时放弃这次拖动；返回有没有。
    bool cancel_drag();
    // 缩小显示时用的中间图（最长边 PROXY_EDGE）：只有原图比它大、目标尺寸也不超过它时才用，否则从原图缩。
    static bool uses_proxy(const QSize &source, const QSize &target);

    // 文档变了：重排画布；refit 为 true（加了图）或本来就是「适应窗口」时重新适应。
    void sync(bool refit = false);
    double zoom() const { return zoom_; }
    bool fit_mode() const { return fit_mode_; }
    void fit();
    void zoom_in();
    void zoom_out();
    void actual_size();
    // anchor 是控件坐标，缩放后它下面的画布点不动。
    void set_zoom(double zoom, const QPointF &anchor);

    // 选中的图层，图片和标注层都算。
    QSet<quint64> selection() const { return selected_; }
    // 画布以外（左栏等）指定的选择；不发 selection_changed。
    void set_selection(const QSet<quint64> &ids);

    // 画布在控件里的位置，和画布坐标的矩形对应到控件里的位置。
    QRectF canvas_rect() const;
    QRectF to_widget(const QRect &canvas_rect) const;
    QPointF to_canvas(const QPointF &widget_pos) const;
    // 逐个调整间距时，悬停的缝隙（-1 为无）和它的气泡位置，测试用。
    int hovered_gap() const { return hovered_gap_; }
    QRectF gap_bubble(int gap_index) const;
    LineEdit *gap_editor() const { return gap_editor_; }

    // 选中的图层里能移动、缩放的那些的外框（控件坐标，画手柄的框）：图片只在自由模式能动，标注层都能。没有就为空。
    QRectF selection_frame() const;
    bool free_mode() const { return document_->state().layout.mode == collage::Mode::Free; }
    // 选中的图对齐到它们的外框、水平 / 垂直等距分布、整体位移一步；返回文档是否接受了这次改动。
    bool align_selection(collage::AlignKind kind);
    bool distribute_selection(bool horizontal);
    // 标注层跟着位移。merge 为 true 时并入上一次同类改动（按住方向键连续位移）。
    bool nudge_selection(const QPoint &delta, bool merge = false);
    // 拖动移动时吸附到的对齐线（文档坐标）。
    const collage::SnapResult &snap_guides() const { return guides_; }
    // 多选浮条：「已选 N 张」加六向对齐和两个等距分布按钮。
    QWidget *align_bar() const { return align_bar_; }
    QToolButton *align_button(collage::AlignKind kind) const { return align_buttons_.value(int(kind)); }
    QToolButton *distribute_button(bool horizontal) const { return align_buttons_.value(horizontal ? 6 : 7); }

    // 底栏上的一行：张数和输出尺寸（带「固定」「超长」标注）。
    QString status_text() const;
    // 当前能做什么的提示：鼠标停在没有图的地方时弹出。
    QString hint_text() const;
    QWidget *empty_guide() const { return empty_guide_; }
    PushButton *guide_add_button() const { return guide_add_; }
    // 空状态里的剪贴板图片；窗口负责填内容。
    CollageHistoryGrid *guide_grid() const { return guide_grid_; }
    void set_history(const QList<collage::HistoryImage> &items);
    // 还有平滑的缩放图在后台算，当前画的是未平滑的。
    bool scaling() const { return scaling_; }

signals:
    // 用户在预览里点选改变了选择。
    void selection_changed(const QSet<quint64> &ids);
    void zoom_changed();
    // 状态文字或缩放变了：窗口把它们送到底栏。
    void overlays_changed();
    void add_requested();
    // 双击了一处标注：要改它本身。
    void edit_requested(QGraphicsItem *item);
    // 在图层上（id 非 0）或空白处右键。
    void context_requested(quint64 id, const QPoint &global);

protected:
    bool viewportEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void drawBackground(QPainter *painter, const QRectF &rect) override;
    // 画到画布外的标注不会输出，盖掉不显示；选中框、手柄和缝隙也画在这里。
    void drawForeground(QPainter *painter, const QRectF &rect) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    struct Thumb {
        qint64 key = 0;
        QSize size;
        QPixmap pixmap;
    };
    struct ScaleJob {
        quint64 id = 0;
        qint64 key = 0;
        // source 是原图或中间图；中间图还没有时后台先做一份。
        QImage source;
        bool make_proxy = false;
        QSize size;
        QImage proxy, result;
    };
    enum class Drag { None, Pan, Gap, Move, Resize };
    CollagePreview(std::unique_ptr<CollageCanvas> canvas, collage::CollageDocument *document, QWidget *parent);
    // 按 zoom_ 和 origin_ 重设视图的变换。
    void apply_view();
    void repaint_all() { viewport()->update(); }
    void update_layout();
    void apply_zoom(double zoom, const QPointF &anchor, bool keep_fit);
    void clamp_origin();
    void place_overlays();
    void update_overlays();
    // 正好 size 大小的平滑缩放图；这次刷新的额度不够就记下来交给后台，返回空。
    QPixmap thumb_for(const collage::CollageImage &image, const QSize &size);
    void paint_image(QPainter *painter, quint64 id);
    QRect pixel_canvas() const;
    void start_scaling();
    // 看得见的最上面那张图；这里全是透明的时取最上面的一张。
    quint64 image_at(const QPointF &widget_pos) const;
    // 第 index 张图在这里有没有像素，不是全透明。
    bool opaque_at(int index, const QPointF &widget_pos) const;
    // 这里最上面、没被图片盖住的标注；没有为空。
    QGraphicsItem *drawing_at(const QPointF &widget_pos) const;
    // 点在哪一层上：先看标注，再看图片。
    quint64 layer_at(const QPointF &widget_pos) const;
    int gap_at(const QPointF &widget_pos) const;
    bool gap_editing_enabled() const;
    void begin_gap_edit(int gap_index);
    void finish_gap_edit(bool apply);
    void set_hovered_gap(int index);
    void paint_selection(QPainter &painter);
    void paint_gap(QPainter &painter);
    void paint_guides(QPainter &painter);

    QPointF doc_to_widget(const QPointF &doc) const;
    QList<QRect> doc_rects(const QList<quint64> &ids) const;
    bool apply_doc_rects(const QList<quint64> &ids, const QList<QRect> &rects, bool merge);
    // 能移动、缩放的选中图片，和能移动、缩放的选中标注层。
    QList<quint64> movable_images() const;
    QSet<quint64> movable_drawings() const;
    bool movable(quint64 id) const;
    // 按在 pos、最上面是 hit 时，拖动的是不是已选中的图层而不是 hit。
    bool drags_selection(const QPointF &pos, quint64 hit) const;
    // 一层在控件里的位置；空的标注层为空。
    QRectF layer_rect(quint64 id) const;
    void change_selection(const QSet<quint64> &next);
    void press_layers(const QMouseEvent *event);
    void move_layers(const QMouseEvent *event);
    void finish_layer_drag(bool cancel);
    // 一次移动或缩放：图片改文档，标注层改图元，松手时并成一步撤销。transform 是文档坐标里相对按下时的变换。
    void begin_transform();
    bool apply_transform(const QList<QRect> &rects, const QTransform &transform);
    void end_transform(bool cancel);
    void finish_nudge();
    void begin_pan(const QPointF &pos);
    bool free_dragging() const { return drag_ == Drag::Move || drag_ == Drag::Resize; }
    void update_hover_cursor(const QPointF &pos);
    void rebuild_align_icons();

    std::unique_ptr<CollageCanvas> canvas_;
    collage::CollageDocument *document_;
    collage::Layout layout_;
    double zoom_ = 1.0;
    bool fit_mode_ = true;
    // 画布左上角在控件里的位置。
    QPointF origin_;
    QSet<quint64> selected_;
    // 选择是在画布以外指定的：被上面的图盖住也拖它。
    bool selected_outside_ = false;
    QHash<quint64, Thumb> thumbs_;
    QHash<quint64, QImage> proxies_;
    QHash<quint64, qint64> proxy_keys_;
    QPixmap checker_;
    QList<ScaleJob> scale_wanted_;
    bool scaling_ = false;
    collage::InlineBudget budget_;

    // 这次按下交给了标注工具，拖动和松开也跟着给它。
    bool drawing_press_ = false;
    Drag drag_ = Drag::None;
    QPointF press_pos_;
    QPointF press_origin_;
    int hovered_gap_ = -1;
    int gap_index_ = -1;
    int gap_start_value_ = 0;
    bool gap_moved_ = false;
    LineEdit *gap_editor_ = nullptr;
    int editing_gap_ = -1;

    collage::Handle handle_ = collage::Handle::None;
    QList<quint64> drag_ids_;
    QList<QRect> drag_start_;
    // 按下时整个选中框（文档坐标）；有没有标注层一起动。
    QRectF drag_frame_;
    bool drag_drawings_ = false;
    double drag_factor_ = 1.0;
    bool drag_moved_ = false;
    bool press_plain_ = false;
    quint64 press_hit_ = 0;
    collage::SnapResult guides_;
    // 按住方向键带着标注层位移，累计到松开为止。
    bool nudging_ = false;
    QPoint nudged_;
    QWidget *align_bar_ = nullptr;
    QLabel *align_count_ = nullptr;
    QList<QToolButton *> align_buttons_;

    QWidget *empty_guide_;
    PushButton *guide_add_;
    QLabel *guide_history_title_;
    QSpacerItem *guide_gap_ = nullptr;
    QSpacerItem *guide_title_gap_ = nullptr;
    CollageHistoryGrid *guide_grid_;
};
}
