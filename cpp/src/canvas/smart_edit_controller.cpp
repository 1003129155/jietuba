#include "canvas/smart_edit_controller.h"
#include "canvas/canvas_host.h"
#include "canvas/items/annotation_kind.h"
#include "canvas/items/arrow_styled_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/line_item.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/text_item.h"
#include "canvas/layers.h"
#include "canvas/scene.h"
#include "canvas/undo.h"
#include "settings/tool_settings.h"
#include "tools/number.h"
#include "tools/arrow_settings_panel.h"
#include "tools/number_settings_panel.h"
#include "tools/text_settings_panel.h"
#include "tools/toolbar.h"
#include <QGraphicsScene>
#include <QGraphicsTextItem>
#include <algorithm>
#include <cmath>

namespace jietuba {
namespace {
bool follows_live_shift(QGraphicsItem *item) { return dynamic_cast<LineItem *>(item) || dynamic_cast<PolylineItem *>(item); }

QString draw_mode_of(const QString &tool_id) {
    auto *manager = get_tool_settings_manager();
    auto *settings = manager ? manager->get_tool_settings(tool_id) : nullptr;
    return settings ? settings->get("draw_mode").toString() : QString();
}

CanvasLayers *layers_of(QGraphicsScene *scene) {
    auto *canvas = dynamic_cast<CanvasScene *>(scene);
    return canvas ? canvas->layers : nullptr;
}

bool layer_allows_edit(const QGraphicsItem *item) {
    auto *layers = item ? layers_of(item->scene()) : nullptr;
    return !layers || layers->can_edit(item);
}

// The annotations at a point, topmost first, down to an item that covers the rest; a part of one
// (a number's label) counts as its owner.
QList<QGraphicsItem *> annotations_at(QGraphicsScene *scene, const QPointF &scene_pos) {
    QList<QGraphicsItem *> annotations;
    auto *layers = layers_of(scene);
    for (auto *item : scene->items(scene_pos)) {
        if (layers && layers->covers(item)) break;
        if (auto *target = annotation_owner(item); annotation_info(target) && !annotations.contains(target)) annotations.append(target);
    }
    return annotations;
}
}

SmartEditController::SmartEditController(QGraphicsScene *s) : scene(s), layer_editor(std::make_unique<LayerEditor>()) {
    // Undo/redo resyncs handles with the restored geometry.
    if (auto *canvas = dynamic_cast<CanvasScene *>(scene))
        undo_connection_ = connect(canvas->undo_stack, &QUndoStack::indexChanged, this, [this](int) { on_undo_index_changed(); });
    if (auto *manager = get_tool_settings_manager())
        settings_connection_ = connect(manager, &ToolSettingsManager::settings_changed, this, &SmartEditController::on_tool_settings_changed);
    // Typing in a number's label ends on focus change; the panel folds if nothing was typed.
    if (scene) connect(scene, &QGraphicsScene::focusItemChanged, this, [this] { if (scene) sync_number_panel_state(); });
}

void SmartEditController::cleanup() {
    QObject::disconnect(undo_connection_);
    QObject::disconnect(settings_connection_);
    set_selected_item(nullptr);
    hovered_item.reset();
    active_click_handle_.reset();
    move_initial_state.reset();
    if (layer_editor) layer_editor->stop_edit();
    layer_editor.reset();
    scene = nullptr;
}

void SmartEditController::set_tool(const QString &tool_id) {
    current_tool_id = tool_id;
    draw_mode_ = draw_mode_of(tool_id);
    // A tool switch must not block the next drawing.
    if (selected_item()) clear_selection(true);
}

void SmartEditController::on_tool_settings_changed(const QString &tool_id, const QVariantMap &settings) {
    if (!scene || tool_id != current_tool_id) return;
    const auto draw_mode = settings.value("draw_mode").toString();
    if (draw_mode == draw_mode_) return;
    draw_mode_ = draw_mode;
    if (auto *item = selected_item(); item && !can_select_item(item, Qt::NoModifier)) clear_selection(true);
}

std::optional<QString> SmartEditController::get_item_tool_id(QGraphicsItem *item) const {
    if (const auto *info = annotation_info(item)) return QString(info->tool);
    return std::nullopt;
}

bool SmartEditController::is_cross_tool_selection() const {
    const auto *info = annotation_info(selected_item());
    if (!info || current_tool_id == QLatin1String(info->tool)) return false;
    // Where the host does not allow it, Ctrl still picks a freehand stroke with any tool.
    return cross_tool_select_enabled || !info->picked_by(current_tool_id);
}

bool SmartEditController::can_select_item(QGraphicsItem *item, Qt::KeyboardModifiers modifiers) const {
    const auto *info = annotation_info(item);
    if (!info || !layer_allows_edit(item)) return false;
    const bool ctrl = modifiers & Qt::ControlModifier;
    // With the host's permission, Ctrl+click temporarily selects any annotation.
    if (ctrl && cross_tool_select_enabled) return true;
    // A press draws over a freehand stroke; Ctrl picks one with any tool.
    if (info->freehand) return ctrl;
    // Other annotations belong to the tools that draw them. While such a tool draws freehand,
    // a press on them starts a stroke and Ctrl picks them.
    return info->picked_by(current_tool_id) && (ctrl || !draws_freehand(current_tool_id, draw_mode_of(current_tool_id)));
}

bool SmartEditController::can_show_hover_cursor(QGraphicsItem *item) const {
    // What a press where the mouse rests would take, while it still would.
    return item && item == hovered_item.get() && (copy_hover_ || item == selected_item() || can_select_item(item, hover_modifiers));
}

std::pair<QGraphicsItem *, qsizetype> SmartEditController::pick(const QList<QGraphicsItem *> &annotations, Qt::KeyboardModifiers modifiers) const {
    // Looks down past items the tool does not take, so top text does not hide shapes below.
    for (qsizetype index = 0; index < annotations.size(); ++index)
        if (auto *item = annotations[index]; item == selected_item() || can_select_item(item, modifiers)) return {item, index};
    return {nullptr, 0};
}

bool SmartEditController::handle_hover(const QPointF &, const QPointF &scene_pos) {
    if (!scene) return false;
    auto *item = pick(annotations_at(scene, scene_pos), hover_modifiers).first;
    set_hovered_item(item);
    return item;
}

void SmartEditController::clear_hover() { set_hovered_item(nullptr); }

QGraphicsItem *SmartEditController::copy_target(const QPointF &scene_pos) const {
    if (!scene) return nullptr;
    const auto copied = [](const QGraphicsItem *item) {
        const auto *info = annotation_info(item);
        return info && info->copied_by_alt() && layer_allows_edit(item);
    };
    if (auto *item = selected_item(); item && copied(item) && layer_editor && layer_editor->is_editing() && layer_editor->hit_test(scene_pos)) return item;
    // Looks down past strokes that are not copied.
    for (auto *item : annotations_at(scene, scene_pos))
        if (copied(item)) return item;
    return nullptr;
}

void SmartEditController::set_hovered_item(QGraphicsItem *item, bool copy) {
    auto *previous = hovered_item.get();
    copy = copy && item;
    if (previous == item && copy_hover_ == copy) return;
    hovered_item.reset(item);
    copy_hover_ = copy;
    // Qt sends hover events to the topmost item only, which may not be either of these.
    if (previous != item)
        if (auto *drawing = dynamic_cast<DrawingItemMixin *>(previous)) drawing->refresh_hover();
    if (auto *drawing = dynamic_cast<DrawingItemMixin *>(item)) drawing->refresh_hover();
    if (previous != item) emit hover_changed(item);
}

bool SmartEditController::handle_press(const QPointF &, const QPointF &scene_pos, Qt::MouseButton button, Qt::KeyboardModifiers modifiers) {
    if (button != Qt::LeftButton) return false;
    press_requires_manual_dispatch = false;
    drag_start_pos = scene_pos;
    is_dragging = false;
    const auto annotations = annotations_at(scene, scene_pos);
    if (std::none_of(annotations.begin(), annotations.end(), layer_allows_edit)) {
        if (selected_item()) clear_selection();
        return false;
    }
    const auto [item, depth] = pick(annotations, modifiers);
    if (!item) return false;
    // Ctrl takes the item's tool even when the item is already selected.
    // Switch tools first: switching clears the selection.
    const auto owner = get_item_tool_id(item);
    if (cross_tool_select_enabled && (modifiers & Qt::ControlModifier) && owner && *owner != current_tool_id)
        emit tool_switch_requested(*owner);
    if (item != selected_item()) select_item(item);
    // Qt would give the gesture to the topmost item.
    press_requires_manual_dispatch = depth > 0;
    capture_press_state();
    return true;
}

void SmartEditController::capture_press_state() {
    // Items follow the mouse from its first pixel, before a drag is told from a click.
    move_initial_state = capture_layer_state(selected_item());
}

bool SmartEditController::handle_move(const QPointF &, const QPointF &scene_pos) {
    if (drag_start_pos && !is_dragging) {
        const auto delta = scene_pos - *drag_start_pos;
        const double distance = std::pow(delta.x() * delta.x() + delta.y() * delta.y(), .5);
        if (distance > drag_threshold) {
            is_dragging = true;
            if (selected_item()) {
                mode = SelectionMode::DRAGGING_MOVE;
                if (!move_initial_state) move_initial_state = capture_layer_state(selected_item());
                // Hides the rotate handle while moving.
                if (layer_editor) layer_editor->set_is_moving_item(true);
            }
        }
    }
    if (is_dragging && selected_item() && !move_initial_state) move_initial_state = capture_layer_state(selected_item());
    return false;
}

bool SmartEditController::handle_release(const QPointF &, const QPointF &, Qt::MouseButton button) {
    if (button != Qt::LeftButton) return false;
    if (is_dragging) {
        is_dragging = false;
        if (mode == SelectionMode::DRAGGING_MOVE) {
            finalize_move_edit();
            mode = SelectionMode::SELECTED;
            if (layer_editor) layer_editor->set_is_moving_item(false);
        }
    }
    drag_start_pos.reset();
    if (mode != SelectionMode::DRAGGING_MOVE) move_initial_state.reset();
    return false;
}

void SmartEditController::repaint_handles() {
    // Handles live on an overlay, which must be told explicitly.
    if (layer_editor) layer_editor->request_repaint();
}

void SmartEditController::select_item(QGraphicsItem *item, bool auto_select) {
    if (selected_item() == item) return;
    auto *previous = selected_item();
    set_selected_item(item);
    if (previous) previous->update();
    item->update();
    mode = SelectionMode::SELECTED;
    move_initial_state.reset();
    is_auto_selected_ = auto_select;
    emit selection_changed(item);
    if (layer_editor) {
        layer_editor->start_edit(item);
        repaint_handles();
    }
    if (dynamic_cast<ArrowStyledItem *>(item)) sync_arrow_panel_state(item);
    sync_number_panel_state();
}

void SmartEditController::clear_selection(bool suppress_block) {
    active_click_handle_.reset();
    auto *previous = selected_item();
    if (!previous) return;
    // Clearing an auto-selected item (just drawn) allows drawing again at once.
    const bool was_auto_selected = is_auto_selected_;
    set_selected_item(nullptr);
    // The frame depends on selected_item, so repaint explicitly.
    previous->update();
    mode = SelectionMode::NONE;
    move_initial_state.reset();
    is_auto_selected_ = false;
    if (!was_auto_selected && !suppress_block) just_cleared_selection = true;
    emit selection_changed(nullptr);
    if (layer_editor) {
        layer_editor->stop_edit();
        layer_editor->set_is_moving_item(false);
        repaint_handles();
    }
    sync_number_panel_state();
}

void SmartEditController::delete_selected(bool suppress_block, bool renumber_numbers) {
    auto *item = selected_item();
    if (!item || !item->scene()) return;
    auto *item_scene = item->scene();
    auto *canvas = dynamic_cast<CanvasScene *>(item_scene);
    auto *tracked = dynamic_cast<TrackedItem *>(item);
    // Typing in the number's label ends first, so the text is recorded before the number goes.
    if (auto *number = dynamic_cast<NumberItem *>(item); number && number->label() && number->label()->hasFocus()) number->label()->clearFocus();
    QUndoCommand *command = nullptr;
    if (dynamic_cast<NumberItem *>(item)) {
        command = renumber_numbers ? static_cast<QUndoCommand *>(new RemoveNumberAndRenumberCommand(item_scene, ItemReference(tracked)))
                                   : new RemoveNumberCommand(item_scene, ItemReference(tracked));
    } else {
        command = new RemoveItemCommand(item_scene, ItemReference(tracked));
    }
    clear_selection(suppress_block);
    if (canvas && canvas->undo_stack) {
        canvas->undo_stack->push_command(command);
    } else {
        command->redo();
        delete command;
    }
}

bool SmartEditController::handle_edit_press(const QPointF &scene_pos, const QPointF &, Qt::MouseButton button, Qt::KeyboardModifiers modifiers) {
    if (button != Qt::LeftButton) return false;
    if (!selected_item() || !layer_editor) return false;
    const auto hit = layer_editor->hit_test(scene_pos);
    if (!hit) return false;
    auto *canvas = dynamic_cast<CanvasScene *>(scene);
    if (LayerEditor::is_number_adjust_handle(hit)) {
        layer_editor->set_hovered_handle(hit);
        if (layer_editor->adjust_number_with_handle(*hit, canvas ? canvas->undo_stack : nullptr)) {
            active_click_handle_ = hit;
            mode = SelectionMode::CLICKING_HANDLE;
            scene->update();
            repaint_handles();
            return true;
        }
    }
    if (LayerEditor::is_number_action_handle(hit)) {
        layer_editor->set_hovered_handle(hit);
        if (layer_editor->run_number_action(*hit, canvas ? canvas->undo_stack : nullptr)) {
            active_click_handle_ = hit;
            mode = SelectionMode::CLICKING_HANDLE;
            scene->update();
            repaint_handles();
            sync_number_panel_state();
            return true;
        }
    }
    if (LayerEditor::is_delete_handle(hit)) {
        layer_editor->set_hovered_handle(hit);
        // Only deleting a number renumbers the rest; deleting text leaves numbers alone.
        delete_selected(true, hit->handle_type == HandleType::NUMBER_DELETE);
        scene->update();
        repaint_handles();
        return true;
    }
    mode = SelectionMode::DRAGGING_HANDLE;
    const bool keep = modifiers & Qt::ShiftModifier;
    layer_editor->start_drag(*hit, scene_pos);
    keep_ratio = keep;
    handle_drag_pos = scene_pos;
    return true;
}

bool SmartEditController::handle_edit_move(const QPointF &scene_pos) {
    if (mode == SelectionMode::CLICKING_HANDLE && layer_editor) {
        layer_editor->set_hovered_handle(active_click_handle_);
        return true;
    }
    if (mode != SelectionMode::DRAGGING_HANDLE || !layer_editor) return false;
    // Only the item's own swept area is invalidated; handles belong to the overlay.
    const auto old_rect = layer_editor->get_scene_rect(selected_item());
    handle_drag_pos = scene_pos;
    // A box keeps the choice made at the press; a line end or a polyline point follows Shift as it is now.
    const bool constrain = follows_live_shift(selected_item()) ? hover_modifiers.testFlag(Qt::ShiftModifier) : keep_ratio;
    layer_editor->drag_to(scene_pos, constrain);
    const auto new_rect = layer_editor->get_scene_rect(selected_item());
    if (old_rect && new_rect) scene->update(old_rect->united(*new_rect));
    else scene->update();
    repaint_handles();
    return true;
}

void SmartEditController::handle_shift_changed(bool held) {
    if (hover_modifiers.testFlag(Qt::ShiftModifier) == held) return;
    hover_modifiers.setFlag(Qt::ShiftModifier, held);
    if (mode == SelectionMode::DRAGGING_HANDLE && follows_live_shift(selected_item())) handle_edit_move(handle_drag_pos);
}

bool SmartEditController::handle_edit_release(const QPointF &scene_pos, Qt::MouseButton button) {
    if (button != Qt::LeftButton) return false;
    if (mode == SelectionMode::CLICKING_HANDLE) {
        active_click_handle_.reset();
        mode = SelectionMode::SELECTED;
        if (layer_editor) layer_editor->update_hover(scene_pos);
        repaint_handles();
        return true;
    }
    if (mode != SelectionMode::DRAGGING_HANDLE || !layer_editor) return false;
    auto *canvas = dynamic_cast<CanvasScene *>(scene);
    const bool radius_drag = layer_editor->dragging_handle && layer_editor->dragging_handle->handle_type == HandleType::CORNER_RADIUS;
    layer_editor->end_drag(canvas ? canvas->undo_stack : nullptr);
    mode = SelectionMode::SELECTED;
    keep_ratio = false;
    // The next rectangle starts with the radius just dragged; highlighter and spotlight
    // rects share the item class but not the setting.
    if (radius_drag && !is_cross_tool_selection())
        if (auto *rect = dynamic_cast<RectItem *>(selected_item()); rect && get_item_tool_id(rect) == "rect")
            get_tool_settings_manager()->update_settings("rect", {{"corner_radius", qint64(std::llround(rect->get_corner_radius()))}});
    scene->update();
    repaint_handles();
    // Dragging the text scale handle keeps the selection, so the panel needs an explicit refresh.
    if (dynamic_cast<QGraphicsTextItem *>(selected_item())) sync_text_panel_state(selected_item());
    return true;
}

std::optional<QVariantMap> SmartEditController::capture_layer_state(QGraphicsItem *item) const {
    if (!item || !layer_editor) return std::nullopt;
    return layer_editor->capture_state(item);
}

void SmartEditController::finalize_move_edit() {
    if (!layer_editor || !selected_item()) {
        move_initial_state.reset();
        return;
    }
    if (!move_initial_state) return;
    const auto new_state = layer_editor->capture_state(selected_item());
    if (new_state == move_initial_state || !new_state || new_state->isEmpty()) {
        move_initial_state.reset();
        return;
    }
    auto *canvas = dynamic_cast<CanvasScene *>(scene);
    if (canvas && canvas->undo_stack)
        if (auto *tracked = dynamic_cast<TrackedItem *>(selected_item()))
            canvas->undo_stack->push_command(new EditItemCommand(ItemReference(tracked), *move_initial_state, *new_state));
    if (auto *mosaic = dynamic_cast<MosaicItem *>(selected_item())) mosaic->edit_finished();
    layer_editor->start_edit(selected_item());
    repaint_handles();
    move_initial_state.reset();
}

void SmartEditController::on_undo_index_changed() {
    auto *item = selected_item();
    if (!item) return;
    if (!item->scene()) {
        // The item was undone out of the scene.
        set_selected_item(nullptr);
        mode = SelectionMode::NONE;
        move_initial_state.reset();
        emit selection_changed(nullptr);
        if (layer_editor) layer_editor->stop_edit();
        if (scene) scene->update();
        repaint_handles();
    } else if (layer_editor) {
        layer_editor->start_edit(item);
        // The undone value may be what the panel shows (arrow style, font size).
        if (dynamic_cast<ArrowStyledItem *>(item)) sync_arrow_panel_state(item);
        else if (dynamic_cast<TextItem *>(item)) sync_text_panel_state(item);
        repaint_handles();
    }
    sync_number_panel_state();
}

void SmartEditController::sync_arrow_panel_state(QGraphicsItem *item) {
    // Pin windows may hide panels, so a missing one is silently skipped.
    auto *host = canvas_host_of_scene(scene);
    auto *panels = host ? host->drawing_panels() : nullptr;
    if (panels && panels->arrow_panel) panels->arrow_panel->set_arrow_style(static_cast<ArrowStyledItem *>(item)->_arrow_style);
}

void SmartEditController::sync_number_panel_state() {
    auto *host = canvas_host_of_scene(scene);
    auto *panels = host ? host->drawing_panels() : nullptr;
    auto *panel = panels ? panels->number_panel : nullptr;
    if (!panel) return;
    if (connected_number_panel_ != panel) {
        connected_number_panel_ = panel;
        connect(panel, &NumberSettingsPanel::label_font_changed, this, [this](const QString &family) { on_number_extras_changed({{"label_font", family}}); });
        connect(panel, &NumberSettingsPanel::label_size_changed, this, [this](int level) { on_number_extras_changed({{"label_size", level}}); });
        connect(panel, &NumberSettingsPanel::label_outline_changed, this, [this](bool on) { on_number_extras_changed({{"label_outline", on}}); });
        connect(panel, &NumberSettingsPanel::label_guide_changed, this, [this](bool on) { on_number_extras_changed({{"label_guide", on}}); });
        connect(panel, &NumberSettingsPanel::arrow_style_changed, this, [this](const QString &style) { on_number_extras_changed({{"arrow_style", style}}); });
    }
    auto *number = dynamic_cast<NumberItem *>(selected_item());
    // Undo can change the selected number's style while it stays selected.
    if (number) panel->set_style(number->style);
    const bool shown = number && (number->arrow_tip() || !number->label_text().isEmpty() || (number->label() && number->label()->is_editing()));
    panels->show_number_extras(shown ? std::optional<QVariantMap>(number->extras_state()) : std::nullopt);
}

void SmartEditController::on_number_extras_changed(const QVariantMap &change) {
    if (auto *number = dynamic_cast<NumberItem *>(selected_item())) {
        const auto before = number->extras_state();
        number->apply_extras_state(change);
        const auto after = number->extras_state();
        if (before != after)
            if (auto *canvas = dynamic_cast<CanvasScene *>(scene); canvas && canvas->undo_stack)
                canvas->undo_stack->push_command(new EditItemCommand(ItemReference(number), before, after, "Number Label Style"));
    }
    // A temporary cross-tool edit changes only the item, never the number tool's defaults.
    if (!is_cross_tool_selection()) NumberTool::remember_extras(change);
}

void SmartEditController::sync_text_panel_state(QGraphicsItem *item) {
    auto *host = canvas_host_of_scene(scene);
    auto *panels = host ? host->drawing_panels() : nullptr;
    if (panels && panels->text_panel) panels->text_panel->set_state_from_item(dynamic_cast<QGraphicsTextItem *>(item));
}

void SmartEditController::on_text_font_changed(const QFont &font) {
    if (auto *text = dynamic_cast<TextItem *>(selected_item())) {
        text->setFont(font);
        text->update();
        if (layer_editor) layer_editor->start_edit(text);
    }
}

void SmartEditController::on_text_outline_changed(bool enabled, const QColor &color, const QVariant &width) {
    if (auto *text = dynamic_cast<TextItem *>(selected_item())) {
        text->set_outline(enabled, color, width);
        text->update();
    }
}

void SmartEditController::on_text_shadow_changed(bool enabled, const QColor &color) {
    if (auto *text = dynamic_cast<TextItem *>(selected_item())) {
        text->set_shadow(enabled, color);
        text->update();
    }
}

void SmartEditController::on_text_background_changed(bool enabled, const QColor &color, int opacity) {
    if (auto *text = dynamic_cast<TextItem *>(selected_item())) {
        text->set_background(enabled, color, opacity);
        text->update();
    }
}
}
