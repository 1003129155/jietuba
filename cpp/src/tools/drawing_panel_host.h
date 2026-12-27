#pragma once
#include <QString>
#include <QVariantMap>
#include <optional>

class QColor;
class QGraphicsScene;
class QWidget;

namespace jietuba {
class ArrowSettingsPanel;
class MosaicSettingsPanel;
class NumberSettingsPanel;
class PaintSettingsPanel;
class ShapeSettingsPanel;
class TextSettingsPanel;
struct ToolContext;

// The style panels a canvas shows its tool and selection on: the capture toolbar's or the
// recording toolbar's. What the panels show is decided by the canvas; a host only owns, places
// and refills them. A panel is null where the host has no such tool.
class DrawingPanelHost {
public:
    virtual ~DrawingPanelHost() = default;
    // The tool's panel, created on first use; null for a tool without one here.
    virtual QWidget *ensure_panel_for_tool(const QString &tool_id) = 0;
    // Shows the tool's panel, refilled from that tool's saved settings. Item-specific
    // syncing after a selection must run after this.
    virtual void show_panel_for_tool(const QString &tool_id) = 0;
    // The active tool's panel and style again after a selection ends.
    virtual void restore_active_tool_state(const QString &tool_id, const ToolContext *ctx = nullptr, QGraphicsScene *scene = nullptr) = 0;
    // A temporary edit of the selected item only: new-item defaults are not saved and the
    // controls that only change them are disabled.
    void set_temporary_edit_active(bool active);
    // Setters that update the panels without emitting.
    virtual void set_current_color(const QColor &color);
    void set_stroke_width(int width);
    void set_opacity(int opacity_255);
    void set_number_next_value(int value);
    // A selected number's label and arrow options, or none to hide them.
    void show_number_extras(const std::optional<QVariantMap> &state);

    PaintSettingsPanel *paint_panel = nullptr;
    ShapeSettingsPanel *shape_panel = nullptr;
    ArrowSettingsPanel *arrow_panel = nullptr;
    NumberSettingsPanel *number_panel = nullptr;
    TextSettingsPanel *text_panel = nullptr;
    MosaicSettingsPanel *mosaic_panel = nullptr;
    bool temporary_edit_active = false;
protected:
    // The tool's colour, width and opacity, rounded as the canvas rounds them, and the number
    // tool's next value in scene.
    void show_style(const QString &tool_id, const ToolContext &ctx, QGraphicsScene *scene);
    // Places a shown panel again after its size changed.
    virtual void reposition_panel(QWidget *panel) = 0;
    // The tool's panel refilled from its saved settings. No defaults here: ToolSettings::get
    // falls back to DEFAULT_SETTINGS and the panel setters normalize again.
    void refill_panel_from_settings(const QString &tool_id);
};
}
