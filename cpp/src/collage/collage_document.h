#pragma once
#include "collage/collage_layout.h"
#include <QColor>
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>

namespace jietuba { class CommandUndoStack; }

namespace jietuba::collage {

enum class BackgroundKind { Transparent, Auto, White, Black, Custom };

struct Background {
    BackgroundKind kind = BackgroundKind::Auto;
    // Custom 时的颜色（可带透明度）。
    QColor color = Qt::white;
    bool operator==(const Background &other) const { return kind == other.kind && (kind != BackgroundKind::Custom || color == other.color); }
};

struct CollageImage {
    quint64 id = 0;
    QString name;
    // 当前像素（裁切、旋转后）和导入时的原图；没改过时两者共享数据。
    QImage pixels;
    QImage original;
    // 自由模式的位置和显示尺寸。
    QPoint pos;
    QSize size;
    // 逐个调整间距时与上一张的间距。
    int gap = 0;
    // 按像素缓存键比较：没改过的图撤销后仍是同一份数据。
    bool operator==(const CollageImage &other) const {
        return id == other.id && name == other.name && pos == other.pos && size == other.size && gap == other.gap &&
               pixels.cacheKey() == other.pixels.cacheKey() && original.cacheKey() == other.original.cacheKey();
    }
};

enum class LayerKind { Image, Vector };

struct LayerEntry {
    quint64 id;
    LayerKind kind;
    QString name;
    bool visible = true;
    bool locked = false;
    bool operator==(const LayerEntry &) const = default;
};

struct CollageState {
    // 从上到下。images 只包含其中的图片，顺序一致。
    QList<LayerEntry> layers;
    QList<CollageImage> images;
    QTransform scene_to_document;
    QSize vector_canvas;
    LayoutSettings layout;
    Background background;
    // 画布宽高都固定且锁定比例时，改一边另一边按这个比例（宽 / 高）跟着变；0 表示还没记下。
    bool keep_aspect = true;
    double canvas_aspect = 0;
    bool operator==(const CollageState &other) const {
        return images == other.images && layers == other.layers && layout == other.layout && background == other.background &&
               keep_aspect == other.keep_aspect && canvas_aspect == other.canvas_aspect &&
               scene_to_document == other.scene_to_document && vector_canvas == other.vector_canvas;
    }
    const CollageImage *find(quint64 id) const;
    int index_of(quint64 id) const;
    int layer_index(quint64 id) const;
    bool image_visible(int image_index) const;
    qreal layer_z(quint64 id, qreal local_z) const;
    // 还没进 layers、将要插在第 index 层之前的新图层。
    qreal new_layer_z(int index, qreal local_z) const;
    bool locked(quint64 id) const;
};

// 新加的一张图。
struct NewImage {
    QString name;
    QImage image;
};

// 状态对应的布局输入。
QList<ImageSlot> slots_of(const CollageState &state);
Layout layout_of(const CollageState &state);

class CollageDocument : public QObject {
    Q_OBJECT
public:
    // 旋转、翻转、裁切、还原原图的记录要留着改之前的整张像素，最多撤销这么多步；再早的记录一起作废。
    static constexpr int MAX_PIXEL_STEPS = 5;
    explicit CollageDocument(QObject *parent = nullptr);
    const CollageState &state() const { return state_; }
    Layout layout() const { return layout_of(state_); }
    int image_count() const { return int(state_.images.size()); }
    // 需要已有画布，失败返回 0。
    quint64 add_vector_layer(const QString &name, int index = 0, quint64 reserved_id = 0);
    // 先给正在画的图元用，画成了再连同图层一起入栈。
    quint64 reserve_layer_id();
    // 几层一起改，一条撤销记录。
    bool set_layers_visible(const QSet<quint64> &ids, bool visible);
    bool set_layers_locked(const QSet<quint64> &ids, bool locked);
    bool remove_layers(const QSet<quint64> &ids);

