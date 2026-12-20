#pragma once
#include "canvas/handle_editor.h"
#include "canvas/items/item_reference.h"
#include "canvas/items/drawing_items.h"
#include <QColor>
#include <QFont>
#include <QObject>
#include <QPointer>
#include <QPointF>
#include <memory>
#include <optional>

class QGraphicsScene;

namespace jietuba {
enum class SelectionMode { NONE, HOVER, SELECTED, EDITING, DRAGGING_MOVE, DRAGGING_HANDLE, CLICKING_HANDLE };

// Which annotations the current tool selects and edits (see can_select_item and AnnotationInfo).
class SmartEditController : public QObject {
    Q_OBJECT
public:
    explicit SmartEditController(QGraphicsScene *scene);
    // Releases session references so a stale controller ignores late signals.
    void cleanup();
    void set_tool(const QString &tool_id);
    // The tool whose defaults the item was created with.
    std::optional<QString> get_item_tool_id(QGraphicsItem *item) const;
    // A temporary edit of an item owned by another tool: Ctrl picked it where the host allows that,
    // or it is a freehand stroke the current tool does not draw.
    bool is_cross_tool_selection() const;
    // Ctrl, where the host allows it, picks any annotation. Freehand strokes are picked only with
    // Ctrl; anything else by a plain click of the tool that draws it, unless that tool draws freehand.
    bool can_select_item(QGraphicsItem *item, Qt::KeyboardModifiers modifiers) const;
    // Whether the item shows the move cursor and hover frame: a press with hover_modifiers where the
    // mouse rests would take it, or an Alt press would copy it.
    bool can_show_hover_cursor(QGraphicsItem *item) const;

    // Moves the hover to the item a press here would take, even one below other items. True when there is one.
    bool handle_hover(const QPointF &pos, const QPointF &scene_pos);
    void clear_hover();
    // What an Alt press here copies: the topmost annotation, or the selected item when on its handles.
    QGraphicsItem *copy_target(const QPointF &scene_pos) const;
    // Hovers the item an Alt press would copy, whatever the current tool picks.
    void hover_copy_target(QGraphicsItem *item) { set_hovered_item(item, true); }
    bool is_copy_hover() const { return copy_hover_; }
    // true intercepts drawing.
    bool handle_press(const QPointF &pos, const QPointF &scene_pos, Qt::MouseButton button, Qt::KeyboardModifiers modifiers);
    bool handle_move(const QPointF &pos, const QPointF &scene_pos);
    bool handle_release(const QPointF &pos, const QPointF &scene_pos, Qt::MouseButton button);
    // selected_item is the single owner of "what is selected"; Qt's setSelected()
    // is not mirrored because Qt also changes it in mouse events.
    void select_item(QGraphicsItem *item, bool auto_select = false);
    void clear_selection(bool suppress_block = false);
    void delete_selected(bool suppress_block = false, bool renumber_numbers = false);
    bool handle_edit_press(const QPointF &scene_pos, const QPointF &view_pos, Qt::MouseButton button, Qt::KeyboardModifiers modifiers);
    bool handle_edit_move(const QPointF &scene_pos);
    // Shift went down or up between mouse moves: a line end being dragged snaps or lets go at once.
    void handle_shift_changed(bool held);
    bool handle_edit_release(const QPointF &scene_pos, Qt::MouseButton button);
    QGraphicsItem *get_selected_item() const { return selected_item(); }
    std::optional<QVariantMap> capture_layer_state(QGraphicsItem *item) const;
    void finalize_move_edit();

    // Reads as null once the item has been destroyed (undo, eraser, scene cleared).
    QGraphicsItem *selected_item() const { return selected_item_.get(); }
    void set_selected_item(QGraphicsItem *item) { selected_item_.reset(item); }

    void on_text_font_changed(const QFont &font);
    // Text styling is applied directly without undo commands, like font and colour.
    void on_text_outline_changed(bool enabled, const QColor &color, const QVariant &width);
    void on_text_shadow_changed(bool enabled, const QColor &color);
    void on_text_background_changed(bool enabled, const QColor &color, int opacity = 200);

    QGraphicsScene *scene = nullptr;
    SelectionMode mode = SelectionMode::NONE;
    TrackedPointer hovered_item;
    QString current_tool_id;
    bool cross_tool_select_enabled = false;
    // Modifiers of the latest mouse move or Ctrl press or release.
    Qt::KeyboardModifiers hover_modifiers = Qt::NoModifier;
    std::optional<QPointF> drag_start_pos;
    double drag_threshold = 5.0;
    bool is_dragging = false;
    bool press_requires_manual_dispatch = false;
    std::unique_ptr<LayerEditor> layer_editor;
    std::optional<QVariantMap> move_initial_state;
    // Set after a manual deselection so that click does not also start drawing.
    bool just_cleared_selection = false;
    bool keep_ratio = false;
    QPointF handle_drag_pos;  // where the handle drag is now
signals:
    void selection_changed(QGraphicsItem *item);
    void hover_changed(QGraphicsItem *item);
    void cursor_change_request(const QString &cursor_type);
    // Ctrl-selecting another tool's item switches to that tool permanently
    // (like a toolbar click). Handled before select_item(), since switching tools clears the selection.
    void tool_switch_requested(const QString &tool_id);
private:
    // The item a press would take among the annotations at a point, topmost first: the selected item
    // or the first the current tool picks. The index is how many annotations lie above it.
    std::pair<QGraphicsItem *, qsizetype> pick(const QList<QGraphicsItem *> &annotations, Qt::KeyboardModifiers modifiers) const;
    void set_hovered_item(QGraphicsItem *item, bool copy = false);
    // The selected item's state as a press finds it, for the move it may start.
    void capture_press_state();
    void repaint_handles();
    void on_undo_index_changed();
    // A new draw mode of the current tool drops a selection it no longer picks.
    void on_tool_settings_changed(const QString &tool_id, const QVariantMap &settings);
    void sync_arrow_panel_state(QGraphicsItem *arrow_item);
    // Unfolds the number panel's label and pointer part while the selected number has either, or is being labelled.
    void sync_number_panel_state();
    void on_number_extras_changed(const QVariantMap &change);
    QPointer<QObject> connected_number_panel_;
    void sync_text_panel_state(QGraphicsItem *text_item);
    bool is_auto_selected_ = false;
    bool copy_hover_ = false;
    std::optional<EditHandle> active_click_handle_;
    TrackedPointer selected_item_;
    QMetaObject::Connection undo_connection_;
    QMetaObject::Connection settings_connection_;
    // The current tool's draw mode as last seen, to tell a mode change from other setting changes.
    QString draw_mode_;
};
}
