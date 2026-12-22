#include "canvas/items/annotation_kind.h"
#include "canvas/items/drawing_items.h"
#include <iterator>

namespace jietuba {
namespace {
using K = AnnotationKind;
// In AnnotationKind order: kind, name, tool, draw mode, freehand, also picked by.
constexpr AnnotationInfo ANNOTATIONS[] = {
    {K::PenStroke, "PenStroke", "pen", "freehand", true, nullptr},
    {K::PenLine, "PenLine", "pen", "line", false, nullptr},
    {K::HighlighterStroke, "HighlighterStroke", "highlighter", "freehand", true, nullptr},
    {K::HighlighterLine, "HighlighterLine", "highlighter", "line", false, nullptr},
    {K::HighlighterRect, "HighlighterRect", "highlighter", "rect", false, nullptr},
    {K::Rect, "Rect", "rect", nullptr, false, "ellipse"},
    {K::Ellipse, "Ellipse", "ellipse", nullptr, false, "rect"},
    {K::Arrow, "Arrow", "arrow", "single", false, nullptr},
    {K::Text, "Text", "text", nullptr, false, nullptr},
    {K::Number, "Number", "number", nullptr, false, nullptr},
    {K::MosaicStroke, "MosaicStroke", "mosaic", "freehand", true, nullptr},
    {K::MosaicBox, "MosaicBox", "mosaic", "rect", false, nullptr},
    {K::Spotlight, "Spotlight", "spotlight", nullptr, false, nullptr},
    {K::Polyline, "Polyline", "arrow", "polyline", false, nullptr},
};

constexpr bool in_kind_order() {
    for (std::size_t i = 0; i < std::size(ANNOTATIONS); ++i)
        if (static_cast<std::size_t>(ANNOTATIONS[i].kind) != i) return false;
    return std::size(ANNOTATIONS) == static_cast<std::size_t>(K::Polyline) + 1;
}
static_assert(in_kind_order());
}

bool AnnotationInfo::picked_by(const QString &tool_id) const {
    return tool_id == QLatin1String(tool) || (also_picked_by && tool_id == QLatin1String(also_picked_by));
}

bool AnnotationInfo::copied_by_alt() const { return kind != AnnotationKind::PenStroke && kind != AnnotationKind::MosaicStroke; }

const AnnotationInfo &annotation_info(AnnotationKind kind) { return ANNOTATIONS[static_cast<std::size_t>(kind)]; }

const AnnotationInfo *annotation_info(const QGraphicsItem *item) {
    auto *drawing = dynamic_cast<const DrawingItemMixin *>(item);
    return drawing ? &annotation_info(drawing->annotation_kind()) : nullptr;
}

const AnnotationInfo *annotation_info(const QString &name) {
    for (const auto &info : ANNOTATIONS)
        if (name == QLatin1String(info.name)) return &info;
    return nullptr;
}

bool draws_freehand(const QString &tool_id, const QString &draw_mode) {
    bool has_freehand_mode = false;
    for (const auto &info : ANNOTATIONS) {
        if (tool_id != QLatin1String(info.tool) || !info.draw_mode) continue;
        if (info.freehand) has_freehand_mode = true;
        else if (draw_mode == QLatin1String(info.draw_mode)) return false;
    }
    // An unknown mode draws freehand, as the tools do, but only for a tool that has a freehand mode.
    return has_freehand_mode;
}
}
