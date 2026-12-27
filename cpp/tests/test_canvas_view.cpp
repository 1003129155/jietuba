#include "test_fonts.h"
#include "canvas/handle_editor.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/arrow_styled_item.h"
#include "canvas/items/background_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/item_clone.h"
#include "canvas/items/line_item.h"
#include "canvas/items/polyline_item.h"
#include <QInputMethodEvent>
#include <QTextCursor>
#include "canvas/items/watermark_item.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/smart_erase_fill.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/text_item.h"
#include "canvas/scene.h"
#include "canvas/selection_model.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "canvas/view.h"
#include "settings/tool_settings.h"
#include "tools/controller.h"
#include "tools/cursor_manager.h"
#include "tools/highlighter.h"
#include "tools/mosaic.h"
#include <QApplication>
#include <QDir>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QMouseEvent>
#include <QPainter>
#include <QStyleOptionGraphicsItem>
#include <QPointer>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <memory>
#include <typeinfo>
#include <vector>

using namespace jietuba;

namespace {
constexpr int W = 500;
constexpr int H = 380;
const QColor RED("#FF3B30");

QString font_family;

QFont text_font(int point_size = 16) { return QFont(font_family, point_size); }

TextItem *new_text(const QString &text = "note", const QPointF &pos = QPointF(0, 0), int point_size = 16) {
    return new TextItem(text, pos, text_font(point_size), QColor("black"));
}

StrokeItem *new_stroke(double width = 4.0, bool highlighter = false) {
    QPainterPath path(QPointF(0, 0));
    path.lineTo(QPointF(100, 0));
    return new StrokeItem(path, QPen(QColor("#FF0000"), width), highlighter);
}

std::optional<EditHandle> handle_of(LayerEditor &editor, HandleType type) {
    for (const auto &handle : editor.handles)
        if (handle.handle_type == type) return handle;
    return std::nullopt;
}

std::vector<EditHandle> handles_of(LayerEditor &editor, HandleType type) {
    std::vector<EditHandle> found;
    for (const auto &handle : editor.handles)
        if (handle.handle_type == type) found.push_back(handle);
    return found;
}

// Where a handle is drawn (its anchor plus a screen offset), in scene coordinates.
QPointF handle_point(CanvasView *view, const EditHandle &handle) {
    return view->mapToScene(view->smart_edit_controller->layer_editor->screen_center(handle).toPoint());
}

// A full press, drag and release in scene coordinates; the step count must not matter.
void send(CanvasView *view, QEvent::Type type, const QPointF &scene_pos, Qt::MouseButtons buttons = Qt::LeftButton,
          Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    const QPointF view_pos = view->mapFromScene(scene_pos);
    const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, view_pos, QPointF(view->viewport()->mapToGlobal(view_pos.toPoint())), button, buttons, modifiers);
    QApplication::sendEvent(view->viewport(), &event);
    QApplication::processEvents();
}

void gesture(CanvasView *view, const QPointF &start, const QPointF &end, int steps = 5, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    send(view, QEvent::MouseButtonPress, start, Qt::LeftButton, modifiers);
    for (int i = 1; i <= steps; ++i) send(view, QEvent::MouseMove, start + (end - start) * (double(i) / steps), Qt::LeftButton, modifiers);
    send(view, QEvent::MouseButtonRelease, end, Qt::NoButton, modifiers);
}

// The bottom edge's middle: grabs text being edited without placing the caret or hitting a corner handle.
QPointF text_drag_point(TextItem *item) {
    const auto rect = item->mapToScene(item->boundingRect()).boundingRect();
    return QPointF(rect.center().x(), rect.bottom() - 2);
}

template <typename T>
QList<T *> items_of(QGraphicsScene *scene) {
    QList<T *> found;
    for (auto *item : scene->items())
        if (auto *typed = dynamic_cast<T *>(item)) found.append(typed);
    return found;
}

void wheel(CanvasView *view, int delta, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QTest::wheelEvent(view->windowHandle(), QPointF(view->viewport()->rect().center()), QPoint(0, delta), QPoint(), modifiers);
}

PolylineItem *put_polyline(CanvasScene *scene, const QList<QPointF> &points, const QString &style = "single") {
    auto *item = new PolylineItem(points, QPen(RED, 4), style);
    scene->addItem(item);
    scene->undo_stack->push(new AddItemCommand(scene, ItemReference(item)));
    return item;
}

EditHandle polyline_handle(LayerEditor &editor, int id) {
    for (const auto &handle : editor.handles)
        if (handle.id == id) return handle;
    return {};
}

// Every cursor a widget takes, in order: Windows shows each one as it is set.
class CursorLog : public QObject {
public:
    explicit CursorLog(QWidget *widget) : widget_(widget) { widget->installEventFilter(this); }
    QList<Qt::CursorShape> shapes;
protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == widget_ && event->type() == QEvent::CursorChange) shapes.append(widget_->cursor().shape());
        return false;
    }
private:
    QWidget *widget_;
};
}

class CanvasViewTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;
    // Views first: they hold the scenes.
    std::vector<std::unique_ptr<CanvasView>> views_;
    std::vector<std::unique_ptr<CanvasScene>> scenes_;

    std::pair<CanvasScene *, CanvasView *> canvas(const QString &tool = "cursor", bool cross_tool_select = false, const QSize &size = QSize(W, H)) {
        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        auto *scene = scenes_.emplace_back(std::make_unique<CanvasScene>(image, QRectF(QPointF(0, 0), size), true)).get();
        auto *view = views_.emplace_back(std::make_unique<CanvasView>(scene, nullptr, false, cross_tool_select)).get();
        view->resize(size);
        view->show();
        // Without an active scene hasFocus() is always false and text editing never starts.
        QEvent activate(QEvent::WindowActivate);
        QApplication::sendEvent(view->viewport(), &activate);
        scene->selection_model->initialize_confirmed_rect(QRectF(QPointF(0, 0), size));
        if (tool != "cursor") scene->tool_controller->activate(tool);
        return {scene, view};
    }

    RectItem *put_rect(CanvasScene *scene) {
        auto *item = new RectItem(QRectF(60, 60, 140, 90), QPen(RED, 4));
        scene->addItem(item);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(item)));
        return item;
    }

    TextItem *write_text(CanvasScene *scene, CanvasView *view, const QString &text = "hello") {
        gesture(view, QPointF(120, 120), QPointF(120, 120), 1);
        const auto texts = items_of<TextItem>(scene);
        if (texts.isEmpty()) return nullptr;
        texts.first()->setPlainText(text);
        QApplication::processEvents();
        return texts.first();
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
        // The offscreen platform has no font directory; text needs a real font for its geometry.
        const int font_id = QFontDatabase::addApplicationFont(system_font_file("arial.ttf"));
        QVERIFY(font_id >= 0);
        font_family = QFontDatabase::applicationFontFamilies(font_id).value(0);
    }

    void init() { settings_->clear(); }

    void cleanup() {
        for (auto &view : views_) view->cleanup();
        views_.clear();
        scenes_.clear();
    }

    // ---- One user action, one undo step ----

    void oneGesturePushesExactlyOneCommand_data() {
        QTest::addColumn<QString>("name");
        for (const char *name : {"rect", "pen", "arrow", "ellipse", "mosaic", "number", "text", "move rect", "delete rect"}) QTest::newRow(name) << QString(name);
    }

    void oneGesturePushesExactlyOneCommand() {
        QFETCH(QString, name);
        const QString tool = name == "move rect" || name == "delete rect" ? QString("rect") : name;
        auto [scene, view] = canvas(tool);
        RectItem *existing = nullptr;
        if (name == "move rect" || name == "delete rect") existing = put_rect(scene);
        if (name == "delete rect") view->smart_edit_controller->select_item(existing);
        QApplication::processEvents();
        const int before = scene->undo_stack->count();
        if (name == "number") {
            gesture(view, QPointF(120, 120), QPointF(120, 120), 1);
        } else if (name == "text") {
            auto *item = write_text(scene, view);
            QVERIFY(item);
            view->end_text_edit(item);
        } else if (name == "move rect") {
            gesture(view, QPointF(60, 105), QPointF(160, 175), 6);
            QCOMPARE(existing->scenePos(), QPointF(100, 70));
        } else if (name == "delete rect") {
            view->smart_edit_controller->delete_selected();
            QVERIFY(!existing->scene());
        } else {
            gesture(view, QPointF(60, 60), QPointF(220, 170), name == "pen" || name == "mosaic" ? 12 : 5);
        }
        QApplication::processEvents();
        QCOMPARE(scene->undo_stack->count() - before, 1);
        // The step undoes completely.
        scene->undo_stack->undo();
        if (name == "move rect") QCOMPARE(existing->scenePos(), QPointF(0, 0));
        if (name == "delete rect") QCOMPARE(existing->scene(), scene);
    }

    void pressingWithoutMovingLeavesNoTrace() {
        auto [scene, view] = canvas("rect");
        auto *item = put_rect(scene);
        view->smart_edit_controller->select_item(item);
        QApplication::processEvents();
        const int before = scene->undo_stack->count();
        send(view, QEvent::MouseButtonPress, QPointF(60, 105));
        send(view, QEvent::MouseButtonRelease, QPointF(60, 105), Qt::NoButton);
        QCOMPARE(scene->undo_stack->count(), before);
    }

    void draggingTextWhileEditingCanBeUndone() {
        auto [scene, view] = canvas("text");
        auto *item = write_text(scene, view);
        QVERIFY(item && item->is_editing());
        const QPointF start = item->pos();
        const int before = scene->undo_stack->count();
        const auto edge = text_drag_point(item);
        gesture(view, edge, edge + QPointF(60, 45), 4);
        QVERIFY(!view->text_drag->active);
        QVERIFY(item->pos() != start);
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QCOMPARE(item->pos(), start);
    }

    // ---- Width, opacity and line style of the selection ----

    void opacityLivesOnTheColourNotTheItem() {
        auto [scene, view] = canvas();
        auto *untouched = new_stroke();
        scene->addItem(untouched);
        view->apply_opacity_change_to_selection(0.2);
        QVERIFY(std::abs(*untouched->get_visual_opacity() - 1.0) < 0.01);
        auto *item = new_stroke();
        scene->addItem(item);
        view->smart_edit_controller->set_selected_item(item);
        view->apply_opacity_change_to_selection(0.5);
        QVERIFY(std::abs(*item->get_visual_opacity() - 0.5) < 0.01);
        // Item-level opacity would blend twice on export.
        QCOMPARE(item->opacity(), 1.0);
        view->apply_opacity_change_to_selection(5.0);
        QVERIFY(std::abs(*item->get_visual_opacity() - 1.0) < 0.01);
        view->apply_opacity_change_to_selection(-1.0);
        QVERIFY(std::abs(*item->get_visual_opacity()) < 0.01);
        // Width changes keep the opacity.
        view->apply_opacity_change_to_selection(0.25);
        view->apply_toolbar_width(8);
        QVERIFY(std::abs(*item->get_visual_opacity() - 0.25) < 0.01);
        QVERIFY(std::abs(*item->get_stroke_width() - 8.0) < 1e-6);
    }

    void cleanupIsIdempotent() {
        auto [scene, view] = canvas();
        Q_UNUSED(scene);
        view->cleanup();
        view->cleanup();
        // Late callbacks after cleanup are ignored.
        view->request_handles_repaint();
        view->update_edit_handles();
    }

    // ---- Handles: text ----

    void activeTextEditStartsScaleDragOnFirstPress() {
        auto [scene, view] = canvas("text", false, QSize(400, 200));
        auto *item = new TextItem("edit me", QPointF(10, 10), text_font(), QColor("black"));
        scene->addItem(item);
        view->enter_text_edit_mode(item);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto handle = *handle_of(*editor, HandleType::TEXT_SCALE);
        const double initial = item->font_point_size();
        send(view, QEvent::MouseButtonPress, handle.position);
        QVERIFY(editor->dragging_handle && editor->dragging_handle->id == handle.id);
        QVERIFY(!view->text_drag->active);
        send(view, QEvent::MouseMove, handle.position + QPointF(30, 15));
        send(view, QEvent::MouseButtonRelease, handle.position + QPointF(30, 15), Qt::NoButton);
        QVERIFY(item->font_point_size() > initial);
        QVERIFY(scene->undo_stack->canUndo());
        scene->undo_stack->undo();
        QVERIFY(std::abs(item->font_point_size() - initial) < 1e-6);
    }

    // ---- Handles: strokes and shapes ----

    void aSecondStrokeResizeCompounds() {
        QGraphicsScene scene(0, 0, 800, 600);
        QPainterPath path(QPointF(0, 0));
        path.lineTo(QPointF(100, 50));
        auto *item = new StrokeItem(path, QPen(QColor("black"), 4));
        scene.addItem(item);
        LayerEditor editor;
        editor.start_edit(item);
        const double original = item->sceneBoundingRect().width();
        auto handle = *handle_of(editor, HandleType::CORNER_BR);
        editor.start_drag(handle, handle.position);
        editor.drag_to(handle.position + QPointF(100, 50));
        editor.end_drag();
        const double first = item->sceneBoundingRect().width();
        QVERIFY(first > original * 1.5);
        // Grabbing the same handle again continues from the new size.
        editor.start_edit(item);
        handle = *handle_of(editor, HandleType::CORNER_BR);
        editor.start_drag(handle, handle.position);
        editor.drag_to(handle.position + QPointF(40, 20));
        editor.end_drag();
        const double second = item->sceneBoundingRect().width();
        QVERIFY(second > first);
        QVERIFY(std::abs(second - (original + 140)) <= 5);
    }

    void rectHandlesResizeRotateAndDeleteThroughTheView() {
        auto [scene, view] = canvas("rect");
        auto *item = put_rect(scene);
        // A plain click of the matching tool selects it.
        send(view, QEvent::MouseButtonPress, QPointF(60, 105));
        send(view, QEvent::MouseButtonRelease, QPointF(60, 105), Qt::NoButton);
        QCOMPARE(view->smart_edit_controller->selected_item(), item);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        QVERIFY(editor->is_editing());

        // The bottom-right corner resizes, as one undo step.
        const int before = scene->undo_stack->count();
        const auto corner = handle_point(view, *handle_of(*editor, HandleType::CORNER_BR));
        gesture(view, corner, corner + QPointF(40, 30), 4);
        QCOMPARE(item->rect(), QRectF(60, 60, 180, 120));
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QCOMPARE(item->rect(), QRectF(60, 60, 140, 90));
        // The left edge moves only that side.
        editor->start_edit(item);
        const auto left = handle_point(view, *handle_of(*editor, HandleType::EDGE_L));
        gesture(view, left, left + QPointF(20, 50), 2);
        QCOMPARE(item->mapRectToScene(item->rect()), QRectF(80, 60, 120, 90));
        scene->undo_stack->undo();

        // The rotate handle turns the item around its centre.
        editor->start_edit(item);
        const auto rotate = handle_point(view, *handle_of(*editor, HandleType::ROTATE));
        const auto centre = item->mapRectToScene(item->rect()).center();
        gesture(view, rotate, QPointF(centre.x() + 120, centre.y()), 4);
        QVERIFY(std::abs(item->rotation()) > 1);
        // Handles follow the rotation instead of the scene bounding box.
        const auto turned = *handle_of(*editor, HandleType::CORNER_BR);
        QCOMPARE(turned.position, item->mapToScene(item->rect().bottomRight()));
        scene->undo_stack->undo();
        QCOMPARE(item->rotation(), 0.0);

        // Rects have no delete button; text does.
        QVERIFY(!handle_of(*editor, HandleType::ITEM_DELETE));
    }

    // A tool shortcut pressed in the middle of a drag keeps what was drawn as one undoable step,
    // as the pen does, instead of leaving a shape behind that undo cannot reach.
    void switchingToolsMidDragKeepsTheShapeUndoable() {
        config_->update_settings("highlighter", {{"draw_mode", HighlighterTool::MODE_RECT}});
        const auto restore = qScopeGuard([this] { config_->reset_tool("highlighter"); });
        for (const QString tool : {"rect", "ellipse", "arrow", "highlighter"}) {
            auto [scene, view] = canvas(tool);
            const auto drawn = [scene] {
                int count = 0;
                for (auto *item : scene->items())
                    if (dynamic_cast<RectItem *>(item) || dynamic_cast<EllipseItem *>(item) || dynamic_cast<ArrowItem *>(item)) ++count;
                return count;
            };
            send(view, QEvent::MouseButtonPress, QPointF(60, 60));
            send(view, QEvent::MouseMove, QPointF(120, 100));
            send(view, QEvent::MouseMove, QPointF(200, 150));
            scene->tool_controller->activate("pen");
            send(view, QEvent::MouseButtonRelease, QPointF(200, 150), Qt::NoButton);
            QVERIFY2(drawn() == 1, qPrintable(tool));
            QVERIFY2(scene->undo_stack->count() == 1, qPrintable(tool));
            scene->undo_stack->undo();
            QVERIFY2(drawn() == 0, qPrintable(tool));
            // Back on the tool, the next drag draws a new shape rather than resizing the old one.
            scene->undo_stack->redo();
            scene->tool_controller->activate(tool);
            gesture(view, QPointF(300, 60), QPointF(380, 120), 4);
            QVERIFY2(drawn() == 2, qPrintable(tool));
            QVERIFY2(scene->undo_stack->count() == 2, qPrintable(tool));
        }
    }

    // A box mosaic resized through its handles goes back to its size on undo.
    void aResizedMosaicBoxIsUndone() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}});
        const auto restore = qScopeGuard([this] { config_->reset_tool("mosaic"); });
        auto [scene, view] = canvas("mosaic");
        gesture(view, QPointF(60, 60), QPointF(200, 150), 4);
        MosaicItem *item = nullptr;
        for (auto *candidate : scene->items())
            if (auto *mosaic = dynamic_cast<MosaicItem *>(candidate)) item = mosaic;
        QVERIFY(item);
        QVERIFY(item->fill_mode());
        const auto drawn = item->rect();
        auto *editor = view->smart_edit_controller->layer_editor.get();
        if (!editor->is_editing()) editor->start_edit(item);
        const int before = scene->undo_stack->count();
        const auto corner = handle_point(view, *handle_of(*editor, HandleType::CORNER_BR));
        gesture(view, corner, corner + QPointF(40, 30), 4);
        const auto resized = item->rect();
        QVERIFY(resized != drawn);
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QCOMPARE(item->rect(), drawn);
        scene->undo_stack->redo();
        QCOMPARE(item->rect(), resized);
    }

    void theTextDeleteButtonRemovesItUndoably() {
        auto [scene, view] = canvas("text");
        auto *item = write_text(scene, view, "remove me");
        QVERIFY(item);
        view->end_text_edit(item);
        view->smart_edit_controller->select_item(item);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto remove = handle_point(view, *handle_of(*editor, HandleType::ITEM_DELETE));
        send(view, QEvent::MouseButtonPress, remove);
        send(view, QEvent::MouseButtonRelease, remove, Qt::NoButton);
        QVERIFY(!item->scene());
        scene->undo_stack->undo();
        QCOMPARE(item->scene(), scene);
        QCOMPARE(item->toPlainText(), QString("remove me"));
    }

    void clearingCommittedTextIsUndoable() {
        auto [scene, view] = canvas("text");
        auto *item = write_text(scene, view, "keep me");
        QVERIFY(item);
        view->end_text_edit(item);
        const int before = scene->undo_stack->count();
        // Editing again and erasing everything removes it, as one undoable step.
        view->enter_text_edit_mode(item);
        QVERIFY(item->is_editing());
        item->setPlainText("   ");
        view->end_text_edit(item);
        QApplication::processEvents();
        QVERIFY(!item->scene() || !item->isVisible());
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QCOMPARE(item->scene(), scene);
        QCOMPARE(item->toPlainText(), QString("keep me"));
    }

    void cornerRadiusHandleRoundsTheRect() {
        auto [scene, view] = canvas("rect");
        auto *item = put_rect(scene);
        view->smart_edit_controller->select_item(item);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto radius = handle_of(*editor, HandleType::CORNER_RADIUS);
        QVERIFY(radius);
        QCOMPARE(item->get_corner_radius(), 0.0);
        const auto radius_point = handle_point(view, *radius);
        gesture(view, radius_point, radius_point + QPointF(20, 20), 3);
        QVERIFY(item->get_corner_radius() > 0);
        scene->undo_stack->undo();
        QCOMPARE(item->get_corner_radius(), 0.0);
    }

    // ---- Polyline drawing ----
