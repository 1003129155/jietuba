#pragma once
#include <QString>

class QGraphicsItem;

namespace jietuba {
// What an annotation is: the tool that drew it, and in which form.
enum class AnnotationKind {
    PenStroke,
    PenLine,
    HighlighterStroke,
    HighlighterLine,
    HighlighterRect,
    Rect,
    Ellipse,
    Arrow,
    Text,
    Number,
    MosaicStroke,
    MosaicBox,
    Spotlight,
    Polyline,
};

struct AnnotationInfo {
    AnnotationKind kind;
    const char *name;
    // The tool whose settings and panel the annotation uses.
    const char *tool;
    // The draw mode of that tool that makes it; null for a tool with one form.
    const char *draw_mode;
    // A plain press draws over a freehand stroke, so only Ctrl picks it.
    bool freehand;
    // Another tool whose plain click also picks it.
    const char *also_picked_by;

    bool picked_by(const QString &tool_id) const;
    // Alt + drag drags out a copy. Pen and mosaic strokes are drawn again rather than copied.
    bool copied_by_alt() const;
};

const AnnotationInfo &annotation_info(AnnotationKind kind);
// Null for an item that is not an annotation, including the parts of one (see annotation_owner).
const AnnotationInfo *annotation_info(const QGraphicsItem *item);
// By AnnotationInfo::name; null for an unknown one.
const AnnotationInfo *annotation_info(const QString &name);
// Whether the tool in this draw mode draws freehand strokes, so that a press on its other
// annotations starts a stroke. A tool with no freehand mode never does.
bool draws_freehand(const QString &tool_id, const QString &draw_mode);
}
