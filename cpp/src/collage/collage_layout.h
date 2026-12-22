#pragma once
#include <QList>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QTransform>

// 拼图的纯布局逻辑：只算坐标和尺寸，不碰图像和界面。
namespace jietuba::collage {

enum class Mode { Vertical, Horizontal, Free };
// Start 是纵向的左侧、横向的顶部；End 是右侧、底部。
enum class Align { Start, Center, End };
// 「图片对齐」：纵向统一宽度、横向统一高度，目标取哪一张或固定数值。
enum class UnifyTarget { Off, Largest, Smallest, First, Custom };

struct Margins {
    int top = 0;
    int bottom = 0;
    int left = 0;
    int right = 0;
    bool operator==(const Margins &other) const = default;
};

// 一张图的最小边，缩放后小于它（原图本身更小则以原图为准）就拒绝。
constexpr int MIN_EDGE = 4;
// 固定画布尺寸的上限。
constexpr int MAX_FIXED_EDGE = 30000;
// 画布单边超过它先警告。
constexpr int WARN_EDGE = 29000;
// 画布单边的硬上限：再大的拼图不算（也免得整数运算回绕），返回 TooLarge。
constexpr int MAX_CANVAS_EDGE = 1000000;
// 自动排列的一行宽到这里就换行。
constexpr int AUTO_ARRANGE_ROW_LIMIT = 4096;

struct LayoutSettings {
    Mode mode = Mode::Vertical;
    Align align = Align::Center;
    // 统一间距；per_gap 时改用每张图自己的 gap。
    int gap = 0;
    bool per_gap = false;
    Margins margins;
    // 0 表示未固定。
    int fixed_width = 0;
    int fixed_height = 0;
    UnifyTarget unify = UnifyTarget::Off;
    int unify_custom = 0;
    bool operator==(const LayoutSettings &other) const = default;
};

struct ImageSlot {
    // 线性模式：原始像素尺寸；自由模式：显示尺寸。
    QSize size;
    // 自由模式的位置。
    QPoint pos;
    // 逐个调整间距时，这张图与上一张之间的间距（第一张不用）。
    int gap = 0;
};

enum class LayoutError { None, NoImages, CanvasTooSmall, ImageTooSmall, TooLarge };

struct Layout {
    LayoutError error = LayoutError::None;
    QSize canvas;
    // 每张图在画布里的最终位置和尺寸，顺序同输入。
    QList<QRect> rects;
    // 线性模式：第 i 条是第 i 张与第 i+1 张之间的缝隙，整体宽度（高度）与内容区一致。
    QList<QRect> gap_strips;
    // 整体缩放比例（未缩放为 1），只用于界面显示。
    double scale = 1.0;
    // 绘制图层随整张拼图缩放和外边距变化，不随单张图片移动。自由布局的文档坐标可以为负。
    QTransform document_to_canvas;
    QTransform scene_to_canvas;
    bool ok() const { return error == LayoutError::None; }
    // 单边超过 WARN_EDGE。
    bool oversize() const { return canvas.width() > WARN_EDGE || canvas.height() > WARN_EDGE; }
};

Layout compute_layout(const QList<ImageSlot> &slots, const LayoutSettings &settings);

// 「图片对齐」后各图的尺寸：纵向宽度、横向高度统一成目标，另一边四舍五入等比。
QList<QSize> unify_sizes(const QList<QSize> &sizes, bool vertical, UnifyTarget target, int custom);

// 自由模式的「自动排列」：按顺序排成行，一行超过 AUTO_ARRANGE_ROW_LIMIT 就换行，行内顶部对齐，间距为 gap；
// 返回的位置以 (0, 0) 为起点。
QList<QPoint> auto_arrange(const QList<QSize> &sizes, int gap);

// 自由模式新加一张图的位置：已有内容下方、左对齐、无间距；没有内容时在原点。
QPoint next_free_position(const QList<QRect> &existing);
}
