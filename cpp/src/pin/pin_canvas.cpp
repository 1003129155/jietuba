#include "pin/pin_canvas.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/item_clone.h"
#include "canvas/items/item_record.h"
#include "canvas/items/line_item.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/smart_erase_fill.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/text_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/scene.h"
#include "canvas/selection_model.h"
#include "canvas/items/selection_item.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "canvas/view.h"
#include "core/logger.h"
#include "pin/pin_canvas_view.h"
#include "pin/pin_file_selection.h"
#include "pin/pin_hover.h"
#include "pin/pin_ocr_manager.h"
#include "pin/pin_toolbar.h"
#include "pin/pin_window.h"
#include "tools/controller.h"
#include "tools/number.h"
#include "tools/paint_settings_panel.h"
#include <QPainter>
#include <QTimer>

namespace jietuba {
namespace {
// rect() of the items that have one.
std::optional<QRectF> item_rect(QGraphicsItem *item) {
    if (auto *rect = dynamic_cast<QGraphicsRectItem *>(item)) return rect->rect();
    if (auto *ellipse = dynamic_cast<QGraphicsEllipseItem *>(item)) return ellipse->rect();
    if (auto *mosaic = dynamic_cast<MosaicItem *>(item)) return mosaic->rect();
    if (auto *watermark = dynamic_cast<WatermarkItem *>(item)) return watermark->rect();
    return std::nullopt;
}

ItemReference reference_of(QGraphicsItem *item) { return ItemReference(dynamic_cast<TrackedItem *>(item)); }
}

PinCanvas::PinCanvas(PinWindow *parent_window, const QSize &base_size, const QImage &background_image)
    : QObject(parent_window), parent_window(parent_window), base_size(base_size) {
    // Mosaic works in pins too: it smears "this scene's background", which here is the
    // pinned image; the scene origin is (0, 0), so its anchor lines up naturally.
    scene = new CanvasScene(background_image, QRectF(0, 0, base_size.width(), base_size.height()), true);
    // The whole image is editable.
    initialize_selection();
    undo_stack = scene->undo_stack;
    tool_controller = scene->tool_controller.get();
}

void PinCanvas::initialize_from_items(const QList<QGraphicsItem *> &drawing_items, const QPoint &selection_offset, std::optional<int> number_next) {
    if (drawing_items.isEmpty()) return;
    // Capture scene coordinates to pin scene coordinates.
    const double offset_x = -selection_offset.x();
    const double offset_y = -selection_offset.y();
    int inherited_count = 0;
    for (auto *item : drawing_items) {
        try {
            auto *cloned_item = clone_graphics_item(item);
            if (!cloned_item) {
                log_warning(T("克隆失败: {item_type} - 返回None", {{"item_type", QString::fromUtf8(typeid(*item).name())}}), "PinCanvas");
                continue;
            }
            apply_static_item_state(item, cloned_item, QPointF(offset_x, offset_y));
            const auto base_state = capture_item_state(cloned_item);
            // The add command with the drawing-time state first.
            undo_stack->push_command(new AddItemCommand(scene, reference_of(cloned_item)));
            // Then rotation and scale as an edit, when there are any.
            const auto final_state = build_final_state(item, base_state);
            if (base_state != final_state) undo_stack->push_command(new EditItemCommand(reference_of(cloned_item), base_state, final_state));
            // After the moves above, which would drop it.
            if (auto *mosaic = dynamic_cast<MosaicItem *>(cloned_item)) mosaic->adopt_smart_erase(*dynamic_cast<MosaicItem *>(item), QPointF(offset_x, offset_y));
            ++inherited_count;
        } catch (const std::exception &e) {
            log_warning(T("继承项目失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "PinCanvas");
        }
    }
    log_info(T("成功继承 {inherited_count}/{total_count} 个绘制项目", {{"inherited_count", inherited_count}, {"total_count", static_cast<int>(drawing_items.size())}}),
             "PinCanvas");
    if (number_next) sync_number_next(*number_next);
    undo_stack->print_stack_status();
}

void PinCanvas::restore_items(const QList<ItemRecord> &records, int number_next) {
    for (const auto &record : records) {
        auto *item = create_item(record);
        if (!item) continue;
        place_item(item, record);
        undo_stack->push_command(new AddItemCommand(scene, reference_of(item)));
        // Entering the scene drops the pixels.
        if (auto *mosaic = dynamic_cast<MosaicItem *>(item); mosaic && !record.patch.isNull()) mosaic->show_patch(SmartErasePatch{record.patch, record.patch_rect});
    }
    sync_number_next(number_next);
}

void PinCanvas::sync_number_next(int number_next) {
    NumberTool::set_next_number_and_refresh(scene, number_next);
    log_debug(T("同步序号计数器: next={number_next}", {{"number_next", number_next}}), "PinCanvas");
}

QVariantMap PinCanvas::capture_item_state(QGraphicsItem *item) {
    QVariantMap state;
    state["pos"] = item->pos();
    state["transform"] = item->transform();
    state["rotation"] = item->rotation();
    state["transformOriginPoint"] = item->transformOriginPoint();
    state["opacity"] = item->opacity();
    if (const auto rect = item_rect(item)) state["rect"] = *rect;
    if (auto *arrow = dynamic_cast<ArrowItem *>(item)) {
        state["start"] = arrow->start_pos;
        state["end"] = arrow->end_pos;
    }
    if (auto *drawing = dynamic_cast<DrawingItemMixin *>(item)) drawing->write_geometry(state);
    return state;
}

QVariantMap PinCanvas::build_final_state(QGraphicsItem *source, const QVariantMap &base_state) {
    auto final_state = base_state;
    final_state["transformOriginPoint"] = source->transformOriginPoint();
    final_state["rotation"] = source->rotation();
    final_state["transform"] = source->transform();
    final_state["opacity"] = source->opacity();
    return final_state;
}

void PinCanvas::initialize_selection() {
    const QRectF full_rect(0, 0, base_size.width(), base_size.height());
    scene->selection_model->initialize_confirmed_rect(full_rect);
    scene->selection_item->hide();
    scene->selection_item->setEnabled(false);
}

void PinCanvas::render_to_painter(QPainter *painter, const QRectF &target_rect) {
    painter->save();
    // The scene renders every layer itself.
    scene->render(painter, target_rect, QRectF(0, 0, base_size.width(), base_size.height()));
    painter->restore();
}

bool PinCanvas::activate_tool(const QString &tool_name) {
    if (!tool_controller->get_tool(tool_name)) {
        log_warning(T("钉图不支持工具: {tool_name}", {{"tool_name", tool_name}}), "PinCanvas");
        return false;
    }
    try {
        tool_controller->activate(tool_name);
        const bool editing_mode = tool_name != "cursor";
        is_editing_ = editing_mode;
        parent_window->is_editing = editing_mode;
        is_drawing_ = false;
        notify_editing_changed();
        return true;
    } catch (const std::exception &e) {
        log_error(T("工具激活失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "PinCanvas");
        is_editing_ = false;
        parent_window->is_editing = false;
        notify_editing_changed();
        return false;
    }
}

void PinCanvas::notify_editing_changed() {
    // Drawing over hidden annotations would hide the new ones too.
    if (is_editing_) parent_window->set_annotations_hidden(false);
    if (parent_window->hover_controls) parent_window->hover_controls->on_editing_changed();
    if (auto *files = parent_window->file_selection()) files->refresh();
}

void PinCanvas::deactivate_tool() {
    // During cleanup the scene may already be emptied: just reset the state.
    if (scene && scene->items().isEmpty()) {
        is_editing_ = false;
        is_drawing_ = false;
        parent_window->is_editing = false;
        return;
    }
    if (tool_controller) tool_controller->activate("cursor");
    is_editing_ = false;
    is_drawing_ = false;
    parent_window->is_editing = false;
    notify_editing_changed();
    // The Esc path gets no enterEvent, so the arrow is set here.
    if (auto *view = parent_window->view.data()) {
        view->setCursor(Qt::ArrowCursor);
        view->viewport()->setCursor(Qt::ArrowCursor);
    }
}

void PinCanvas::connect_toolbar(PinToolbar *toolbar, CanvasView *view) {
    connect(toolbar, &Toolbar::tool_changed, this, [this, toolbar, view](const QString &name) { on_tool_changed(name, toolbar, view); });
    connect(toolbar, &Toolbar::undo_clicked, this, [this] { undo_stack->undo(); });
    connect(toolbar, &Toolbar::redo_clicked, this, [this] { undo_stack->redo(); });
    toolbar->bind_canvas(view);
    // Saving and copying stay with the window.
    connect(toolbar, &Toolbar::save_clicked, parent_window, &PinWindow::save_image);
    connect(toolbar, &Toolbar::quick_save_clicked, parent_window, &PinWindow::quick_save_image);
    connect(toolbar, &Toolbar::copy_clicked, parent_window, &PinWindow::copy_to_clipboard);
    connect(toolbar, &Toolbar::upload_clicked, parent_window, &PinWindow::upload_image);
    undo_stack->print_stack_status();
}

void PinCanvas::on_tool_changed(const QString &tool_name, PinToolbar *toolbar, CanvasView *view) {
    if (!tool_name.isEmpty() && tool_name != "cursor") {
        if (!activate_tool(tool_name)) return;
        parent_window->ocr_manager()->set_drawing_mode(true);
        if (toolbar && tool_controller) toolbar->show_tool_style(tool_name, tool_controller->ctx, scene);
        // Focus back to the view.
        QTimer::singleShot(0, view, [view = QPointer<CanvasView>(view)] {
            if (view) view->setFocus();
        });
    } else {
        deactivate_tool();
        parent_window->ocr_manager()->set_drawing_mode(false);
    }
}

QImage PinCanvas::export_to_image(const QSize &size, double dpr) {
    QImage image(static_cast<int>(size.width() * dpr), static_cast<int>(size.height() * dpr), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(dpr);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    render_to_painter(&painter, QRectF(0, 0, size.width(), size.height()));
    painter.end();
    return image;
}

void PinCanvas::cleanup() {
    // Leave editing while the scene still exists.
    deactivate_tool();
    // Commands hold items, which hold the scene.
    if (undo_stack) undo_stack->clear();
    // The current tool may hold items.
    if (tool_controller && tool_controller->current_tool) {
        tool_controller->current_tool->on_deactivate(tool_controller->ctx);
        tool_controller->current_tool = nullptr;
    }
    if (scene) {
        scene->deleteLater();
        scene = nullptr;
        undo_stack = nullptr;
        tool_controller = nullptr;
    }
}

void PinCanvas::invalidate_cache() {
    if (scene) scene->invalidate(scene->sceneRect());
}
}