    // 加图：线性模式追加在末尾；自由模式摆在已有内容下方、左对齐，图层在其他图片之上、标注之下。
    // 返回新图的 id（被拒绝时为空）。
    QList<quint64> add_images(const QList<NewImage> &images);
    // 按移除所选层之后的列表计算插入位置。
    bool move_layers(const QSet<quint64> &ids, int to_index);
    // 列表拖动排序后的新顺序：必须正好是现有各层的 id 各一次。
    bool set_order(const QList<quint64> &order);
    bool bring_to_front(const QSet<quint64> &ids) { return move_layers(ids, 0); }
    bool send_to_back(const QSet<quint64> &ids);
    // 上移一张 / 下移一张（自由模式里是上移、下移一层）。
    bool move_up(const QSet<quint64> &ids);
    bool move_down(const QSet<quint64> &ids);

    // 自由模式的图都还在加进来时的位置、是原始大小：没人摆过，换成线性不丢东西。
    bool free_layout_untouched() const;
    // 切换模式；一条撤销记录。线性切到自由时图片保持现在的位置和大小。
    bool set_mode(Mode mode);
    bool set_align(Align align);
    // 统一间距；merge 为 true 时与上一次同类改动合成一条撤销记录（拖滑块用）。
    bool set_gap(int gap, bool merge = false);
    bool set_per_gap(bool per_gap);
    // 逐个调整：第 index 张与上一张之间的间距。
    bool set_image_gap(int index, int gap, bool merge = false);
    bool set_margins(const Margins &margins, bool merge = false);
    // 0 表示取消固定。
    bool set_fixed_width(int width, bool merge = false);
    bool set_fixed_height(int height, bool merge = false);
    bool set_keep_aspect(bool keep);
    bool set_background(const Background &background);
    bool set_unify(UnifyTarget target, int custom = 0, bool merge = false);

    // 自由模式：移动、缩放。rects 的键是图片 id；merge 用于拖动中的连续改动。
    bool set_free_rects(const QHash<quint64, QRect> &rects, bool merge = false);
    bool auto_arrange(int gap);
    enum class RestoreResult { Done, Rejected, NeedsFixedRemoval };
    // 恢复原始大小；固定画布太小放不下时返回 NeedsFixedRemoval，drop_fixed 为 true 则同时取消固定尺寸。
    RestoreResult restore_original_size(const QSet<quint64> &ids, bool drop_fixed = false);
    // 换掉一张图的像素（裁切、旋转、翻转）。自由模式里保持图片中心不动；reset 为 true 时同时恢复成导入时的原图。
    bool replace_pixels(quint64 id, const QImage &pixels, bool reset = false);
    // 一次换掉多张（一条撤销记录）；reset 为 true 时各图恢复成导入时的原图，images 里只用键。
    bool replace_pixels(const QHash<quint64, QImage> &images, bool reset = false);

    CommandUndoStack *history() const { return history_; }
    bool can_undo() const;
    bool can_redo() const;
    bool undo();
    bool redo();
    void clear_history();
    // 一次连续改动（拖滑块、拖图）结束，下一次改动另起一条撤销记录。
    void end_gesture(bool cancel = false);
    // 加图后选中谁等界面状态不在文档里；撤销历史条数供测试。
    int history_size() const;

signals:
    void changed();
    // 改动会让画布放不下，已被拒绝，文档不变；error 是 LayoutError 的值。
    void rejected(int error);

private:
    class StateCommand;
    bool reorder(QList<LayerEntry> layers);
    // next 是改动后的状态：布局放得下才采用，并按 merge_key 决定是否并入上一条撤销记录。pixels 表示换了图的像素。
    bool commit(CollageState next, const QString &merge_key = {}, bool pixels = false);
    void drop_old_pixels();
    // 按线性布局的当前样子，把位置和大小写进 state 的每张图（线性切到自由前调用）。
    static void freeze_layout(CollageState &state);
    static QString merge_key_for(const char *kind, bool merge) { return merge ? QString::fromLatin1(kind) : QString(); }

    CollageState state_;
    CommandUndoStack *history_;
    quint64 gesture_ = 0;
    quint64 next_id_ = 1;
};
}