private:
    static void press_or_release(CanvasView *view, QEvent::Type type, const QPointF &scene_pos, Qt::MouseButton button) {
        const QPointF view_pos = view->mapFromScene(scene_pos);
        const bool up = type == QEvent::MouseButtonRelease;
        QMouseEvent event(type, view_pos, QPointF(view->viewport()->mapToGlobal(view_pos.toPoint())), button, up ? Qt::NoButton : button, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &event);
        QApplication::processEvents();
    }

    static void click_at(CanvasView *view, const QPointF &scene_pos, Qt::MouseButton button = Qt::LeftButton) {
        press_or_release(view, QEvent::MouseButtonPress, scene_pos, button);
        press_or_release(view, QEvent::MouseButtonRelease, scene_pos, button);
    }

    // What Windows sends for two quick clicks: the second press arrives as a double click.
    static void double_click_at(CanvasView *view, const QPointF &scene_pos) {
        click_at(view, scene_pos);
        press_or_release(view, QEvent::MouseButtonDblClick, scene_pos, Qt::LeftButton);
        press_or_release(view, QEvent::MouseButtonRelease, scene_pos, Qt::LeftButton);
    }

    static void hover_at(CanvasView *view, const QPointF &scene_pos) { send(view, QEvent::MouseMove, scene_pos, Qt::NoButton); }

    std::pair<CanvasScene *, CanvasView *> polyline_canvas(const QString &mode = "polyline") {
        config_->update_settings("arrow", {{"draw_mode", mode}});
        return canvas("arrow");
    }

    static bool placing(CanvasScene *scene) { return scene->tool_controller->is_placing(); }

private slots:
    void clicksPlaceNodesAndADoubleClickEnds() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        auto *controller = view->smart_edit_controller.get();
        const int base = scene->undo_stack->count();
        click_at(view, QPointF(100, 100));
        QVERIFY(placing(scene));
        click_at(view, QPointF(200, 100));
        click_at(view, QPointF(200, 200));
        hover_at(view, QPointF(260, 230));
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        auto *line = items_of<PolylineItem>(scene).first();
        QCOMPARE(line->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100), QPointF(200, 200), QPointF(260, 230)}));
        // While it is placed the line is only a drawing: nothing hovers, selects or handles it.
        hover_at(view, QPointF(150, 100));
        QVERIFY(!controller->hovered_item.get());
        QVERIFY(!controller->selected_item());
        QVERIFY(!line->selection_frame_style());
        QVERIFY(controller->layer_editor->handles.empty());
        QCOMPARE(scene->undo_stack->count(), base);

        double_click_at(view, QPointF(300, 200));
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        QCOMPARE(line->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100), QPointF(200, 200), QPointF(300, 200)}));
        QCOMPARE(scene->undo_stack->count(), base + 1);
        QCOMPARE(controller->selected_item(), line);
        scene->undo_stack->undo();
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        scene->undo_stack->redo();
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        QCOMPARE(items_of<PolylineItem>(scene).first()->points().size(), qsizetype(4));
    }

    void aRightClickEndsTheLineWithoutAddingAPoint() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const int base = scene->undo_stack->count();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        hover_at(view, QPointF(250, 160));
        click_at(view, QPointF(300, 300), Qt::RightButton);
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        QCOMPARE(items_of<PolylineItem>(scene).first()->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100)}));
        QCOMPARE(scene->undo_stack->count(), base + 1);
        QCOMPARE(view->smart_edit_controller->selected_item(), items_of<PolylineItem>(scene).first());

        // The right click was the tool's: its release opens no menu and runs no action. A right
        // click Windows reports as a double click ends the line the same way.
        scene->undo_stack->undo();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        press_or_release(view, QEvent::MouseButtonPress, QPointF(300, 300), Qt::RightButton);
        QVERIFY(view->consume_tool_right_press());
        QVERIFY(!view->consume_tool_right_press());
        scene->undo_stack->undo();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        press_or_release(view, QEvent::MouseButtonDblClick, QPointF(300, 300), Qt::RightButton);
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).first()->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100)}));
        QVERIFY(view->consume_tool_right_press());
    }

    void enterAndEscEndTheLineAndAreNotPassedOn_data() {
        QTest::addColumn<int>("key");
        QTest::newRow("Return") << int(Qt::Key_Return);
        QTest::newRow("Enter") << int(Qt::Key_Enter);
        QTest::newRow("Esc") << int(Qt::Key_Escape);
    }

    void enterAndEscEndTheLineAndAreNotPassedOn() {
        QFETCH(int, key);
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const int base = scene->undo_stack->count();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        hover_at(view, QPointF(250, 160));
        QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
        // The first press is the tool's; the second finds nothing to end and goes to the window.
        QVERIFY(view->route_key_to_tool(&event));
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).first()->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100)}));
        QCOMPARE(scene->undo_stack->count(), base + 1);
        QVERIFY(!view->route_key_to_tool(&event));
    }

    void backspaceAndTheUndoKeyDropNodesAndTheLastOneCancelsTheLine() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        put_rect(scene);
        const int base = scene->undo_stack->count();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        click_at(view, QPointF(200, 200));
        hover_at(view, QPointF(300, 220));
        auto *line = items_of<PolylineItem>(scene).first();
        QTest::keyClick(view, Qt::Key_Backspace);
        QCOMPARE(line->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100), QPointF(300, 220)}));
        // The window's undo key, whatever it is bound to, is the tool's too: the rectangle drawn before stays.
        QKeyEvent bound_undo(QEvent::KeyPress, Qt::Key_U, Qt::AltModifier);
        QVERIFY(view->route_key_to_tool(&bound_undo, true));
        QCOMPARE(line->points(), QList<QPointF>({QPointF(100, 100), QPointF(300, 220)}));
        QCOMPARE(scene->undo_stack->index(), base);
        QVERIFY(placing(scene));
        QTest::keyClick(view, Qt::Key_Backspace);
        QVERIFY(!placing(scene));
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        QCOMPARE(scene->undo_stack->count(), base);
        QCOMPARE(scene->undo_stack->index(), base);
        QCOMPARE(items_of<RectItem>(scene).size(), 1);
        // Nothing is left to take the key: the window's undo takes back the rectangle as before.
        QVERIFY(!view->route_key_to_tool(&bound_undo, true));
    }

    void leavingTheToolTheCanvasOrTheWindowEndsTheLine_data() {
        QTest::addColumn<QString>("how");
        QTest::newRow("another tool") << "tool";
        QTest::newRow("mouse leaves") << "leave";
        QTest::newRow("window loses focus") << "deactivate";
        QTest::newRow("single mode chosen") << "single";
        QTest::newRow("view closed") << "close";
    }

    void leavingTheToolTheCanvasOrTheWindowEndsTheLine() {
        QFETCH(QString, how);
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const int base = scene->undo_stack->count();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        hover_at(view, QPointF(250, 160));
        QVERIFY(placing(scene));
        if (how == "tool") {
            scene->tool_controller->activate("pen");
        } else if (how == "leave") {
            QEvent leave(QEvent::Leave);
            QApplication::sendEvent(view, &leave);
        } else if (how == "deactivate") {
            QEvent deactivate(QEvent::WindowDeactivate);
            QApplication::sendEvent(view->viewport(), &deactivate);
        } else if (how == "close") {
            view->cleanup();
        } else {
            config_->update_settings("arrow", {{"draw_mode", "single"}});
        }
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        QCOMPARE(items_of<PolylineItem>(scene).first()->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100)}));
        QCOMPARE(scene->undo_stack->count(), base + 1);
        // A closed view shows no selection.
        if (how == "close") QVERIFY(!view->smart_edit_controller->selected_item());
    }

    // However it ends, a line with nothing placed beyond its start leaves no item and no undo step.
    void anUnfinishedPolylineLeavesNoItemOrUndoStep() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const QPointF a(60, 60), b(240, 110);
        for (int i = 0; i < 12; ++i) {
            click_at(view, a);
            hover_at(view, b);
            QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
            switch (i % 4) {
            case 0: {
                QKeyEvent undo_key(QEvent::KeyPress, Qt::Key_Z, Qt::ControlModifier);
                QVERIFY(view->route_key_to_tool(&undo_key, true));
                break;
            }
            case 1: click_at(view, b, Qt::RightButton); break;
            case 2: {
                QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QVERIFY(view->route_key_to_tool(&esc));
                break;
            }
            default: press_or_release(view, QEvent::MouseButtonDblClick, a, Qt::LeftButton); break;
            }
            QVERIFY(!placing(scene));
            QVERIFY(items_of<PolylineItem>(scene).isEmpty());
            QCOMPARE(scene->undo_stack->count(), 0);
        }
        // Dragged out and brought back to the start is a short drag, not the start of a line.
        send(view, QEvent::MouseButtonPress, a);
        send(view, QEvent::MouseMove, b);
        send(view, QEvent::MouseButtonRelease, a, Qt::NoButton);
        QVERIFY(!placing(scene));
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        gesture(view, a, b);
        QCOMPARE(scene->undo_stack->count(), 1);
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).first()->points().size(), qsizetype(2));
    }

    void arrowEndpointsAndControlPointDrag() {
        auto [scene, view] = canvas("arrow");
        auto *arrow = new ArrowItem(QPointF(100, 100), QPointF(300, 100), QPen(RED, 4));
        scene->addItem(arrow);
        view->smart_edit_controller->select_item(arrow);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto end = *handle_of(*editor, HandleType::ARROW_END);
        QCOMPARE(end.position, QPointF(300, 100));
        gesture(view, handle_point(view, end), QPointF(320, 160), 3);
        QCOMPARE(arrow->mapToScene(arrow->end_pos), QPointF(320, 160));
        QVERIFY(!arrow->is_curved());
        const auto control = *handle_of(*editor, HandleType::ARROW_CONTROL);
        const auto control_point = handle_point(view, control);
        gesture(view, control_point, control_point + QPointF(0, -60), 3);
        QVERIFY(arrow->is_curved());
        scene->undo_stack->undo();
        QVERIFY(!arrow->is_curved());
        scene->undo_stack->undo();
        QCOMPARE(arrow->mapToScene(arrow->end_pos), QPointF(300, 100));
    }

    // A line drawn in line mode is selected at once and shows only its two end points, which
    // drag and undo like an arrow's. Freehand mode drops its handles, and a press on it starts a
    // new stroke.
    void aDrawnLineIsEditedByItsEndPoints_data() {
        QTest::addColumn<QString>("kind");
        QTest::newRow("pen") << QString("pen");
        QTest::newRow("highlighter") << QString("highlighter");
    }
    void aDrawnLineIsEditedByItsEndPoints() {
        QFETCH(QString, kind);
        const auto restore = qScopeGuard([this, kind] { config_->reset_tool(kind); });
        config_->update_settings(kind, {{"draw_mode", "line"}});
        auto [scene, view] = canvas(kind);
        gesture(view, QPointF(100, 100), QPointF(300, 180), 5);
        QCOMPARE(items_of<LineItem>(scene).size(), 1);
        auto *line = items_of<LineItem>(scene).first();
        QCOMPARE(line->mapToScene(line->start_pos), QPointF(100, 100));
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(300, 180));
        auto *controller = view->smart_edit_controller.get();
        QCOMPARE(controller->selected_item(), line);
        auto *editor = controller->layer_editor.get();
        QCOMPARE(editor->handles.size(), size_t(2));

        const auto end = *handle_of(*editor, HandleType::ARROW_END);
        QCOMPARE(end.position, QPointF(300, 180));
        gesture(view, handle_point(view, end), QPointF(320, 240), 3);
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(320, 240));
        QCOMPARE(line->mapToScene(line->start_pos), QPointF(100, 100));
        const auto start = *handle_of(*editor, HandleType::ARROW_START);
        gesture(view, handle_point(view, start), QPointF(60, 140), 3);
        QCOMPARE(line->mapToScene(line->start_pos), QPointF(60, 140));
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(320, 240));
        scene->undo_stack->undo();
        QCOMPARE(line->mapToScene(line->start_pos), QPointF(100, 100));
        scene->undo_stack->undo();
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(300, 180));

        // Clicked again with its own tool in line mode, it is picked rather than drawn over.
        controller->clear_selection(true);
        gesture(view, QPointF(200, 140), QPointF(200, 140), 1);
        QCOMPARE(controller->selected_item(), line);
        QCOMPARE(items_of<StrokeItem>(scene).size(), 1);

        config_->update_settings(kind, {{"draw_mode", "freehand"}});
        QVERIFY(!controller->selected_item());
        gesture(view, QPointF(200, 140), QPointF(260, 60), 5);
        QCOMPARE(items_of<LineItem>(scene).size(), 1);
        QCOMPARE(items_of<StrokeItem>(scene).size(), 2);
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(300, 180));
    }

    // Shift snaps the end being drawn or dragged around the other end, also when it goes down or
    // up while the mouse rests.
    void shiftSnapsALineAndItsEndPoints() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("pen"); });
        config_->update_settings("pen", {{"draw_mode", "line"}});
        config_->set_shift_line_angle(45);
        auto [scene, view] = canvas("pen");
        const auto shift = [view = view](bool down) {
            QKeyEvent event(down ? QEvent::KeyPress : QEvent::KeyRelease, Qt::Key_Shift, down ? Qt::ShiftModifier : Qt::NoModifier);
            QApplication::sendEvent(view, &event);
        };
        send(view, QEvent::MouseButtonPress, QPointF(100, 100));
        send(view, QEvent::MouseMove, QPointF(300, 180));
        QCOMPARE(items_of<LineItem>(scene).size(), 1);
        auto *line = items_of<LineItem>(scene).first();
        QCOMPARE(line->end_pos, QPointF(300, 180));
        shift(true);
        QCOMPARE(line->end_pos, QPointF(300, 100));
        shift(false);
        QCOMPARE(line->end_pos, QPointF(300, 180));
        shift(true);
        send(view, QEvent::MouseButtonRelease, QPointF(300, 180), Qt::NoButton);
        shift(false);
        QCOMPARE(line->end_pos, QPointF(300, 100));
        auto *controller = view->smart_edit_controller.get();
        QCOMPARE(controller->selected_item(), line);
        auto *editor = controller->layer_editor.get();
        const auto near = [](const QPointF &a, const QPointF &b) { return QLineF(a, b).length() < 1e-6; };

        // (260, 250) is 43 degrees from the start: the end lands on the diagonal.
        gesture(view, handle_point(view, *handle_of(*editor, HandleType::ARROW_END)), QPointF(260, 250), 3, Qt::ShiftModifier);
        QVERIFY(near(line->mapToScene(line->end_pos), QPointF(255, 255)));
        QCOMPARE(line->mapToScene(line->start_pos), QPointF(100, 100));
        scene->undo_stack->undo();
        QCOMPARE(line->end_pos, QPointF(300, 100));

        // The start snaps around the end: (120, 290) is 47 degrees from (300, 100).
        gesture(view, handle_point(view, *handle_of(*editor, HandleType::ARROW_START)), QPointF(120, 290), 3, Qt::ShiftModifier);
        QVERIFY(near(line->mapToScene(line->start_pos), QPointF(115, 285)));
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(300, 100));
        scene->undo_stack->undo();

        const QPointF grab = handle_point(view, *handle_of(*editor, HandleType::ARROW_END));
        send(view, QEvent::MouseButtonPress, grab);
        send(view, QEvent::MouseMove, QPointF(260, 250));
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(260, 250));
        shift(true);
        QVERIFY(near(line->mapToScene(line->end_pos), QPointF(255, 255)));
        QCOMPARE(editor->handles.size(), size_t(2));
        QVERIFY(near(handle_of(*editor, HandleType::ARROW_END)->position, QPointF(255, 255)));
        shift(false);
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(260, 250));
        send(view, QEvent::MouseButtonRelease, QPointF(260, 250), Qt::NoButton);
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(260, 250));
        // Shift outside a drag leaves the line alone.
        shift(true);
        shift(false);
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(260, 250));

        // At "any angle" Shift snaps nothing.
        config_->set_shift_line_angle(0);
        gesture(view, handle_point(view, *handle_of(*editor, HandleType::ARROW_END)), QPointF(280, 230), 3, Qt::ShiftModifier);
        QCOMPARE(line->mapToScene(line->end_pos), QPointF(280, 230));
    }

    void bendHandlesAppearOnLongBentArrows() {
        auto [scene, view] = canvas("arrow");
        auto *arrow = new ArrowItem(QPointF(100, 160), QPointF(400, 160), QPen(RED, 4));
        scene->addItem(arrow);
        auto *stub = new ArrowItem(QPointF(100, 320), QPointF(180, 320), QPen(RED, 4));
        stub->set_control_point(QPointF(140, 300));
        scene->addItem(stub);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        view->smart_edit_controller->select_item(stub);
        QVERIFY(handles_of(*editor, HandleType::ARROW_BEND).empty());
        view->smart_edit_controller->select_item(arrow);
        QVERIFY(handles_of(*editor, HandleType::ARROW_BEND).empty());
        const auto control_point = handle_point(view, *handle_of(*editor, HandleType::ARROW_CONTROL));
        gesture(view, control_point, control_point + QPointF(0, -60), 3);
        const auto bends = handles_of(*editor, HandleType::ARROW_BEND);
        QCOMPARE(bends.size(), size_t(2));
        QVERIFY(!arrow->has_bend_points());
        for (const auto &bend : bends) QVERIFY(arrow->path().contains(arrow->mapFromScene(bend.position)));

        const auto grab = handle_point(view, bends[1]);
        gesture(view, grab, grab + QPointF(0, 90), 4);
        QVERIFY(arrow->has_bend_points());
        QVERIFY(QLineF(arrow->mapToScene(arrow->bend_points()[1]), grab + QPointF(0, 90)).length() < 1.5);
        QVERIFY(arrow->path().contains(arrow->mapFromScene(grab + QPointF(0, 90))));
        const auto s_path = arrow->path();
        scene->undo_stack->undo();
        QVERIFY(!arrow->has_bend_points());
        QVERIFY(arrow->is_curved());
        scene->undo_stack->redo();
        QVERIFY(arrow->has_bend_points());
        QCOMPARE(arrow->path(), s_path);

        // Stored bend points stay editable after the arrow is shortened below the spacing.
        const auto end_point = handle_point(view, *handle_of(*editor, HandleType::ARROW_END));
        gesture(view, end_point, QPointF(150, 160), 4);
        QCOMPARE(handles_of(*editor, HandleType::ARROW_BEND).size(), size_t(2));
        // A style change records no bend points and leaves them alone.
        auto old_state = view->smart_edit_controller->layer_editor->capture_state(arrow).value();
        old_state.remove("bend_points");
        old_state["arrow_style"] = arrow->arrow_style();
        auto new_state = old_state;
        new_state["arrow_style"] = QString("double");
        scene->undo_stack->push(new EditItemCommand(ItemReference(arrow), old_state, new_state));
        QCOMPARE(arrow->arrow_style(), QString("double"));
        QVERIFY(arrow->has_bend_points());
        scene->undo_stack->undo();
        QCOMPARE(arrow->arrow_style(), QString("single"));
        QVERIFY(arrow->has_bend_points());
    }

    // ---- Polyline editing ----

    void aPolylinePointDragsAsOneUndoStep() {
        auto [scene, view] = canvas("arrow");
        const QList<QPointF> original{{60, 60}, {200, 60}, {200, 200}, {350, 200}};
        auto *poly = put_polyline(scene, original);
        view->smart_edit_controller->select_item(poly);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const int before = scene->undo_stack->count();
        const auto grab = handle_point(view, polyline_handle(*editor, 301));
        gesture(view, grab, grab + QPointF(30, 40), 4);
        QCOMPARE(poly->points(), (QList<QPointF>{{60, 60}, {230, 100}, {200, 200}, {350, 200}}));
        QCOMPARE(scene->undo_stack->count() - before, 1);
        QCOMPARE(polyline_handle(*editor, 301).position, QPointF(230, 100));
        scene->undo_stack->undo();
        QCOMPARE(poly->points(), original);
        scene->undo_stack->redo();
        QCOMPARE(poly->points()[1], QPointF(230, 100));
        scene->undo_stack->undo();
        // The state a drag records carries the points, so an undo anywhere restores them.
        const auto state = editor->capture_state(poly);
        QVERIFY(state && state->value("points").toList().size() == 4);
        // A point only clicked changes nothing and records nothing.
        const int count = scene->undo_stack->count();
        const auto first = handle_point(view, polyline_handle(*editor, 300));
        gesture(view, first, first, 1);
        QCOMPARE(scene->undo_stack->count(), count);
        QCOMPARE(poly->points(), original);
    }

    void draggingAnInsertHandleAddsAPointAsOneUndoStep() {
        auto [scene, view] = canvas("arrow");
        const QList<QPointF> original{{60, 60}, {200, 60}, {200, 200}, {350, 200}};
        auto *poly = put_polyline(scene, original);
        view->smart_edit_controller->select_item(poly);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const int before = scene->undo_stack->count();
        const auto grab = handle_point(view, polyline_handle(*editor, 600));
        QCOMPARE(grab, QPointF(130, 60));
        gesture(view, grab, grab + QPointF(0, 40), 4);
        QCOMPARE(poly->points(), (QList<QPointF>{{60, 60}, {130, 100}, {200, 60}, {200, 200}, {350, 200}}));
        QCOMPARE(scene->undo_stack->count() - before, 1);
        // The new point is an ordinary one now, and the segments around it have their own middle handles.
        QCOMPARE(handles_of(*editor, HandleType::POLYLINE_POINT).size(), size_t(5));
        QVERIFY(!handles_of(*editor, HandleType::POLYLINE_INSERT).empty());
        scene->undo_stack->undo();
        QCOMPARE(poly->points(), original);
        scene->undo_stack->redo();
        QCOMPARE(poly->points().size(), qsizetype(5));
        scene->undo_stack->undo();
        // Only clicked, the middle handle leaves the line as it was, with nothing to undo.
        const int index = scene->undo_stack->index();
        gesture(view, grab, grab, 1);
        QCOMPARE(poly->points(), original);
        QCOMPARE(scene->undo_stack->index(), index);
        QCOMPARE(handles_of(*editor, HandleType::POLYLINE_POINT).size(), size_t(4));
    }

    void aPolylinePointDroppedOnANeighbourMerges() {
        auto [scene, view] = canvas("arrow");
        const QList<QPointF> original{{60, 60}, {200, 60}, {200, 200}, {350, 200}};
        auto *poly = put_polyline(scene, original);
        view->smart_edit_controller->select_item(poly);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const int before = scene->undo_stack->count();
        // Within a handle's side of the next point: the dragged one is gone.
        gesture(view, handle_point(view, polyline_handle(*editor, 301)), QPointF(200, 192), 4);
        QCOMPARE(poly->points(), (QList<QPointF>{{60, 60}, {200, 200}, {350, 200}}));
        QCOMPARE(handles_of(*editor, HandleType::POLYLINE_POINT).size(), size_t(3));
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QCOMPARE(poly->points(), original);
        // A last point dropped on the one before it goes too.
        gesture(view, handle_point(view, polyline_handle(*editor, 303)), QPointF(205, 205), 4);
        QCOMPARE(poly->points(), (QList<QPointF>{{60, 60}, {200, 60}, {200, 200}}));
        scene->undo_stack->undo();
        // Just outside the handle's side, nothing merges.
        gesture(view, handle_point(view, polyline_handle(*editor, 301)), QPointF(200, 180), 4);
        QCOMPARE(poly->points().size(), qsizetype(4));
        scene->undo_stack->undo();
        // A point only clicked stays even where it sits close to its neighbour already.
        auto *tight = put_polyline(scene, {{60, 300}, {66, 300}, {250, 300}});
        view->smart_edit_controller->select_item(tight);
        const int count = scene->undo_stack->count();
        const auto crowded = handle_point(view, polyline_handle(*editor, 301));
        gesture(view, crowded, crowded, 1);
        QCOMPARE(tight->points().size(), qsizetype(3));
        QCOMPARE(scene->undo_stack->count(), count);
    }

    void anArrowStyleChangeIsOneUndoStepForArrowsAndPolylines() {
        auto [scene, view] = canvas("arrow");
        auto *poly = put_polyline(scene, {{60, 60}, {200, 60}, {200, 200}});
        auto *arrow = new ArrowItem(QPointF(260, 300), QPointF(420, 300), QPen(RED, 4));
        scene->addItem(arrow);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(arrow)));
        auto *controller = view->smart_edit_controller.get();
        // Nothing selected: nothing to change.
        const int base = scene->undo_stack->count();
        view->apply_arrow_style_change_to_selection("double");
        QCOMPARE(scene->undo_stack->count(), base);

        controller->select_item(poly);
        const auto before_path = poly->path();
        view->apply_arrow_style_change_to_selection("double");
        QCOMPARE(poly->arrow_style(), QString("double"));
        QVERIFY(poly->path() != before_path);
        QCOMPARE(scene->undo_stack->count() - base, 1);
        // The same style and a style that does not exist record nothing.
        view->apply_arrow_style_change_to_selection("double");
        view->apply_arrow_style_change_to_selection("no-such-style");
        QCOMPARE(poly->arrow_style(), QString("double"));
        QCOMPARE(scene->undo_stack->count() - base, 1);
        scene->undo_stack->undo();
        QCOMPARE(poly->arrow_style(), QString("single"));
        QCOMPARE(poly->path(), before_path);
        scene->undo_stack->redo();
        QCOMPARE(poly->arrow_style(), QString("double"));
        // The points survive the style steps.
        QCOMPARE(poly->points().size(), qsizetype(3));

        controller->select_item(arrow);
        view->apply_arrow_style_change_to_selection("bar");
        QCOMPARE(arrow->arrow_style(), QString("bar"));
        scene->undo_stack->undo();
        QCOMPARE(arrow->arrow_style(), QString("single"));
        QCOMPARE(ArrowStyleCommand(ItemReference(arrow), "single", "bar").text(), QString("Change Arrow Style"));
    }

    void numberHandlesAdjustAndDelete() {
        auto [scene, view] = canvas("number");
        auto *number = new NumberItem(3, QPointF(200, 200), 20.0, RED);
        scene->addItem(number);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(number)));
        view->smart_edit_controller->select_item(number);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto increment = handle_of(*editor, HandleType::NUMBER_INCREMENT);
        const auto decrement = handle_of(*editor, HandleType::NUMBER_DECREMENT);
        QVERIFY(increment && decrement);
        QVERIFY(LayerEditor::is_number_adjust_handle(increment));
        const auto click_handle = [&](HandleType type) {
            const auto point = handle_point(view, *handle_of(*editor, type));
            send(view, QEvent::MouseButtonPress, point);
            send(view, QEvent::MouseButtonRelease, point, Qt::NoButton);
        };
        click_handle(HandleType::NUMBER_INCREMENT);
        QCOMPARE(number->number, 4);
        click_handle(HandleType::NUMBER_DECREMENT);
        click_handle(HandleType::NUMBER_DECREMENT);
        QCOMPARE(number->number, 2);
        // Rapid clicks on one number merge into one step.
        scene->undo_stack->undo();
        QCOMPARE(number->number, 3);
        click_handle(HandleType::NUMBER_DELETE);
        QVERIFY(!number->scene());
        scene->undo_stack->undo();
        QCOMPARE(number->scene(), scene);
    }

    void numberPointerTogglesDragsAndRemembersItsTip() {
        auto [scene, view] = canvas("number");
        auto *number = new NumberItem(1, QPointF(200, 200), 20.0, RED);
        scene->addItem(number);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(number)));
        view->smart_edit_controller->select_item(number);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        QCOMPARE(handle_of(*editor, HandleType::NUMBER_ARROW)->position, QPointF(180, 220));
        QCOMPARE(handle_of(*editor, HandleType::NUMBER_LABEL)->position, QPointF(220, 220));
        QVERIFY(!handle_of(*editor, HandleType::NUMBER_ARROW_TIP));
        const auto click = [&](HandleType type) {
            const auto point = handle_point(view, *handle_of(*editor, type));
            send(view, QEvent::MouseButtonPress, point);
            send(view, QEvent::MouseButtonRelease, point, Qt::NoButton);
        };
        // Turned on for the first time, it points three radii to the right.
        click(HandleType::NUMBER_ARROW);
        QCOMPARE(number->arrow_tip(), std::optional<QPointF>(QPointF(60, 0)));
        QCOMPARE(handle_of(*editor, HandleType::NUMBER_ARROW_TIP)->position, QPointF(260, 200));
        const int before_drag = scene->undo_stack->count();
        gesture(view, QPointF(260, 200), QPointF(200, 300));
        QCOMPARE(number->arrow_tip(), std::optional<QPointF>(QPointF(0, 100)));
        QCOMPARE(number->pos(), QPointF(200, 200));
        QCOMPARE(scene->undo_stack->count(), before_drag + 1);
        // Off and on again, it comes back where it was.
        click(HandleType::NUMBER_ARROW);
        QVERIFY(!number->arrow_tip());
        QVERIFY(!handle_of(*editor, HandleType::NUMBER_ARROW_TIP));
        click(HandleType::NUMBER_ARROW);
        QCOMPARE(number->arrow_tip(), std::optional<QPointF>(QPointF(0, 100)));
        scene->undo_stack->undo();
        QVERIFY(!number->arrow_tip());
        scene->undo_stack->undo();
        QCOMPARE(number->arrow_tip(), std::optional<QPointF>(QPointF(0, 100)));
        scene->undo_stack->undo();
        QCOMPARE(number->arrow_tip(), std::optional<QPointF>(QPointF(60, 0)));
        // Dragged back into the circle, the pointer goes.
        gesture(view, QPointF(260, 200), QPointF(205, 200));
        QVERIFY(!number->arrow_tip());
        scene->undo_stack->undo();
        QCOMPARE(number->arrow_tip(), std::optional<QPointF>(QPointF(60, 0)));
        // A short tail ending under the X button: its tip is still the one grabbed there.
        number->set_arrow_tip(QPointF(20, -20));
        editor->refresh_handles();
        QCOMPARE(editor->hit_test(QPointF(220, 180))->handle_type, HandleType::NUMBER_ARROW_TIP);
        QCOMPARE(editor->hit_test(QPointF(226, 186))->handle_type, HandleType::NUMBER_DELETE);
    }

    void numberLabelIsTypedBesideItAndMovesWithIt() {
        auto [scene, view] = canvas("number");
        auto *number = new NumberItem(1, QPointF(200, 200), 20.0, RED);
        scene->addItem(number);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(number)));
        view->smart_edit_controller->select_item(number);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto button = handle_point(view, *handle_of(*editor, HandleType::NUMBER_LABEL));
        send(view, QEvent::MouseButtonPress, button);
        send(view, QEvent::MouseButtonRelease, button, Qt::NoButton);
        auto *label = number->label();
        QVERIFY(label && label->is_editing());
        QCOMPARE(view->get_active_text_item(), label);
        // Just right of the circle, 0.3 radii away, centred on it.
        QCOMPARE(label->anchor(), QPointF(26, 0));
        for (const QChar ch : QString("note")) {
            QKeyEvent typed(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QString(ch));
            QApplication::sendEvent(view->viewport(), &typed);
        }
        QCOMPARE(label->toPlainText(), QString("note"));
        QCOMPARE(label->pos().y(), -label->boundingRect().height() / 2);
        // A click elsewhere ends typing in one undo step; the number stays selected.
        const int typed_at = scene->undo_stack->count();
        send(view, QEvent::MouseButtonPress, QPointF(60, 60));
        send(view, QEvent::MouseButtonRelease, QPointF(60, 60), Qt::NoButton);
        QVERIFY(!label->is_editing());
        QCOMPARE(scene->undo_stack->count(), typed_at + 1);
        QCOMPARE(view->smart_edit_controller->selected_item(), number);
        // Moving the number takes the label along.
        const auto label_at = label->scenePos();
        gesture(view, QPointF(200, 200), QPointF(230, 200));
        QCOMPARE(number->pos(), QPointF(230, 200));
        QCOMPARE(label->scenePos(), label_at + QPointF(30, 0));
        // Dragging the label moves it alone.
        const auto grab = label->sceneBoundingRect().center().toPoint();
        gesture(view, grab, grab + QPoint(0, 40));
        QCOMPARE(number->pos(), QPointF(230, 200));
        QCOMPARE(label->anchor(), QPointF(26, 40));
        QVERIFY(!label->is_editing());
        scene->undo_stack->undo();
        QCOMPARE(label->anchor(), QPointF(26, 0));
        scene->undo_stack->undo();
        QCOMPARE(number->pos(), QPointF(200, 200));
        scene->undo_stack->undo();
        QVERIFY(!label->isVisible());
        QCOMPARE(number->label_text(), QString());
        scene->undo_stack->redo();
        QCOMPARE(number->label_text(), QString("note"));
        // A click on the label without a drag types in it again.
        const auto again = label->sceneBoundingRect().center().toPoint();
        send(view, QEvent::MouseButtonPress, again);
        send(view, QEvent::MouseButtonRelease, again, Qt::NoButton);
        QVERIFY(label->is_editing());
    }

    void deletingANumberWhileTypingInItsLabelKeepsTheText() {
        auto [scene, view] = canvas("number");
        auto *number = new NumberItem(1, QPointF(200, 200), 20.0, RED);
        scene->addItem(number);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(number)));
        view->smart_edit_controller->select_item(number);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        number->begin_label_edit();
        QKeyEvent typed(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, "x");
        QApplication::sendEvent(view->viewport(), &typed);
        const auto remove = handle_point(view, *handle_of(*editor, HandleType::NUMBER_DELETE));
        send(view, QEvent::MouseButtonPress, remove);
        send(view, QEvent::MouseButtonRelease, remove, Qt::NoButton);
        QVERIFY(!number->scene());
        scene->undo_stack->undo();
        QCOMPARE(number->scene(), scene);
        QCOMPARE(number->label_text(), QString("x"));
        scene->undo_stack->undo();
        QCOMPARE(number->label_text(), QString());
    }

    // A real mouse reports a drag a pixel or two at a time: undo still goes back to where it began.
    void slowDragsOfANumberAndItsLabelUndoToWhereTheyBegan() {
        auto [scene, view] = canvas("number");
        auto *number = new NumberItem(1, QPointF(200, 200), 20.0, RED);
        scene->addItem(number);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(number)));
        view->smart_edit_controller->select_item(number);
        gesture(view, QPointF(200, 200), QPointF(215, 200), 15);
        QCOMPARE(number->pos(), QPointF(215, 200));
        scene->undo_stack->undo();
        QCOMPARE(number->pos(), QPointF(200, 200));
        number->set_label("note");
        auto *label = number->label();
        const auto grab = label->sceneBoundingRect().center();
        gesture(view, grab, grab + QPointF(0, 15), 15);
        QCOMPARE(label->anchor(), QPointF(26, 15));
        scene->undo_stack->undo();
        QCOMPARE(label->anchor(), QPointF(26, 0));
    }

    // A number with a label and guide line is one annotation wherever the scene is searched by point or area.
    NumberItem *put_labelled_number(CanvasScene *scene, const QPointF &at, const QPointF &label_anchor) {
        auto *number = new NumberItem(1, at, 20.0, RED);
        scene->addItem(number);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(number)));
        number->apply_extras_state({{"label_guide", true}});
        number->set_label("note", label_anchor);
        return number;
    }

    void erasingANumbersLabelErasesTheNumber() {
        auto [scene, view] = canvas("eraser");
        auto *number = put_labelled_number(scene, QPointF(200, 200), QPointF(26, 0));
        const int before = scene->undo_stack->count();
        const auto label_middle = number->label()->sceneBoundingRect().center();
        gesture(view, label_middle, label_middle + QPointF(4, 0));
        QVERIFY(!number->scene());
        QCOMPARE(scene->undo_stack->count(), before + 1);
        scene->undo_stack->undo();
        QCOMPARE(number->scene(), scene);
        QCOMPARE(number->label_text(), QString("note"));
    }

    // ---- Which items a click selects ----

    void theViewDragsTheItemBelowTheTopText() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        auto *text = new TextItem("cover", QPointF(55, 95), text_font(), QColor("black"));
        scene->addItem(text);
        QVERIFY(text->sceneBoundingRect().contains(QPointF(60, 105)));
        const int before = scene->undo_stack->count();
        gesture(view, QPointF(60, 105), QPointF(100, 135), 4);
        QCOMPARE(view->smart_edit_controller->selected_item(), rect);
        QCOMPARE(rect->scenePos(), QPointF(40, 30));
        QCOMPARE(text->pos(), QPointF(55, 95));
        QCOMPARE(scene->undo_stack->count() - before, 1);
    }

    void crossToolStyleChangesOnlyTheItemAndKeepsAlpha() {
        auto [scene, view] = canvas("rect", true);
        const double tool_width = scene->tool_controller->ctx.stroke_width;
        auto *highlighter = new_stroke(15, true);
        scene->addItem(highlighter);
        view->smart_edit_controller->select_item(highlighter);
        // A highlighter's logical width is a third of its pen.
        view->apply_toolbar_width(7.0);
        QVERIFY(std::abs(*highlighter->get_stroke_width() - 7) < 1e-6);
        QVERIFY(std::abs(highlighter->pen().widthF() - 21) < 1e-6);
        QCOMPARE(scene->tool_controller->ctx.stroke_width, tool_width);
        // A text has no width to take.
        auto *text = new_text();
        scene->addItem(text);
        view->smart_edit_controller->select_item(text);
        const auto font = text->font();
        view->apply_toolbar_width(9.0);
        QCOMPARE(text->font(), font);
        QCOMPARE(scene->tool_controller->ctx.stroke_width, tool_width);
        // With nothing selected the tool takes it.
        view->smart_edit_controller->clear_selection();
        view->apply_toolbar_width(9.0);
        QCOMPARE(scene->tool_controller->ctx.stroke_width, 9.0);

        scene->tool_controller->activate("text");
        QColor faint("red");
        faint.setAlpha(91);
        auto *rect = new RectItem(QRectF(0, 0, 40, 20), QPen(faint, 4));
        scene->addItem(rect);
        view->smart_edit_controller->select_item(rect);
        view->apply_toolbar_color(QColor("blue"));
        QCOMPARE(rect->pen().color().name(), QColor("blue").name());
        QCOMPARE(rect->pen().color().alpha(), 91);
        view->apply_toolbar_opacity(0.35);
        QVERIFY(std::abs(*rect->get_visual_opacity() - 0.35) < 0.01);
        // Every other kind takes the new colour and keeps its own alpha.
        QColor half("green");
        half.setAlpha(128);
        auto *stroke = new StrokeItem(QPainterPath(QPointF(0, 0)), QPen(half, 3));
        auto *ellipse = new EllipseItem(QRectF(0, 0, 30, 20), QPen(half, 3));
        auto *arrow = new ArrowItem(QPointF(0, 0), QPointF(40, 30), QPen(half, 3));
        auto *number = new NumberItem(1, QPointF(50, 50), 12, half);
        for (QGraphicsItem *item : std::initializer_list<QGraphicsItem *>{stroke, ellipse, arrow, number}) {
            scene->addItem(item);
            view->smart_edit_controller->select_item(item);
            view->apply_toolbar_color(QColor("purple"));
        }
        QCOMPARE(stroke->pen().color().name(), QColor("purple").name());
        QCOMPARE(stroke->pen().color().alpha(), 128);
        QCOMPARE(ellipse->pen().color().name(), QColor("purple").name());
        QCOMPARE(arrow->color.name(), QColor("purple").name());
        QCOMPARE(arrow->color.alpha(), 128);
        QCOMPARE(number->color.name(), QColor("purple").name());
        // A highlighter rectangle's fill follows too.
        rect->setBrush(QColor(255, 0, 0, 60));
        rect->is_highlighter = true;
        rect->is_highlighter_rect = true;
        view->smart_edit_controller->select_item(rect);
        view->apply_toolbar_color(QColor("orange"));
        QCOMPARE(rect->brush().color().name(), QColor("orange").name());
        QCOMPARE(rect->brush().color().alpha(), 60);
        // A watermark has no colour to take.
        auto *watermark = new WatermarkItem("w", WatermarkStyle{});
        scene->addItem(watermark);
        view->smart_edit_controller->select_item(watermark);
        view->apply_toolbar_color(QColor("orange"));
    }

    // ---- The wheel ----

    // While text is being edited the view hands typing and composition to it; otherwise keys go up to the window.
    void typingAndCompositionGoToTheEditedText() {
        auto [scene, view] = canvas("text");
        view->show();
        view->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(view));
        auto *item = write_text(scene, view, "ab");
        QVERIFY(item && item->is_editing());
        auto cursor = item->textCursor();
        cursor.movePosition(QTextCursor::End);
        item->setTextCursor(cursor);
        QKeyEvent typed(QEvent::KeyPress, Qt::Key_C, Qt::NoModifier, "c");
        QApplication::sendEvent(view->viewport(), &typed);
        QCOMPARE(item->toPlainText(), QString("abc"));
        QInputMethodEvent composed;
        composed.setCommitString("d");
        QApplication::sendEvent(view, &composed);
        QCOMPARE(item->toPlainText(), QString("abcd"));
        view->end_text_edit(item);
        QKeyEvent loose(QEvent::KeyPress, Qt::Key_E, Qt::NoModifier, "e");
        QApplication::sendEvent(view->viewport(), &loose);
        QVERIFY(!loose.isAccepted());
        QCOMPARE(item->toPlainText(), QString("abcd"));
    }

    // With "Click Away to Start New Text" on, the left click that ends an edit starts the next
    // text where it landed; a text left empty follows the click, and other text is still switched to.
    void clickingAwayStartsTheNextTextWhenTurnedOn() {
        config_->set_text_click_starts_new(true);
        auto [scene, view] = canvas("text");
        const int before = scene->undo_stack->count();
        auto *first = write_text(scene, view, "first");
        QVERIFY(first && first->is_editing());
        const auto other_than_first = [scene, first]() -> TextItem * {
            const auto texts = items_of<TextItem>(scene);
            if (texts.size() != 2) return nullptr;
            return texts.first() == first ? texts.last() : texts.first();
        };
        gesture(view, QPointF(300, 220), QPointF(300, 220), 1);
        QVERIFY(!first->is_editing());
        QCOMPARE(first->toPlainText(), QString("first"));
        QCOMPARE(scene->undo_stack->count() - before, 1);
        QPointer<TextItem> second = other_than_first();
        QVERIFY(second && second->is_editing());
        QCOMPARE(second->pos() - first->pos(), QPointF(180, 100));
        QCOMPARE(view->smart_edit_controller->selected_item(), static_cast<QGraphicsItem *>(second.data()));

        gesture(view, QPointF(400, 300), QPointF(400, 300), 1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!second);
        QCOMPARE(scene->undo_stack->count() - before, 1);
        QPointer<TextItem> third = other_than_first();
        QVERIFY(third && third->is_editing());
        QCOMPARE(third->pos() - first->pos(), QPointF(280, 180));

        // A right click only ends the edit.
        third->setPlainText("third");
        QApplication::processEvents();
        const QPointF away = view->mapFromScene(QPointF(60, 320));
        for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent event(type, away, QPointF(view->viewport()->mapToGlobal(away.toPoint())), Qt::RightButton,
                              type == QEvent::MouseButtonPress ? Qt::RightButton : Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(view->viewport(), &event);
        }
        QApplication::processEvents();
        QVERIFY(!third->is_editing());
        QCOMPARE(items_of<TextItem>(scene).size(), 2);

        // A click on other text takes that text rather than starting one over it.
        gesture(view, QPointF(60, 320), QPointF(60, 320), 1);
        QCOMPARE(items_of<TextItem>(scene).size(), 3);
        const auto target = first->mapToScene(first->boundingRect().center());
        gesture(view, target, target, 1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(items_of<TextItem>(scene).size(), 2);
        QCOMPARE(view->smart_edit_controller->selected_item(), static_cast<QGraphicsItem *>(first));
    }

    // A text the tool started and that was left empty is destroyed, not kept outside the scene.
    void anAbandonedEmptyTextIsDestroyed() {
        auto [scene, view] = canvas("text");
        const int steps = scene->undo_stack->count();
        gesture(view, QPointF(120, 120), QPointF(120, 120), 1);
        const auto texts = items_of<TextItem>(scene);
        QCOMPARE(texts.size(), 1);
        QPointer<TextItem> item = texts.first();
        view->end_text_edit(item);
        QVERIFY(items_of<TextItem>(scene).isEmpty());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!item);
        QCOMPARE(scene->undo_stack->count(), steps);
    }

    // ---- Alt + drag copies an annotation ----

    NumberItem *put_number(CanvasScene *scene, int number, const QPointF &pos) {
        auto *item = new NumberItem(number, pos, 14, RED);
        scene->addItem(item);
        NumberSequence::assign_number_order(scene, item);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(item)));
        return item;
    }

    void alt_key(CanvasView *view, QEvent::Type type) {
        QKeyEvent event(type, Qt::Key_Alt, type == QEvent::KeyPress ? Qt::AltModifier : Qt::NoModifier);
        QApplication::sendEvent(view, &event);
    }

    void anAltDragCopiesWithAnyToolAndNeitherDrawsNorSelects_data() {
        QTest::addColumn<QString>("tool");
        for (const char *tool : {"cursor", "rect", "pen", "text", "number", "mosaic", "arrow"}) QTest::newRow(tool) << QString(tool);
    }

    void anAltDragCopiesWithAnyToolAndNeitherDrawsNorSelects() {
        QFETCH(QString, tool);
        auto [scene, view] = canvas(tool);
        auto *number = put_number(scene, 1, QPointF(300, 200));
        QApplication::processEvents();
        const int items = scene->items().size();
        const int steps = scene->undo_stack->count();
        send(view, QEvent::MouseButtonPress, QPointF(300, 200), Qt::LeftButton, Qt::AltModifier);
        QVERIFY(!view->smart_edit_controller->selected_item());
        QCOMPARE(scene->items().size(), items);
        QVERIFY(view->viewport()->cursor() == view->cursor_manager->copy_cursor());
        for (int i = 1; i <= 5; ++i) {
            send(view, QEvent::MouseMove, QPointF(300, 200) + QPointF(20, 10) * i, Qt::LeftButton, Qt::AltModifier);
            QVERIFY(view->viewport()->cursor() == view->cursor_manager->copy_cursor());
        }
        send(view, QEvent::MouseButtonRelease, QPointF(400, 250), Qt::NoButton, Qt::AltModifier);
        const auto numbers = items_of<NumberItem>(scene);
        QCOMPARE(numbers.size(), 2);
        QCOMPARE(number->pos(), QPointF(300, 200));
        auto *copy = numbers.first() == number ? numbers.last() : numbers.first();
        QCOMPARE(copy->pos(), QPointF(400, 250));
        QCOMPARE(copy->number, 1);
        // Nothing drawn, nothing selected, one step.
        QCOMPARE(scene->items().size(), items + 1);
        QVERIFY(!view->smart_edit_controller->selected_item());
        QVERIFY(!view->is_text_editing());
        QCOMPARE(scene->undo_stack->count(), steps + 1);
        QCOMPARE(scene->tool_controller->current_tool_id(), tool);
    }

    void anAltClickThatDoesNotDragDoesNothing() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        const int items = scene->items().size();
        const int steps = scene->undo_stack->count();
        const QPointF on_border(60, 105);
        send(view, QEvent::MouseButtonPress, on_border, Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, on_border, Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseButtonRelease, on_border, Qt::NoButton, Qt::AltModifier);
        QCOMPARE(scene->items().size(), items);
        QCOMPARE(scene->undo_stack->count(), steps);
        QVERIFY(!view->smart_edit_controller->selected_item());
        QCOMPARE(rect->pos(), QPointF(0, 0));
    }

    void aCopyIsOneUndoStep() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        auto *controller = view->smart_edit_controller.get();
        controller->select_item(rect);
        const int steps = scene->undo_stack->count();
        gesture(view, QPointF(60, 105), QPointF(160, 165), 6, Qt::AltModifier);
        QCOMPARE(scene->undo_stack->count(), steps + 1);
        auto *copy = controller->selected_item();
        QVERIFY(copy && copy != rect);
        scene->undo_stack->undo();
        QVERIFY(!copy->scene());
        QCOMPARE(rect->scene(), scene);
        // Undoing the selected copy drops the selection, as undoing any selected item does.
        QVERIFY(!controller->selected_item());
        scene->undo_stack->redo();
        QCOMPARE(copy->scene(), scene);
        QCOMPARE(copy->pos(), QPointF(100, 60));
        QCOMPARE(items_of<RectItem>(scene).size(), 2);
    }

    void aCopiedNumberKeepsItsNumberAndTheNextOne() {
        auto [scene, view] = canvas("number");
        for (int i = 1; i <= 3; ++i) put_number(scene, i, QPointF(80 * i, 100));
        QCOMPARE(NumberSequence::get_next_number(scene), 4);
        gesture(view, QPointF(160, 100), QPointF(160, 250), 5, Qt::AltModifier);
        QCOMPARE(items_of<NumberItem>(scene).size(), 4);
        int twos = 0;
        for (auto *number : items_of<NumberItem>(scene)) twos += number->number == 2;
        QCOMPARE(twos, 2);
        QCOMPARE(NumberSequence::get_next_number(scene), 4);
        scene->undo_stack->undo();
        QCOMPARE(items_of<NumberItem>(scene).size(), 3);
        QCOMPARE(NumberSequence::get_next_number(scene), 4);
        scene->undo_stack->redo();
        QCOMPARE(items_of<NumberItem>(scene).size(), 4);
        QCOMPARE(NumberSequence::get_next_number(scene), 4);
        // Each number has its own place in the order the numbers were made.
        QSet<int> orders;
        for (auto *number : items_of<NumberItem>(scene)) orders.insert(number->number_order.value_or(-1));
        QCOMPARE(orders.size(), 4);
    }

    void escDropsTheCopyBeingDragged() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        auto *controller = view->smart_edit_controller.get();
        controller->select_item(rect);
        const int steps = scene->undo_stack->count();
        send(view, QEvent::MouseButtonPress, QPointF(60, 105), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, QPointF(120, 145), Qt::LeftButton, Qt::AltModifier);
        QCOMPARE(items_of<RectItem>(scene).size(), 2);
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(view, &esc);
        QVERIFY(esc.isAccepted());
        QCOMPARE(items_of<RectItem>(scene).size(), 1);
        QCOMPARE(controller->selected_item(), rect);
        // The rest of the press does nothing.
        send(view, QEvent::MouseMove, QPointF(180, 185), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseButtonRelease, QPointF(180, 185), Qt::NoButton, Qt::AltModifier);
        QCOMPARE(items_of<RectItem>(scene).size(), 1);
        QCOMPARE(rect->pos(), QPointF(0, 0));
        QCOMPARE(scene->undo_stack->count(), steps);
        // A dropped number leaves the sequence where it was.
        put_number(scene, 1, QPointF(300, 250));
        send(view, QEvent::MouseButtonPress, QPointF(300, 250), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, QPointF(340, 290), Qt::LeftButton, Qt::AltModifier);
        QCOMPARE(items_of<NumberItem>(scene).size(), 2);
        QApplication::sendEvent(view, &esc);
        send(view, QEvent::MouseButtonRelease, QPointF(340, 290), Qt::NoButton, Qt::AltModifier);
        QCOMPARE(items_of<NumberItem>(scene).size(), 1);
        QCOMPARE(NumberSequence::get_next_number(scene), 2);
    }

    // Everything that decides how an annotation looks, apart from where it is.
    static QVariantMap look_of(QGraphicsItem *item) {
        QVariantMap look{{"class", QString(typeid(*item).name())}, {"z", item->zValue()}, {"opacity", item->opacity()}, {"rotation", item->rotation()},
                         {"scale", item->scale()}, {"transform", item->transform()}, {"origin", item->transformOriginPoint()}};
        if (auto *line = dynamic_cast<LineItem *>(item)) {
            look["start"] = line->start_pos;
            look["end"] = line->end_pos;
        }
        if (auto *stroke = dynamic_cast<StrokeItem *>(item)) {
            look["path"] = QVariant::fromValue(stroke->path());
            look["pen"] = stroke->pen();
            look["highlighter"] = stroke->is_highlighter;
        }
        if (auto *spotlight = dynamic_cast<SpotlightItem *>(item)) look["curtain"] = SpotlightCurtain::of(item->scene())->opacity();
        if (auto *rect = dynamic_cast<RectItem *>(item)) {
            look["rect"] = rect->rect();
            look["pen"] = rect->pen();
            look["brush"] = rect->brush();
            look["radius"] = rect->get_corner_radius();
            look["highlighter"] = rect->is_highlighter_rect;
        }
        if (auto *ellipse = dynamic_cast<EllipseItem *>(item)) {
            look["rect"] = ellipse->rect();
            look["pen"] = ellipse->pen();
        }
        if (auto *styled = dynamic_cast<ArrowStyledItem *>(item)) {
            look["color"] = styled->color;
            look["width"] = styled->base_width;
            look["style"] = styled->arrow_style();
        }
        if (auto *arrow = dynamic_cast<ArrowItem *>(item)) {
            look["start"] = arrow->start_pos;
            look["end"] = arrow->end_pos;
            look["curved"] = arrow->is_curved();
            look["control"] = arrow->control_pos();
            look["bent"] = arrow->has_bend_points();
            if (arrow->has_bend_points()) look["bends"] = QVariantList{arrow->bend_points()[0], arrow->bend_points()[1]};
        }
        if (auto *polyline = dynamic_cast<PolylineItem *>(item)) {
            QVariantList points;
            for (const auto &point : polyline->points()) points << point;
            look["points"] = points;
        }
        if (auto *text = dynamic_cast<TextItem *>(item)) {
            look["text"] = text->toPlainText();
            look["font"] = text->font();
            look["color"] = text->defaultTextColor();
            look["width"] = text->textWidth();
            look["outline"] = QVariantList{text->has_outline, text->outline_color, text->outline_width};
            look["shadow"] = QVariantList{text->has_shadow, text->shadow_color};
            look["background"] = QVariantList{text->has_background, text->background_color};
            look["interaction"] = int(text->textInteractionFlags());
        }
        if (auto *number = dynamic_cast<NumberItem *>(item)) {
            look["number"] = number->number;
            look["radius"] = number->radius;
            look["color"] = number->color;
            look["style"] = number->style;
            look["extras"] = number->extras_state();
        }
        if (auto *mosaic = dynamic_cast<MosaicItem *>(item)) {
            look["path"] = QVariant::fromValue(mosaic->path());
            look["width"] = mosaic->brush_width();
            look["block"] = mosaic->block_size();
            look["box"] = mosaic->fill_mode();
            look["kind"] = int(mosaic->kind());
        }
        return look;
    }

    // The item drawn alone at its place, with what it covers.
    static QImage picture_of(QGraphicsScene *scene, QGraphicsItem *item) {
        const auto area = item->mapToScene(item->boundingRect() | item->childrenBoundingRect()).boundingRect().toAlignedRect().adjusted(-3, -3, 3, 3);
        QImage image(area.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        scene->render(&painter, QRectF(QPointF(0, 0), area.size()), area);
        return image;
    }

    void aCopyLooksExactlyLikeItsSource_data() {
        QTest::addColumn<QString>("kind");
        for (const char *kind : {"highlighter", "pen line", "highlighter line", "rect", "highlighter rect", "ellipse", "arrow", "polyline", "text",
                                 "text among drawings", "number", "blur box", "smart erase", "spotlight"})
            QTest::newRow(kind) << QString(kind);
    }

    void aCopyLooksExactlyLikeItsSource() {
        QFETCH(QString, kind);
        auto [scene, view] = canvas();
        const QImage background = scene->background->image();
        const QImage reduced = background.scaled(background.width() / 8, background.height() / 8);
        QPainterPath zigzag(QPointF(0, 0));
        zigzag.lineTo(40, 10);
        zigzag.lineTo(80, 0);
        QPainterPath box;
        box.addRect(QRectF(0, 0, 70, 50));
        QGraphicsItem *source = nullptr;
        // Where a press takes it, in its own coordinates.
        QPointF grab(20, 5);
        if (kind == "highlighter") {
            source = new StrokeItem(zigzag, QPen(QColor(20, 90, 200), 14, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin), true);
        } else if (kind.endsWith("line")) {
            source = new LineItem(QPointF(0, 0), QPointF(80, 20), QPen(QColor(20, 160, 60), 6), kind.startsWith("highlighter"));
        } else if (kind == "rect") {
            source = new RectItem(QRectF(0, 0, 90, 50), QPen(RED, 4, Qt::DotLine), 8);
            grab = QPointF(0, 25);
        } else if (kind == "highlighter rect") {
            auto *rect = new RectItem(QRectF(0, 0, 90, 30), QPen(Qt::yellow, 2));
            rect->setBrush(QColor(255, 255, 0, 120));
            rect->is_highlighter = rect->is_highlighter_rect = true;
            rect->setZValue(10);
            source = rect;
            grab = QPointF(45, 15);
        } else if (kind == "ellipse") {
            source = new EllipseItem(QRectF(0, 0, 90, 50), QPen(QColor(120, 0, 200), 5));
            grab = QPointF(0, 25);
        } else if (kind == "arrow") {
            auto *arrow = new ArrowItem(QPointF(0, 0), QPointF(120, 30), QPen(QColor(200, 0, 120), 5), "double");
            arrow->set_control_point(QPointF(60, -20));
            arrow->set_bend_point(1, QPointF(100, 40));
            source = arrow;
            grab = QPointF(0, 0);
        } else if (kind == "polyline") {
            source = new PolylineItem({{0, 0}, {50, 30}, {100, 0}}, QPen(QColor(0, 120, 120), 6), "hollow");
            grab = QPointF(0, 0);
        } else if (kind.startsWith("text")) {
            auto font = text_font(18);
            font.setUnderline(true);
            auto *text = new TextItem("copy me", QPointF(0, 0), font, QColor(30, 30, 160), kind == "text");
            text->setTextWidth(110);
            text->set_outline(true, QColor(Qt::white), QVariant(0.12));
            text->set_shadow(true, QColor(0, 0, 0, 90));
            text->set_background(true, QColor(Qt::yellow), 180);
            text->setTextInteractionFlags(Qt::NoTextInteraction);
            source = text;
            grab = text->boundingRect().center();
        } else if (kind == "number") {
            auto *number = new NumberItem(7, QPointF(0, 0), 16, QColor(0, 110, 220), NumberItem::STYLE_HOLLOW_BG);
            number->set_label("label");
            number->set_arrow_tip(QPointF(-40, 30));
            source = number;
            grab = QPointF(0, 0);
        } else if (kind == "blur box") {
            source = new MosaicItem(box, 20, 8, reduced, scene->sceneRect(), true, MosaicKind::Blur);
            grab = QPointF(35, 25);
        } else if (kind == "smart erase") {
            source = new MosaicItem(box, 20, 8, reduced, scene->sceneRect(), true, MosaicKind::SmartErase);
            grab = QPointF(35, 25);
        } else if (kind == "spotlight") {
            source = new SpotlightItem(QRectF(0, 0, 80, 50), 6);
            grab = QPointF(40, 25);
        }
        QVERIFY(source);
        scene->addItem(source);
        source->setPos(70, 60);
        // Turned and faded where the kind allows; a spotlight's darkness is the curtain's.
        source->setTransformOriginPoint(source->boundingRect().center());
        source->setRotation(15);
        if (kind == "spotlight") SpotlightCurtain::of(scene)->setOpacity(.55);
        else if (!kind.startsWith("highlighter")) source->setOpacity(.7);
        const auto source_look = look_of(source);
        const auto from = source->mapToScene(grab);
        const QPointF offset(230, 170);
        gesture(view, from, from + offset, 6, Qt::AltModifier);
        // Away from both, so neither shows a hover frame.
        send(view, QEvent::MouseMove, QPointF(495, 375), Qt::NoButton);
        QGraphicsItem *copy = nullptr;
        for (auto *item : scene->items())
            if (item != source && annotation_info(item)) copy = item;
        QVERIFY2(copy, qPrintable(kind));
        QCOMPARE(copy->pos(), source->pos() + offset);
        QCOMPARE(source->pos(), QPointF(70, 60));
        const auto copy_look = look_of(copy);
        for (auto it = source_look.begin(); it != source_look.end(); ++it)
            QVERIFY2(copy_look.value(it.key()) == it.value(), qPrintable(kind + ": " + it.key()));
        // On top of the annotations of its layer.
        const auto stack = scene->items(Qt::DescendingOrder);
        QVERIFY(stack.indexOf(copy) < stack.indexOf(source));
        if (auto *mosaic = dynamic_cast<MosaicItem *>(copy); mosaic && mosaic->kind() == MosaicKind::SmartErase) {
            // Rebuilt for where the copy is, not taken over from the source.
            auto *original = static_cast<MosaicItem *>(source);
            QTRY_VERIFY(original->smart_erase_fill()->ready() && mosaic->smart_erase_fill()->ready());
            QVERIFY(original->smart_erase_fill()->patch() && mosaic->smart_erase_fill()->patch());
            QCOMPARE(mosaic->smart_erase_fill()->patch()->scene_rect, original->smart_erase_fill()->patch()->scene_rect.translated(offset));
        }
        QCOMPARE(picture_of(scene, copy), picture_of(scene, source));
    }
};

QTEST_MAIN(CanvasViewTests)
#include "test_canvas_view.moc"
