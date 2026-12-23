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

RectItem *new_rect(const QRectF &rect = QRectF(0, 0, 100, 60), double width = 4.0) { return new RectItem(rect, QPen(QColor("#FF0000"), width)); }

bool is_dashed(const QPen &pen) { return pen.style() == Qt::DashLine || pen.style() == Qt::CustomDashLine; }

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

// Every point inside one outline and outside the other lies within tolerance of the first one's edge.
bool same_outline(const QPainterPath &a, const QPainterPath &b, qreal tolerance) {
    const auto bounds = a.boundingRect().united(b.boundingRect()).adjusted(-2, -2, 2, 2);
    for (qreal y = bounds.top(); y <= bounds.bottom(); y += 1)
        for (qreal x = bounds.left(); x <= bounds.right(); x += 1) {
            const QPointF p(x, y);
            const bool in_a = a.contains(p);
            if (in_a == b.contains(p)) continue;
            // Rings from half a pixel out, so a sliver thinner than the tolerance is not stepped over.
            bool near_edge = false;
            for (qreal radius = .5; radius <= tolerance && !near_edge; radius += .5)
                for (int k = 0; k < 16 && !near_edge; ++k) {
                    const auto angle = k * 3.14159265358979323846 / 8;
                    near_edge = a.contains(p + radius * QPointF(std::cos(angle), std::sin(angle))) != in_a;
                }
            if (!near_edge) return false;
        }
    return true;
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
    QString describe() const {
        QStringList names;
        for (auto shape : shapes) names << (shape == Qt::CrossCursor ? "cross" : shape == Qt::SizeAllCursor ? "move" : QString::number(shape));
        return names.join(' ');
    }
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
        const int font_id = QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/arial.ttf"));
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

    void eachToolDrawsItsOwnItem() {
        const QList<QPair<QString, std::function<bool(QGraphicsItem *)>>> cases = {
            {"rect", [](QGraphicsItem *i) { return dynamic_cast<RectItem *>(i) && !dynamic_cast<SpotlightItem *>(i); }},
            {"ellipse", [](QGraphicsItem *i) { return dynamic_cast<EllipseItem *>(i) != nullptr; }},
            {"arrow", [](QGraphicsItem *i) { return dynamic_cast<ArrowItem *>(i) != nullptr; }},
            {"pen", [](QGraphicsItem *i) { auto *s = dynamic_cast<StrokeItem *>(i); return s && !s->is_highlighter; }},
            {"highlighter", [](QGraphicsItem *i) { auto *s = dynamic_cast<StrokeItem *>(i); return s && s->is_highlighter; }},
            {"mosaic", [](QGraphicsItem *i) { return dynamic_cast<MosaicItem *>(i) != nullptr; }},
            {"spotlight", [](QGraphicsItem *i) { return dynamic_cast<SpotlightItem *>(i) != nullptr; }},
        };
        for (const auto &[tool, matches] : cases) {
            auto [scene, view] = canvas(tool);
            gesture(view, QPointF(60, 60), QPointF(220, 170), 8);
            bool found = false;
            for (auto *item : scene->items()) found = found || matches(item);
            QVERIFY2(found, qPrintable(tool));
        }
    }

    void aTinyDragDrawsNothing() {
        auto [scene, view] = canvas("rect");
        const int before = scene->undo_stack->count();
        gesture(view, QPointF(60, 60), QPointF(61, 61), 1);
        QCOMPARE(scene->undo_stack->count(), before);
        QVERIFY(items_of<RectItem>(scene).isEmpty());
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

    void aLongDragIsStillOneStep() {
        auto [scene, view] = canvas("rect");
        put_rect(scene);
        const int before = scene->undo_stack->count();
        gesture(view, QPointF(60, 105), QPointF(260, 275), 40);
        QCOMPARE(scene->undo_stack->count() - before, 1);
    }

    void repeatedNumberEditsCollapseIntoOne() {
        auto [scene, view] = canvas("number");
        auto *item = new NumberItem(1, QPointF(150, 150), 20.0, RED);
        scene->addItem(item);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(item)));
        const int before = scene->undo_stack->count();
        for (int n : {2, 3, 4}) {
            const QVariantMap old{{"number", item->number}};
            item->number = n;
            scene->undo_stack->push(new NumberEditCommand(ItemReference(item), old, {{"number", n}}));
        }
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QCOMPARE(item->number, 1);
    }

    void textWrittenInOneGoIsOneStep() {
        auto [scene, view] = canvas("text");
        const int before = scene->undo_stack->count();
        auto *item = write_text(scene, view, "some words");
        QVERIFY(item);
        QVERIFY(item->is_editing());
        view->end_text_edit(item);
        QVERIFY(!item->is_editing());
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QApplication::processEvents();
        QVERIFY(items_of<TextItem>(scene).isEmpty());
    }

    void textCreatedAndLeftEmptyLeavesNoTrace() {
        auto [scene, view] = canvas("text");
        const int before = scene->undo_stack->count();
        gesture(view, QPointF(120, 120), QPointF(120, 120), 1);
        const auto texts = items_of<TextItem>(scene);
        QCOMPARE(texts.size(), 1);
        view->end_text_edit(texts.first());
        QApplication::processEvents();
        QCOMPARE(scene->undo_stack->count(), before);
        QVERIFY(items_of<TextItem>(scene).isEmpty());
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

    void draggingTextAfterEditingCanBeUndone() {
        auto [scene, view] = canvas("text");
        auto *item = write_text(scene, view);
        QVERIFY(item);
        view->end_text_edit(item);
        QApplication::processEvents();
        QVERIFY(!item->is_editing());
        const QPointF start = item->pos();
        const int before = scene->undo_stack->count();
        const auto edge = text_drag_point(item);
        gesture(view, edge, edge + QPointF(60, 45), 4);
        QVERIFY(item->pos() != start);
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QCOMPARE(item->pos(), start);
    }

    // ---- Width, opacity and line style of the selection ----

    void aToolbarWidthReachesTheSelectionOnly() {
        auto [scene, view] = canvas("pen");
        auto *untouched = new_stroke(4.0);
        scene->addItem(untouched);
        view->apply_toolbar_width(8);
        QCOMPARE(*untouched->get_stroke_width(), 4.0);
        QCOMPARE(scene->tool_controller->ctx.stroke_width, 8.0);

        auto *item = new_stroke(4.0);
        scene->addItem(item);
        view->smart_edit_controller->set_selected_item(item);
        // The selection takes the width the toolbar shows, whatever it had.
        view->apply_toolbar_width(10);
        QVERIFY(std::abs(*item->get_stroke_width() - 10.0) < 1e-6);
        view->apply_toolbar_width(0);
        QVERIFY(*item->get_stroke_width() >= 1.0);
        QCOMPARE(*untouched->get_stroke_width(), 4.0);
        // Text has no width to take.
        auto *text = new_text("abc", QPointF(0, 0), 16);
        scene->addItem(text);
        view->smart_edit_controller->set_selected_item(text);
        view->apply_toolbar_width(30);
        QVERIFY(std::abs(text->font_point_size() - 16) <= 0.5);
    }

    // A colour picked while an annotation of the current tool is selected recolours it, keeping its
    // opacity, and is the tool's colour from then on.
    void aToolbarColourReachesASelectionOfTheTool() {
        auto [scene, view] = canvas("rect");
        QColor faint("red");
        faint.setAlpha(91);
        auto *rect = new RectItem(QRectF(0, 0, 40, 20), QPen(faint, 4));
        scene->addItem(rect);
        view->smart_edit_controller->select_item(rect);
        QVERIFY(!view->smart_edit_controller->is_cross_tool_selection());
        view->apply_toolbar_color(QColor("blue"));
        QCOMPARE(rect->pen().color().name(), QColor("blue").name());
        QCOMPARE(rect->pen().color().alpha(), 91);
        QCOMPARE(scene->tool_controller->ctx.color.name(), QColor("blue").name());
        // Nothing selected: the tool alone.
        view->smart_edit_controller->clear_selection();
        view->apply_toolbar_color(QColor("green"));
        QCOMPARE(rect->pen().color().name(), QColor("blue").name());
        QCOMPARE(scene->tool_controller->ctx.color.name(), QColor("green").name());
    }

    // An annotation reads back the colour set_color gives it, keeping its alpha; one without a colour reads none.
    void anAnnotationReadsBackTheColourItTakes() {
        auto *highlighter_rect = new_rect();
        highlighter_rect->is_highlighter = true;
        highlighter_rect->is_highlighter_rect = true;
        std::vector<std::unique_ptr<QGraphicsItem>> items;
        items.emplace_back(new_stroke());
        items.emplace_back(new_stroke(4.0, true));
        items.emplace_back(new_rect());
        items.emplace_back(highlighter_rect);
        items.emplace_back(new EllipseItem(QRectF(0, 0, 80, 50), QPen(RED, 4)));
        items.emplace_back(new ArrowItem(QPointF(0, 0), QPointF(100, 0), QPen(RED, 4)));
        items.emplace_back(new NumberItem(1, QPointF(50, 50), 20.0, RED));
        for (const auto &item : items) {
            auto *drawing = dynamic_cast<DrawingItemMixin *>(item.get());
            QVERIFY(drawing && drawing->set_visual_opacity(0.4));
            QVERIFY(drawing->set_color(QColor("blue")));
            const auto color = drawing->get_color();
            QVERIFY(color);
            QCOMPARE(color->rgb(), QColor("blue").rgb());
            QCOMPARE(color->alpha(), 102);
        }
        std::unique_ptr<TextItem> text(new_text());
        QVERIFY(text->set_color(QColor("blue")));
        QCOMPARE(text->get_color(), std::optional<QColor>(QColor("blue")));
        SpotlightItem spotlight(QRectF(0, 0, 100, 60));
        QVERIFY(!spotlight.set_color(QColor("blue")));
        QVERIFY(!spotlight.get_color());
    }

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

    void lineStyleAppliesOnlyToItsOwnTools() {
        auto [scene, view] = canvas();
        // Nothing selected: no effect, no crash.
        view->apply_line_style_change_to_selection("dashed");
        auto *stroke = new_stroke();
        scene->addItem(stroke);
        view->smart_edit_controller->set_selected_item(stroke);
        view->apply_line_style_change_to_selection("dashed");
        QVERIFY(is_dashed(stroke->pen()));
        QCOMPARE(stroke->pen().dashPattern(), (QList<qreal>{3, 2}));
        QCOMPARE(stroke->get_line_style(), std::optional<QString>("dashed"));
        const auto loose = stroke->pen().dashPattern();
        view->apply_line_style_change_to_selection("dashed_dense");
        const auto dense = stroke->pen().dashPattern();
        QVERIFY(dense != loose);
        QVERIFY(std::accumulate(dense.begin(), dense.end(), 0.0) < std::accumulate(loose.begin(), loose.end(), 0.0));
        QCOMPARE(stroke->get_line_style(), std::optional<QString>("dashed_dense"));

        auto *rect = new_rect();
        scene->addItem(rect);
        QCOMPARE(rect->get_line_style(), std::optional<QString>("solid"));
        view->smart_edit_controller->set_selected_item(rect);
        view->apply_line_style_change_to_selection("dashed");
        QVERIFY(is_dashed(rect->pen()));
        QCOMPARE(rect->get_line_style(), std::optional<QString>("dashed"));
        view->apply_line_style_change_to_selection("solid");
        QCOMPARE(rect->pen().style(), Qt::SolidLine);
        QCOMPARE(rect->get_line_style(), std::optional<QString>("solid"));

        auto *ellipse = new EllipseItem(QRectF(0, 100, 80, 50), QPen(RED, 4));
        scene->addItem(ellipse);
        view->smart_edit_controller->set_selected_item(ellipse);
        view->apply_line_style_change_to_selection("dashed_dense");
        QCOMPARE(ellipse->get_line_style(), std::optional<QString>("dashed_dense"));

        // Highlighters, highlighter rects, spotlight holes and text have no line style.
        auto *highlighter = new_stroke(4.0, true);
        auto *highlighter_rect = new_rect();
        highlighter_rect->is_highlighter = true;
        highlighter_rect->is_highlighter_rect = true;
        auto *spotlight = new SpotlightItem(QRectF(0, 0, 100, 60));
        for (QAbstractGraphicsShapeItem *item : std::initializer_list<QAbstractGraphicsShapeItem *>{highlighter, highlighter_rect, spotlight}) {
            scene->addItem(item);
            const auto before = item->pen().style();
            view->smart_edit_controller->set_selected_item(item);
            view->apply_line_style_change_to_selection("dashed");
            QCOMPARE(item->pen().style(), before);
            QVERIFY(!dynamic_cast<DrawingItemMixin *>(item)->get_line_style());
        }
        auto *text = new_text("abc");
        scene->addItem(text);
        view->smart_edit_controller->set_selected_item(text);
        view->apply_line_style_change_to_selection("dashed");
        QCOMPARE(text->toPlainText(), QString("abc"));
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

    void selectedTextHasRotateDeleteAndScaleHandles() {
        std::unique_ptr<TextItem> item(new_text("12323"));
        LayerEditor editor;
        QVERIFY(editor.start_edit(item.get()));
        const auto rect = item->interaction_rect();
        QCOMPARE(editor.handles.size(), size_t(3));
        QCOMPARE(handle_of(editor, HandleType::ROTATE)->position, rect.topLeft());
        QCOMPARE(handle_of(editor, HandleType::ITEM_DELETE)->position, rect.topRight());
        QCOMPARE(handle_of(editor, HandleType::TEXT_SCALE)->position, rect.bottomRight());
        QVERIFY(LayerEditor::is_delete_handle(handle_of(editor, HandleType::ITEM_DELETE)));
        QVERIFY(!LayerEditor::is_delete_handle(handle_of(editor, HandleType::TEXT_SCALE)));
        QVERIFY(!LayerEditor::is_delete_handle(handle_of(editor, HandleType::ROTATE)));
        // The snapshot carries the font size, not a wrapping width.
        const auto state = editor.capture_state(item.get());
        QVERIFY(state);
        QVERIFY(std::abs(state->value("font_point_size").toDouble() - item->font_point_size()) < 1e-6);
        QVERIFY(!state->contains("text_width"));
    }

    void theScaleHandleGrowsShrinksAndClamps() {
        std::unique_ptr<TextItem> item(new_text("12323"));
        LayerEditor editor;
        editor.start_edit(item.get());
        const double base = item->font_point_size();
        auto handle = *handle_of(editor, HandleType::TEXT_SCALE);
        editor.start_drag(handle, handle.position);
        editor.drag_to(handle.position + QPointF(40, 20));
        editor.end_drag();
        const double grown = item->font_point_size();
        QVERIFY(grown > base);
        handle = *handle_of(editor, HandleType::TEXT_SCALE);
        editor.start_drag(handle, handle.position);
        editor.drag_to(handle.position - QPointF(30, 15));
        editor.end_drag();
        QVERIFY(item->font_point_size() < grown);
        handle = *handle_of(editor, HandleType::TEXT_SCALE);
        editor.start_drag(handle, handle.position);
        editor.drag_to(handle.position - QPointF(5000, 5000));
        editor.end_drag();
        QCOMPARE(item->font_point_size(), TextItem::MIN_POINT_SIZE);
    }

    void handlesFollowTypingAndFontChanges() {
        QGraphicsScene scene;
        auto *item = new_text("1");
        scene.addItem(item);
        LayerEditor editor;
        editor.start_edit(item);
        const auto before_delete = handle_of(editor, HandleType::ITEM_DELETE)->position;
        const double narrow = item->interaction_rect().right();
        item->setPlainText("121212121212");
        QVERIFY(item->interaction_rect().right() > narrow);
        editor.refresh_handles();
        QCOMPARE(handle_of(editor, HandleType::ITEM_DELETE)->position, item->interaction_rect().topRight());
        QVERIFY(handle_of(editor, HandleType::ITEM_DELETE)->position != before_delete);
        // render() refreshes stale handles itself.
        item->setPlainText("1212121212121212121212");
        QImage image(600, 200, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter painter(&image);
        editor.render(&painter);
        painter.end();
        QCOMPARE(handle_of(editor, HandleType::TEXT_SCALE)->position, item->interaction_rect().bottomRight());
        const auto before_scale = handle_of(editor, HandleType::TEXT_SCALE)->position;
        item->set_font_point_size(item->font_point_size() * 2);
        editor.refresh_handles();
        const auto after = handle_of(editor, HandleType::TEXT_SCALE)->position;
        QCOMPARE(after, item->interaction_rect().bottomRight());
        QVERIFY(after.x() > before_scale.x() && after.y() > before_scale.y());
    }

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

    // A mosaic box is picked by a click in box mode; freehand mode drops its handles, smears
    // over it on a press and picks it only with Ctrl.
    void aMosaicBoxIsPickedOnlyInBoxMode() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}});
        const auto restore = qScopeGuard([this] { config_->reset_tool("mosaic"); });
        auto [scene, view] = canvas("mosaic");
        auto *controller = view->smart_edit_controller.get();
        gesture(view, QPointF(60, 60), QPointF(200, 150), 4);
        QCOMPARE(items_of<MosaicItem>(scene).size(), 1);
        auto *box = items_of<MosaicItem>(scene).first();
        controller->clear_selection(true);
        gesture(view, QPointF(130, 105), QPointF(130, 105), 1);
        QCOMPARE(controller->selected_item(), box);

        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_FREEHAND}});
        QVERIFY(!controller->selected_item());
        QVERIFY(!controller->can_select_item(box, Qt::NoModifier));
        QVERIFY(controller->can_select_item(box, Qt::ControlModifier));
        const auto drawn = box->rect();
        gesture(view, QPointF(130, 105), QPointF(260, 120), 5);
        QCOMPARE(items_of<MosaicItem>(scene).size(), 2);
        QCOMPARE(box->rect(), drawn);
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

    // The radius last dragged on a rectangle is where the next one starts.
    void theDraggedCornerRadiusCarriesToTheNextRect() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("rect"); });
        auto [scene, view] = canvas("rect");
        auto *item = put_rect(scene);
        view->smart_edit_controller->select_item(item);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto radius_point = handle_point(view, *handle_of(*editor, HandleType::CORNER_RADIUS));
        gesture(view, radius_point, radius_point + QPointF(20, 20), 3);
        const double dragged = item->get_corner_radius();
        QVERIFY(dragged > 0);
        QCOMPARE(config_->get_setting("rect", "corner_radius").toLongLong(), std::llround(dragged));

        // The next capture's rectangle starts rounded.
        auto [next_scene, next_view] = canvas("rect");
        gesture(next_view, QPointF(60, 60), QPointF(220, 170), 5);
        RectItem *drawn = nullptr;
        for (auto *candidate : next_scene->items())
            if (auto *rect = dynamic_cast<RectItem *>(candidate)) drawn = rect;
        QVERIFY(drawn);
        QCOMPARE(drawn->get_corner_radius(), double(std::llround(dragged)));
    }

    // Highlighter rectangles share the item class but not the rectangle tool's setting.
    void aHighlighterRectKeepsTheRectRadius() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("rect"); });
        auto [scene, view] = canvas("rect");
        auto *item = put_rect(scene);
        item->is_highlighter_rect = true;
        view->smart_edit_controller->select_item(item);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto radius = handle_of(*editor, HandleType::CORNER_RADIUS);
        QVERIFY(radius);
        const auto radius_point = handle_point(view, *radius);
        gesture(view, radius_point, radius_point + QPointF(20, 20), 3);
        QVERIFY(item->get_corner_radius() > 0);
        QCOMPARE(config_->get_setting("rect", "corner_radius").toLongLong(), 0);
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

    void aDragMakesOneSegmentAndATinyOneIsDropped() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const int base = scene->undo_stack->count();
        gesture(view, QPointF(100, 100), QPointF(200, 160), 4);
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        QCOMPARE(items_of<PolylineItem>(scene).first()->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 160)}));
        QCOMPARE(scene->undo_stack->count(), base + 1);
        QCOMPARE(view->smart_edit_controller->selected_item(), items_of<PolylineItem>(scene).first());

        // 8 px is a drag (past 4) but shorter than the minimum 10.
        scene->undo_stack->undo();
        gesture(view, QPointF(100, 100), QPointF(108, 100), 2);
        QVERIFY(!placing(scene));
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        QCOMPARE(scene->undo_stack->count(), base + 1);
        QCOMPARE(scene->undo_stack->index(), base);
    }

    void aLineOfOneNodeLeavesNothing() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const int base = scene->undo_stack->count();
        // A click that moved less than 4 px starts placing; clicking the same spot again ends it.
        click_at(view, QPointF(100, 100));
        QVERIFY(placing(scene));
        click_at(view, QPointF(102, 101));
        QVERIFY(!placing(scene));
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        QCOMPARE(scene->undo_stack->count(), base);
        click_at(view, QPointF(100, 100));
        QTest::keyClick(view, Qt::Key_Return);
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        QCOMPARE(scene->undo_stack->count(), base);
    }

    void aClickOnTheLastNodeEndsTheLine() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        click_at(view, QPointF(204, 100));
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).first()->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100)}));
        // 5 px away is a new node.
        scene->undo_stack->undo();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        click_at(view, QPointF(205, 100));
        QVERIFY(placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).first()->points(), QList<QPointF>({QPointF(100, 100), QPointF(200, 100), QPointF(205, 100), QPointF(205, 100)}));
    }

    void shiftSnapsTheLiveEndAndTheNodesPlaced() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        const int angle = config_->get_shift_line_angle();
        const auto restore_angle = qScopeGuard([this, angle] { config_->set_shift_line_angle(angle); });
        config_->set_shift_line_angle(45);
        auto [scene, view] = polyline_canvas();
        const auto shift = [view = view](bool down) {
            QKeyEvent event(down ? QEvent::KeyPress : QEvent::KeyRelease, Qt::Key_Shift, down ? Qt::ShiftModifier : Qt::NoModifier);
            QApplication::sendEvent(view, &event);
        };
        click_at(view, QPointF(100, 100));
        hover_at(view, QPointF(300, 180));
        auto *line = items_of<PolylineItem>(scene).first();
        QCOMPARE(line->points().last(), QPointF(300, 180));
        // Shift going down while the mouse rests snaps at once, around the last node.
        shift(true);
        QVERIFY(placing(scene));
        QCOMPARE(line->points().last(), QPointF(300, 100));
        shift(false);
        QCOMPARE(line->points().last(), QPointF(300, 180));
        shift(true);
        click_at(view, QPointF(300, 180));
        QCOMPARE(line->points(), QList<QPointF>({QPointF(100, 100), QPointF(300, 100), QPointF(300, 100)}));
        // The next segment snaps around (300, 100): (380, 190) is nearer the diagonal than the vertical.
        hover_at(view, QPointF(380, 190));
        QCOMPARE(line->points().last(), QPointF(385, 185));
        shift(false);
        QCOMPARE(line->points().last(), QPointF(380, 190));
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

    void aLineBeingPlacedFollowsTheWidthAndOpacityWheels() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        scene->update_style(std::nullopt, 12);
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        auto *line = items_of<PolylineItem>(scene).first();
        QCOMPARE(line->base_width, 12.0);
        wheel(view, 120);
        QCOMPARE(line->base_width, 13.0);
        wheel(view, -120);
        wheel(view, -120);
        QCOMPARE(line->base_width, 11.0);
        QVERIFY(placing(scene));
        wheel(view, -120, Qt::ControlModifier);
        QVERIFY(std::abs(line->color.alphaF() - 0.95) < 1e-3);
        QVERIFY(placing(scene));
        QTest::keyClick(view, Qt::Key_Return);
        QCOMPARE(items_of<PolylineItem>(scene).first()->base_width, 11.0);
        QVERIFY(std::abs(items_of<PolylineItem>(scene).first()->color.alphaF() - 0.95) < 1e-3);
    }

    void aLineBeingPlacedTakesANewArrowStyle() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(200, 100));
        auto *line = items_of<PolylineItem>(scene).first();
        config_->update_settings("arrow", {{"arrow_style", ArrowItem::STYLE_TRIANGLE}});
        QVERIFY(placing(scene));
        QCOMPARE(line->arrow_style(), ArrowItem::STYLE_TRIANGLE);
    }

    void pressesWhilePlacingNeverSelectOtherDrawings() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        auto *arrow = new ArrowItem(QPointF(100, 300), QPointF(400, 300), QPen(RED, 6));
        scene->addItem(arrow);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(arrow)));
        click_at(view, QPointF(100, 100));
        click_at(view, QPointF(250, 300));
        // The click landed on the arrow with the arrow tool, which would select it: it is a node.
        QVERIFY(!view->smart_edit_controller->selected_item());
        QCOMPARE(items_of<PolylineItem>(scene).first()->points().size(), qsizetype(3));
        QVERIFY(placing(scene));
    }

    void otherDrawModesKeepDrawingOneArrow_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("single") << "single";
        QTest::newRow("unknown") << "zigzag";
        QTest::newRow("empty") << "";
    }

    void otherDrawModesKeepDrawingOneArrow() {
        QFETCH(QString, mode);
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas(mode);
        gesture(view, QPointF(100, 100), QPointF(250, 160), 4);
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<ArrowItem>(scene).size(), 1);
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        QCOMPARE(scene->undo_stack->count(), 1);
        // A click that drags nowhere is no node.
        click_at(view, QPointF(300, 300));
        QVERIFY(!placing(scene));
    }

    // Placed by clicks, a polyline is one item with one undo step, and its points are edited afterwards.
    void aClickedPolylineIsOneEditableItemWithOneUndoStep() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const QPointF a(70, 60), b(220, 60), c(220, 160), d(340, 160), e(340, 290);
        click_at(view, a);
        QVERIFY(placing(scene));
        for (const auto &point : {b, c, d, e}) {
            hover_at(view, point);
            click_at(view, point);
        }
        QCOMPARE(scene->undo_stack->count(), 0);
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        auto *line = items_of<PolylineItem>(scene).first();
        // The live end follows the cursor, and the right click that ends the line adds no point of its own.
        hover_at(view, QPointF(430, 290));
        QVERIFY(line->path().contains(QPointF(380, 290)));
        click_at(view, QPointF(430, 290), Qt::RightButton);
        QVERIFY(!placing(scene));
        QCOMPARE(scene->undo_stack->count(), 1);
        QCOMPARE(line->points(), (QList<QPointF>{a, b, c, d, e}));
        const auto path = line->path();
        for (const auto &point : {QPointF(140, 60), QPointF(220, 120), QPointF(270, 160), QPointF(340, 200)}) QVERIFY(path.contains(point));
        QVERIFY(!path.contains(QPointF(380, 290)));
        QVERIFY(!line->shape().contains(QPointF(160, 130)));

        // Its points are handles; the arrow's own handles are not there.
        auto *editor = view->smart_edit_controller->layer_editor.get();
        QCOMPARE(handles_of(*editor, HandleType::POLYLINE_POINT).size(), size_t(5));
        for (const auto type : {HandleType::ARROW_START, HandleType::ARROW_END, HandleType::ARROW_CONTROL, HandleType::ARROW_BEND}) QVERIFY(!handle_of(*editor, type));
        const QPointF moved(170, 225);
        gesture(view, handle_point(view, polyline_handle(*editor, 302)), moved);
        QCOMPARE(line->points()[2], moved);
        QVERIFY(line->path().contains(moved));
        QCOMPARE(scene->undo_stack->count(), 2);
        scene->undo_stack->undo();
        QCOMPARE(line->path(), path);
        scene->undo_stack->undo();
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        scene->undo_stack->redo();
        scene->undo_stack->redo();
        QCOMPARE(line->points()[2], moved);

        // Either end moves without touching the points between.
        view->smart_edit_controller->select_item(line);
        gesture(view, handle_point(view, polyline_handle(*editor, 304)), e + QPointF(30, 0));
        QCOMPARE(line->points().last(), e + QPointF(30, 0));
        gesture(view, handle_point(view, polyline_handle(*editor, 300)), a + QPointF(0, 30));
        QCOMPARE(line->points().first(), a + QPointF(0, 30));
        QCOMPARE(line->points()[1], b);
        QCOMPARE(line->points()[2], moved);
        QCOMPARE(line->points()[3], d);
    }

    // Shift snaps each clicked node around the one before, and an undo while placing takes back nodes only.
    void shiftSnapsClickedNodesAndUndoLeavesTheCanvas() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        const int angle = config_->get_shift_line_angle();
        const auto restore_angle = qScopeGuard([this, angle] { config_->set_shift_line_angle(angle); });
        config_->set_shift_line_angle(90);
        auto [scene, view] = polyline_canvas();
        put_rect(scene);
        const int base = scene->undo_stack->count();
        const auto shift = [view = view](bool down) {
            QKeyEvent event(down ? QEvent::KeyPress : QEvent::KeyRelease, Qt::Key_Shift, down ? Qt::ShiftModifier : Qt::NoModifier);
            QApplication::sendEvent(view, &event);
        };
        click_at(view, QPointF(70, 200));
        // The mouse has moved over the view by now, which is what makes it watch for Shift.
        hover_at(view, QPointF(150, 210));
        shift(true);
        click_at(view, QPointF(220, 215));
        click_at(view, QPointF(235, 300));
        auto *line = items_of<PolylineItem>(scene).first();
        QCOMPARE(line->points(), (QList<QPointF>{{70, 200}, {220, 200}, {220, 300}, {220, 300}}));
        // The undo key takes back the last node only; the live end stays snapped around the one before.
        QKeyEvent undo_key(QEvent::KeyPress, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(view->route_key_to_tool(&undo_key, true));
        QCOMPARE(line->points(), (QList<QPointF>{{70, 200}, {220, 200}, {220, 300}}));
        hover_at(view, QPointF(250, 340));
        QCOMPARE(line->points().last(), QPointF(220, 340));
        QCOMPARE(scene->undo_stack->index(), base);
        // Leaving the tool keeps the nodes placed, as one step on top of the rectangle.
        scene->tool_controller->activate("pen");
        shift(false);
        QVERIFY(!placing(scene));
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        QCOMPARE(line->points(), (QList<QPointF>{{70, 200}, {220, 200}}));
        QCOMPARE(scene->undo_stack->index(), base + 1);
        scene->undo_stack->undo();
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        QCOMPARE(items_of<RectItem>(scene).size(), 1);
    }

    // Shift pressed during a drag and let go after the mouse leaves the next arrow unsnapped.
    void shiftLetGoAfterAnArrowDoesNotSnapTheNextOne() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        const int angle = config_->get_shift_line_angle();
        const auto restore_angle = qScopeGuard([this, angle] { config_->set_shift_line_angle(angle); });
        config_->set_shift_line_angle(90);
        auto [scene, view] = polyline_canvas();
        const auto shift = [view = view](bool down) {
            QKeyEvent event(down ? QEvent::KeyPress : QEvent::KeyRelease, Qt::Key_Shift, down ? Qt::ShiftModifier : Qt::NoModifier);
            QApplication::sendEvent(view, &event);
        };
        send(view, QEvent::MouseButtonPress, QPointF(70, 200));
        send(view, QEvent::MouseMove, QPointF(150, 210));
        send(view, QEvent::MouseMove, QPointF(220, 215));
        shift(true);
        send(view, QEvent::MouseButtonRelease, QPointF(220, 215), Qt::NoButton);
        shift(false);
        QCOMPARE(items_of<PolylineItem>(scene).size(), 1);
        QCOMPARE(items_of<PolylineItem>(scene).first()->points(), (QList<QPointF>{{70, 200}, {220, 200}}));
        send(view, QEvent::MouseButtonPress, QPointF(70, 100));
        send(view, QEvent::MouseMove, QPointF(150, 110));
        send(view, QEvent::MouseMove, QPointF(220, 130));
        send(view, QEvent::MouseButtonRelease, QPointF(220, 130), Qt::NoButton);
        QCOMPARE(items_of<PolylineItem>(scene).size(), 2);
        bool found = false;
        for (auto *line : items_of<PolylineItem>(scene))
            found = found || line->points() == QList<QPointF>{{70, 100}, {220, 130}};
        QVERIFY(found);
    }

    // A drag shorter than the minimum is dropped; a click that wobbles a pixel is still a click.
    void aShortPolylineDragIsDroppedAndAClickToleratesJitter() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const QPointF a(70, 60);
        gesture(view, a, a + QPointF(9, 0), 5);
        QVERIFY(!placing(scene));
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        QCOMPARE(scene->undo_stack->count(), 0);
        gesture(view, a, a + QPointF(1, 0));
        QVERIFY(placing(scene));
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QVERIFY(view->route_key_to_tool(&esc));
        QVERIFY(!placing(scene));
        QVERIFY(items_of<PolylineItem>(scene).isEmpty());
        QCOMPARE(scene->undo_stack->count(), 0);
    }

    // A fast drag may reach Qt with no move between press and release. Qt sends the move itself before
    // the release, so through the window the length still decides between a dropped drag and a line.
    void aDragReleasedWithoutMovesIsMeasuredAtTheRelease_data() {
        QTest::addColumn<int>("length");
        QTest::newRow("9 px is dropped") << 9;
        QTest::newRow("10 px is kept") << 10;
    }

    void aDragReleasedWithoutMovesIsMeasuredAtTheRelease() {
        QFETCH(int, length);
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = polyline_canvas();
        const QPointF a(70, 60);
        const auto at = [view](const QPointF &scene_pos) { return view->viewport()->mapTo(view->window(), view->mapFromScene(scene_pos)); };
        QTest::mousePress(view->window()->windowHandle(), Qt::LeftButton, {}, at(a));
        QTest::mouseRelease(view->window()->windowHandle(), Qt::LeftButton, {}, at(a + QPointF(length, 0)));
        QApplication::processEvents();
        QVERIFY(!placing(scene));
        QCOMPARE(scene->undo_stack->count(), length >= 10 ? 1 : 0);
        QCOMPARE(items_of<PolylineItem>(scene).size(), length >= 10 ? 1 : 0);
        if (length >= 10) QCOMPARE(items_of<PolylineItem>(scene).first()->points(), (QList<QPointF>{a, a + QPointF(length, 0)}));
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

    // Whatever the style, the body covers every segment and the head sits on the last one.
    void everyPolylineStyleCoversEverySegment() {
        PolylineItem line({{80, 100}, {260, 100}, {260, 230}, {80, 230}}, QPen(RED, 4));
        for (const auto &style : ArrowItem::STYLES) {
            line.set_arrow_style(style);
            QVERIFY2(line.shape().contains(QPointF(170, 100)), qPrintable(style));
            QVERIFY2(line.shape().contains(QPointF(260, 165)), qPrintable(style));
            QVERIFY2(line.shape().contains(QPointF(170, 230)), qPrintable(style));
            QVERIFY2(!line.shape().contains(QPointF(170, 165)), qPrintable(style));
        }
        // Back to where it began, the last segment runs up and the triangle's tip points up along it.
        PolylineItem loop({{80, 100}, {260, 100}, {260, 230}, {80, 230}, {80, 100}}, QPen(RED, 4), ArrowItem::STYLE_TRIANGLE);
        QVERIFY(loop.path().contains(QPointF(84, 112)));
        QVERIFY(!loop.path().contains(QPointF(92, 104)));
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

    // The highlighter's lines and boxes pick one another in either of those modes, and a
    // selection stays across the switch between them; freehand mode needs Ctrl for both.
    void highlighterLinesAndBoxesPickEachOther() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("highlighter"); });
        config_->update_settings("highlighter", {{"draw_mode", "rect"}});
        auto [scene, view] = canvas("highlighter");
        auto *controller = view->smart_edit_controller.get();
        gesture(view, QPointF(40, 40), QPointF(140, 90), 4);
        QCOMPARE(items_of<RectItem>(scene).size(), 1);
        auto *box = items_of<RectItem>(scene).first();
        controller->clear_selection(true);
        config_->update_settings("highlighter", {{"draw_mode", "line"}});
        gesture(view, QPointF(200, 200), QPointF(360, 260), 5);
        auto *line = items_of<LineItem>(scene).first();
        QCOMPARE(controller->selected_item(), line);

        config_->update_settings("highlighter", {{"draw_mode", "rect"}});
        QCOMPARE(controller->selected_item(), line);
        gesture(view, QPointF(90, 65), QPointF(90, 65), 1);
        QCOMPARE(controller->selected_item(), box);
        gesture(view, QPointF(280, 230), QPointF(280, 230), 1);
        QCOMPARE(controller->selected_item(), line);
        config_->update_settings("highlighter", {{"draw_mode", "line"}});
        QCOMPARE(controller->selected_item(), line);
        gesture(view, QPointF(90, 65), QPointF(90, 65), 1);
        QCOMPARE(controller->selected_item(), box);
        QCOMPARE(items_of<RectItem>(scene).size(), 1);
        QCOMPARE(items_of<StrokeItem>(scene).size(), 1);

        config_->update_settings("highlighter", {{"draw_mode", "freehand"}});
        QVERIFY(!controller->selected_item());
        for (QGraphicsItem *item : std::initializer_list<QGraphicsItem *>{box, line}) {
            QVERIFY(!controller->can_select_item(item, Qt::NoModifier));
            QVERIFY(controller->can_select_item(item, Qt::ControlModifier));
        }
        gesture(view, QPointF(90, 65), QPointF(130, 80), 5);
        QCOMPARE(items_of<StrokeItem>(scene).size(), 2);
        QCOMPARE(box->rect(), QRectF(40, 40, 100, 50));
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

    // Under the mouse, while a click would pick it, a line shows one dashed line along its axis.
    void aLineShowsADashedAxisWhenHovered() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("pen"); });
        config_->update_settings("pen", {{"draw_mode", "line"}});
        auto [scene, view] = canvas("pen");
        gesture(view, QPointF(100, 100), QPointF(300, 180), 5);
        auto *line = items_of<LineItem>(scene).first();
        auto *controller = view->smart_edit_controller.get();
        QCOMPARE(controller->selected_item(), line);
        // Mark-coloured pixels along the middle of the line, clear of the handles at its ends,
        // and how far the farthest one lies from the axis.
        const QColor mark_color(0, 180, 255);
        const QLineF axis(QPointF(100, 100), QPointF(300, 180));
        const auto mark_pixels = [&] {
            const QImage image = view->grab().toImage();
            int count = 0;
            double farthest = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const QColor c = image.pixelColor(x, y);
                    if (std::abs(c.red() - mark_color.red()) >= 40 || std::abs(c.green() - mark_color.green()) >= 40
                        || std::abs(c.blue() - mark_color.blue()) >= 40)
                        continue;
                    const QPointF p = view->mapToScene(QPoint(x, y)) + QPointF(.5, .5) - axis.p1();
                    const QPointF u(axis.dx() / axis.length(), axis.dy() / axis.length());
                    const double along = p.x() * u.x() + p.y() * u.y();
                    if (along < 30 || along > axis.length() - 30) continue;
                    ++count;
                    farthest = std::max(farthest, std::abs(p.x() * u.y() - p.y() * u.x()));
                }
            return std::pair(count, farthest);
        };
        // Selected, the handles mark it.
        QCOMPARE(mark_pixels().first, 0);

        controller->clear_selection(true);
        send(view, QEvent::MouseMove, QPointF(350, 300), Qt::NoButton);
        QCOMPARE(mark_pixels().first, 0);
        send(view, QEvent::MouseMove, QPointF(200, 140), Qt::NoButton);
        QCOMPARE(line->selection_frame_style(), std::optional<Qt::PenStyle>(Qt::DashLine));
        const auto [dashed, farthest] = mark_pixels();
        // A solid 2 px line over the middle 155 px would be about 310 pixels; dashes leave gaps.
        QVERIFY2(dashed > 100 && dashed < 280, qPrintable(QString::number(dashed)));
        QVERIFY2(farthest < 2, qPrintable(QString::number(farthest)));

        // A press in freehand mode draws over the line, so it shows no frame there.
        config_->update_settings("pen", {{"draw_mode", "freehand"}});
        send(view, QEvent::MouseMove, QPointF(350, 300), Qt::NoButton);
        send(view, QEvent::MouseMove, QPointF(200, 140), Qt::NoButton);
        QCOMPARE(line->selection_frame_style(), std::optional<Qt::PenStyle>());
        QCOMPARE(mark_pixels().first, 0);
    }

    void storingABendsPointsKeepsItsShape_data() {
        QTest::addColumn<QString>("style");
        QTest::addColumn<QPointF>("control");
        QTest::addColumn<double>("tolerance");
        for (const char *style : {"single", "double", "line_double", "bar_arrow"}) {
            QTest::newRow(qPrintable(QString("%1 even").arg(style))) << QString(style) << QPointF(200, 60) << .5;
            QTest::newRow(qPrintable(QString("%1 lopsided").arg(style))) << QString(style) << QPointF(110, 70) << .5;
        }
    }

    void storingABendsPointsKeepsItsShape() {
        QFETCH(QString, style);
        QFETCH(QPointF, control);
        QFETCH(double, tolerance);
        ArrowItem single(QPointF(40, 150), QPointF(360, 150), QPen(RED, 6), style);
        single.set_control_point(control);
        ArrowItem stored(QPointF(40, 150), QPointF(360, 150), QPen(RED, 6), style);
        stored.set_control_point(control);
        const auto bends = stored.bend_points();
        // Offered on the drawn shaft.
        QVERIFY(single.path().contains(bends[0]));
        QVERIFY(single.path().contains(bends[1]));
        stored.set_bend_point(0, bends[0]);
        QVERIFY(stored.has_bend_points());
        QCOMPARE(stored.bend_points(), bends);
        QVERIFY(same_outline(single.path(), stored.path(), tolerance));
        QVERIFY(same_outline(stored.path(), single.path(), tolerance));
    }

    void bendPointsMakeAnS() {
        ArrowItem arrow(QPointF(40, 100), QPointF(360, 100), QPen(RED, 4), "triangle");
        arrow.set_control_point(QPointF(200, 100));
        arrow.set_bend_points(std::array<QPointF, 2>{{QPointF(110, 40), QPointF(290, 160)}});
        const auto path = arrow.path();
        for (const auto &on : {QPointF(110, 40), QPointF(200, 100), QPointF(290, 160)}) QVERIFY(path.contains(on));
        for (const auto &off : {QPointF(110, 160), QPointF(290, 40), QPointF(110, 100), QPointF(290, 100)}) QVERIFY(!path.contains(off));
        // Rising steeply out of the lower bend, the head points up and to the right.
        QVERIFY(path.contains(QPointF(356, 108)));
        QVERIFY(!path.contains(QPointF(350, 100)));
        arrow.reset_control_point();
        QVERIFY(!arrow.has_bend_points());
        QVERIFY(!arrow.is_curved());
        QCOMPARE(arrow.path(), ArrowItem(QPointF(40, 100), QPointF(360, 100), QPen(RED, 4), "triangle").path());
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

    void polylineHandlesMarkPointsAndLongSegments() {
        auto [scene, view] = canvas("arrow");
        auto *poly = put_polyline(scene, {{60, 60}, {90, 60}, {250, 60}, {250, 200}});
        view->smart_edit_controller->select_item(poly);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        QCOMPARE(handle_type_name(HandleType::POLYLINE_POINT), QString("polyline_point"));
        QCOMPARE(handle_type_name(HandleType::POLYLINE_INSERT), QString("polyline_insert"));
        const auto points = handles_of(*editor, HandleType::POLYLINE_POINT);
        QCOMPARE(points.size(), size_t(4));
        for (size_t i = 0; i < points.size(); ++i) {
            QCOMPARE(points[i].id, 300 + int(i));
            QCOMPARE(points[i].position, poly->points()[qsizetype(i)]);
        }
        // Only the segments of at least 56 screen pixels (twice the bend spacing) get a middle handle: not the 30 long one.
        const auto inserts = handles_of(*editor, HandleType::POLYLINE_INSERT);
        QCOMPARE(inserts.size(), size_t(2));
        QCOMPARE(inserts[0].id, 601);
        QCOMPARE(inserts[0].position, QPointF(170, 60));
        QCOMPARE(inserts[1].id, 602);
        QCOMPARE(inserts[1].position, QPointF(250, 130));
        QVERIFY(inserts[0].size < points[0].size);

        // Zoomed out the same segments are shorter on screen: at 0.5 the 160 and 140 long ones are 80 and 70, at 0.37 they are 59 and 52.
        editor->screen_transform = [] { return QTransform::fromScale(.5, .5); };
        editor->refresh_handles();
        QCOMPARE(handles_of(*editor, HandleType::POLYLINE_INSERT).size(), size_t(2));
        editor->screen_transform = [] { return QTransform::fromScale(.37, .37); };
        editor->refresh_handles();
        const auto left = handles_of(*editor, HandleType::POLYLINE_INSERT);
        QCOMPARE(left.size(), size_t(1));
        QCOMPARE(left[0].id, 601);
    }

    // Points are squares with a blue edge like a line's ends; the middle handles are small dots that fill in under the mouse.
    void polylineHandlesAreDrawnAsSquaresAndDots() {
        auto [scene, view] = canvas("arrow");
        auto *poly = put_polyline(scene, {{60, 60}, {250, 60}});
        view->smart_edit_controller->select_item(poly);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto blue = [](const QColor &c) { return c.blue() > 200 && c.red() < 120; };
        const auto paint = [&] {
            QImage image(W, H, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::white);
            QPainter painter(&image);
            editor->render(&painter);
            return image;
        };
        auto image = paint();
        QVERIFY(blue(image.pixelColor(60 + 6, 60)));
        QVERIFY(blue(image.pixelColor(250, 60 - 6)));
        QVERIFY(blue(image.pixelColor(155 + 4, 60)));
        QCOMPARE(image.pixelColor(155, 60).rgb(), QColor(Qt::white).rgb());
        // Under the mouse the middle dot is filled.
        editor->set_hovered_handle(polyline_handle(*editor, 600));
        image = paint();
        QCOMPARE(image.pixelColor(155, 60).rgb(), LayerEditor::HOVER_FILL.rgb());
    }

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

    void shiftSnapsAPolylinePointAroundItsNeighbour() {
        config_->set_shift_line_angle(45);
        auto [scene, view] = canvas("arrow");
        auto *poly = put_polyline(scene, {{60, 60}, {200, 60}, {200, 200}, {350, 200}});
        view->smart_edit_controller->select_item(poly);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto near = [](const QPointF &a, const QPointF &b) { return QLineF(a, b).length() < 1e-6; };
        // The second point snaps around the first: (230, 70) is 3 degrees off horizontal.
        gesture(view, handle_point(view, polyline_handle(*editor, 301)), QPointF(230, 70), 3, Qt::ShiftModifier);
        QVERIFY(near(poly->points()[1], QPointF(230, 60)));
        scene->undo_stack->undo();
        // The first point has no earlier neighbour and snaps around the second: (50, 80) is 7 degrees off.
        gesture(view, handle_point(view, polyline_handle(*editor, 300)), QPointF(50, 80), 3, Qt::ShiftModifier);
        QVERIFY(near(poly->points()[0], QPointF(50, 60)));
        scene->undo_stack->undo();
        // Without Shift the point goes where the mouse does; at "any angle" Shift snaps nothing.
        gesture(view, handle_point(view, polyline_handle(*editor, 301)), QPointF(230, 70), 3);
        QCOMPARE(poly->points()[1], QPointF(230, 70));
        scene->undo_stack->undo();
        config_->set_shift_line_angle(0);
        gesture(view, handle_point(view, polyline_handle(*editor, 301)), QPointF(230, 70), 3, Qt::ShiftModifier);
        QCOMPARE(poly->points()[1], QPointF(230, 70));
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

    void aTwoPointPolylineKeepsBothPoints() {
        auto [scene, view] = canvas("arrow");
        auto *poly = put_polyline(scene, {{60, 60}, {200, 60}});
        view->smart_edit_controller->select_item(poly);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        gesture(view, handle_point(view, polyline_handle(*editor, 301)), QPointF(62, 60), 3);
        QCOMPARE(poly->points(), (QList<QPointF>{{60, 60}, {62, 60}}));
        QCOMPARE(handles_of(*editor, HandleType::POLYLINE_POINT).size(), size_t(2));
    }

    void aPolylinePointWinsOverTheMiddleHandleBeside() {
        auto [scene, view] = canvas("arrow");
        auto *poly = put_polyline(scene, {{100, 100}, {140, 140}});
        view->smart_edit_controller->select_item(poly);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        QCOMPARE(handles_of(*editor, HandleType::POLYLINE_INSERT).size(), size_t(1));
        // 15 pixels from the first point and 7 from the middle one: both hit areas cover it.
        QCOMPARE(editor->hit_test(QPointF(115, 115))->handle_type, HandleType::POLYLINE_POINT);
        QCOMPARE(editor->hit_test(QPointF(120, 120))->handle_type, HandleType::POLYLINE_INSERT);
        // Crowded points: the nearer one wins.
        poly->set_points({{100, 100}, {108, 100}});
        editor->refresh_handles();
        QCOMPARE(editor->hit_test(QPointF(107, 100))->id, 301);
        QCOMPARE(editor->hit_test(QPointF(101, 100))->id, 300);
    }

    void theArrowToolPicksPolylinesAndArrowsButThePenDoesNot() {
        auto [scene, view] = canvas("arrow");
        auto *poly = put_polyline(scene, {{60, 60}, {200, 60}, {200, 200}});
        auto *arrow = new ArrowItem(QPointF(260, 300), QPointF(420, 300), QPen(RED, 4));
        scene->addItem(arrow);
        auto *controller = view->smart_edit_controller.get();
        QVERIFY(controller->can_select_item(poly, Qt::NoModifier));
        QVERIFY(controller->can_select_item(arrow, Qt::NoModifier));
        send(view, QEvent::MouseButtonPress, QPointF(130, 60));
        send(view, QEvent::MouseButtonRelease, QPointF(130, 60), Qt::NoButton);
        QCOMPARE(controller->selected_item(), poly);
        send(view, QEvent::MouseButtonPress, QPointF(340, 300));
        send(view, QEvent::MouseButtonRelease, QPointF(340, 300), Qt::NoButton);
        QCOMPARE(controller->selected_item(), arrow);
        // The pen takes neither with a plain press.
        scene->tool_controller->activate("pen");
        QVERIFY(!controller->can_select_item(poly, Qt::NoModifier));
        QVERIFY(!controller->can_select_item(arrow, Qt::NoModifier));
    }

    void switchingTheDrawModeKeepsASelectedPolyline() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto [scene, view] = canvas("arrow");
        auto *poly = put_polyline(scene, {{60, 60}, {200, 60}, {200, 200}});
        auto *arrow = new ArrowItem(QPointF(260, 300), QPointF(420, 300), QPen(RED, 4));
        scene->addItem(arrow);
        auto *controller = view->smart_edit_controller.get();
        controller->select_item(poly);
        for (const char *mode : {"polyline", "single", "polyline"}) {
            config_->update_settings("arrow", {{"draw_mode", mode}});
            QCOMPARE(controller->selected_item(), poly);
            QVERIFY(controller->layer_editor->is_editing());
        }
        controller->select_item(arrow);
        config_->update_settings("arrow", {{"draw_mode", "single"}});
        QCOMPARE(controller->selected_item(), arrow);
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

    void theEraserErasesAPolylineAsOneUndoStep() {
        auto [scene, view] = canvas("eraser");
        auto *poly = put_polyline(scene, {{60, 60}, {200, 60}, {200, 200}});
        const int before = scene->undo_stack->count();
        gesture(view, QPointF(130, 45), QPointF(130, 75), 4);
        QVERIFY(!poly->scene());
        QCOMPARE(scene->undo_stack->count() - before, 1);
        scene->undo_stack->undo();
        QCOMPARE(poly->scene(), scene);
        QCOMPARE(poly->points().size(), qsizetype(3));
    }

    void aColourChangeReachesASelectedPolyline() {
        auto [scene, view] = canvas("rect", true);
        auto *poly = put_polyline(scene, {{60, 60}, {200, 60}, {200, 200}});
        poly->set_visual_opacity(0.5);
        view->smart_edit_controller->select_item(poly);
        QVERIFY(view->smart_edit_controller->is_cross_tool_selection());
        const auto tool = scene->tool_controller->ctx;
        view->apply_toolbar_color(QColor("#00AA55"));
        QCOMPARE(poly->color.rgb(), QColor("#00AA55").rgb());
        // The opacity chosen before stays.
        QCOMPARE(poly->color.alpha(), 128);
        view->apply_toolbar_width(8.0);
        QCOMPARE(poly->base_width, 8.0);
        view->apply_toolbar_opacity(1.0);
        QCOMPARE(poly->color.alpha(), 255);
        // The rectangle tool keeps its own style.
        QCOMPARE(scene->tool_controller->ctx.color, tool.color);
        QCOMPARE(scene->tool_controller->ctx.stroke_width, tool.stroke_width);
        QCOMPARE(scene->tool_controller->ctx.opacity, tool.opacity);
    }

    void crowdedArrowHandlesPickTheNearest() {
        auto [scene, view] = canvas("arrow");
        auto *arrow = new ArrowItem(QPointF(100, 100), QPointF(140, 100), QPen(RED, 4));
        scene->addItem(arrow);
        view->smart_edit_controller->select_item(arrow);
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto start = handle_point(view, *handle_of(*editor, HandleType::ARROW_START));
        const auto control = handle_point(view, *handle_of(*editor, HandleType::ARROW_CONTROL));
        // Both hit areas cover the point between them; the closer handle wins, whatever the order.
        QCOMPARE(editor->hit_test(control - QPointF(3, 0))->handle_type, HandleType::ARROW_CONTROL);
        QCOMPARE(editor->hit_test(start + QPointF(3, 0))->handle_type, HandleType::ARROW_START);
        QCOMPARE(handle_type_name(HandleType::ARROW_BEND), QString("arrow_bend"));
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

    void numberButtonsSpreadOutAroundATinyNumber() {
        NumberItem tiny(1, QPointF(100, 100), 4.0, RED);
        LayerEditor editor;
        // Zoomed out to half, the circle is 4 screen pixels across.
        editor.screen_transform = [] { return QTransform::fromScale(.5, .5); };
        QVERIFY(editor.start_edit(&tiny));
        // The buttons hang on a frame about the centre: 14 + 6 screen pixels (40 units) wide, and tall
        // enough for + and - stacked above the pointer button, two steps of 18 (72 units).
        QCOMPARE(handle_of(editor, HandleType::NUMBER_INCREMENT)->position, QPointF(80, 64));
        QCOMPARE(handle_of(editor, HandleType::NUMBER_DECREMENT)->position, QPointF(80, 64));
        QCOMPARE(handle_of(editor, HandleType::NUMBER_DECREMENT)->offset, QPointF(0, 18));
        QCOMPARE(handle_of(editor, HandleType::NUMBER_DELETE)->position, QPointF(120, 64));
        QCOMPARE(handle_of(editor, HandleType::NUMBER_ARROW)->position, QPointF(80, 136));
        QCOMPARE(handle_of(editor, HandleType::NUMBER_LABEL)->position, QPointF(120, 136));
        for (size_t i = 0; i < editor.handles.size(); ++i)
            for (size_t j = i + 1; j < editor.handles.size(); ++j)
                QVERIFY(!editor.screen_rect(editor.handles[i]).intersects(editor.screen_rect(editor.handles[j])));
        // A number large enough keeps them on its own corners.
        NumberItem large(1, QPointF(100, 100), 30.0, RED);
        editor.screen_transform = {};
        QVERIFY(editor.start_edit(&large));
        QCOMPARE(handle_of(editor, HandleType::NUMBER_INCREMENT)->position, QPointF(70, 70));
        QCOMPARE(handle_of(editor, HandleType::NUMBER_DELETE)->position, QPointF(130, 70));
    }

    void textButtonsKeepApartOnTinyText() {
        std::unique_ptr<TextItem> item(new_text("1", QPointF(0, 0), 6));
        LayerEditor editor;
        editor.screen_transform = [] { return QTransform::fromScale(.25, .25); };
        QVERIFY(editor.start_edit(item.get()));
        for (size_t i = 0; i < editor.handles.size(); ++i)
            for (size_t j = i + 1; j < editor.handles.size(); ++j)
                QVERIFY(!editor.screen_rect(editor.handles[i]).intersects(editor.screen_rect(editor.handles[j])));
        const auto rotate = *handle_of(editor, HandleType::ROTATE);
        const auto remove = *handle_of(editor, HandleType::ITEM_DELETE);
        QCOMPARE(editor.screen_center(remove).x() - editor.screen_center(rotate).x(), 20.);
        // Inside the delete button but also within the rotate button's padding: the button itself wins.
        const auto screen_point = editor.screen_center(remove) - QPointF(6, 0);
        QVERIFY(rotate.hit_rect_at(editor.screen_center(rotate)).contains(screen_point));
        QCOMPARE(editor.hit_test(screen_point * 4)->handle_type, HandleType::ITEM_DELETE);
    }

    void numberPointerIsATailNearTheCircleAndAnArrowFurtherOut() {
        NumberItem number(1, QPointF(0, 0), 20.0, RED);
        QVERIFY(number.pointer_path().isEmpty());
        number.set_arrow_tip(QPointF(15, 0));
        QVERIFY(number.pointer_path().isEmpty());
        // Within two radii: a tail from the circle 30 degrees either side to the tip.
        number.set_arrow_tip(QPointF(36, 0));
        const auto tail = number.pointer_path();
        QCOMPARE(tail.boundingRect().right(), 36.);
        QCOMPARE(tail.boundingRect().top(), -10.);
        QVERIFY(tail.contains(QPointF(30, 0)));
        // Further out: the arrow tool's arrow in the chosen style, 0.2 radii wide, from under the circle.
        number.set_arrow_tip(QPointF(100, 0));
        const auto arrow = number.pointer_path();
        QVERIFY(arrow.contains(QPointF(60, 0)));
        QVERIFY(arrow.contains(QPointF(98, 0)));
        QVERIFY(!arrow.contains(QPointF(101, 0)));
        QCOMPARE(arrow, ArrowItem(QPointF(14, 0), QPointF(100, 0), QPen(RED, 4), "single").path());
        // The head's rounded tip reaches the tip to within a few hundredths of a pixel.
        QVERIFY(qAbs(number.boundingRect().right() - (100 + NumberItem::CLICK_MARGIN)) < .05);
        QVERIFY(number.shape().contains(QPointF(60, 0)));
        number.apply_extras_state({{"arrow_style", "line"}});
        QCOMPARE(number.arrow_style(), QString("line"));
        QCOMPARE(number.pointer_path(), ArrowItem(QPointF(14, 0), QPointF(100, 0), QPen(RED, 4), "line").path());
        // Double-headed and unknown styles are not taken.
        number.apply_extras_state({{"arrow_style", "double"}});
        QCOMPARE(number.arrow_style(), QString("line"));
    }

    void numberLabelSizeOutlineAndGuide() {
        NumberItem number(1, QPointF(0, 0), 20.0, RED);
        number.set_label("ab", QPointF(26, 0));
        auto *label = number.label();
        // Five sizes in shares of the radius, the middle by default.
        QCOMPARE(label->font().pixelSize(), 18);
        number.apply_extras_state({{"label_size", 4}});
        QCOMPARE(label->font().pixelSize(), 29);
        number.apply_extras_state({{"label_size", 0}});
        QCOMPARE(label->font().pixelSize(), 10);
        // White around dark text, black around light text.
        QCOMPARE(number.label_outline_color(), QColor(Qt::white));
        number.color = QColor("#FFEE00");
        QCOMPARE(number.label_outline_color(), QColor(Qt::black));
        // The guide line: off by default; on, it leaves the circle towards the text's bottom-left
        // corner and runs under the text.
        QVERIFY(!number.guide() || !number.guide()->isVisible());
        number.apply_extras_state({{"label_guide", true}});
        QVERIFY(number.guide() && number.guide()->isVisible());
        const qreal margin = label->document()->documentMargin();
        const auto text = label->mapRectToParent(label->boundingRect().adjusted(margin, margin, -margin, -margin));
        const auto path = number.guide()->path();
        QCOMPARE(path.elementCount(), 3);
        QCOMPARE(QPointF(path.elementAt(1)), text.bottomLeft());
        QCOMPARE(QPointF(path.elementAt(2)), text.bottomRight());
        QCOMPARE(QLineF(QPointF(), QPointF(path.elementAt(0))).length(), 20.);
        // Over the circle it drops straight from the top of the circle to the text's bottom edge.
        label->set_anchor(QPointF(-30, -60));
        label->setPlainText("a wide label");
        const auto above = number.guide()->path();
        QCOMPARE(QPointF(above.elementAt(0)), QPointF(0, -20));
        QCOMPARE(above.elementAt(1).x, 0.);
        // Gone with the text.
        number.set_label(QString());
        QVERIFY(!number.guide()->isVisible());
        // The style rides in the undo state.
        const auto state = number.extras_state();
        NumberItem copy(1, QPointF(0, 0), 20.0, RED);
        copy.apply_extras_state(state);
        QCOMPARE(copy.label_size_level(), 0);
        QVERIFY(copy.label_guide());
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

    void wheelWhileTypingTheLabelScalesNumberAndLabelTogether() {
        auto [scene, view] = canvas("number");
        auto *number = new NumberItem(1, QPointF(200, 200), 20.0, RED);
        scene->addItem(number);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(number)));
        view->smart_edit_controller->select_item(number);
        auto *label = number->begin_label_edit();
        QCOMPARE(view->get_active_text_item(), label);
        // The wheel steps the tool width by one and scales the selection by the same ratio.
        const double width = scene->tool_controller->ctx.stroke_width;
        wheel(view, 120);
        const double factor = (width + 1) / width;
        QCOMPARE(number->radius, 20 * factor);
        QCOMPARE(label->font().pixelSize(), qRound(number->radius * NumberItem::LABEL_SIZE_LEVELS[NumberItem::DEFAULT_LABEL_SIZE_LEVEL]));
        QCOMPARE(label->anchor(), QPointF(26, 0) * factor);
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

    void labelAndPointerStartInTheirOwnPlacesWhereverTheOtherIs() {
        // The label sits level with the circle on its right, the pointer goes right; overlapping is fine.
        NumberItem labelled(1, QPointF(0, 0), 20.0, RED);
        labelled.set_label("a");
        labelled.toggle_arrow();
        QCOMPARE(labelled.arrow_tip(), std::optional<QPointF>(QPointF(60, 0)));
        QCOMPARE(labelled.label()->anchor(), QPointF(26, 0));
        NumberItem pointed(1, QPointF(0, 0), 20.0, RED);
        pointed.set_arrow_tip(QPointF(50, -50));
        pointed.set_label("b");
        QCOMPARE(pointed.label()->anchor(), QPointF(26, 0));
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

    void theLabelFollowsTheMouseFromItsFirstPixel() {
        auto [scene, view] = canvas("number");
        auto *number = new NumberItem(1, QPointF(200, 200), 20.0, RED);
        scene->addItem(number);
        view->smart_edit_controller->select_item(number);
        number->set_label("note");
        auto *label = number->label();
        const auto grab = label->sceneBoundingRect().center();
        send(view, QEvent::MouseButtonPress, grab);
        send(view, QEvent::MouseMove, grab + QPointF(0, 2));
        QCOMPARE(label->anchor(), QPointF(26, 2));
        // Let go that close, it was a click: the label goes back and typing starts.
        send(view, QEvent::MouseButtonRelease, grab + QPointF(0, 2), Qt::NoButton);
        QCOMPARE(label->anchor(), QPointF(26, 0));
        QVERIFY(label->is_editing());
    }

    // Either half of the line's width takes clicks, on both parts of it; the corner between them does not.
    void theGuideLineTakesClicksAcrossItsWidth() {
        for (const QPointF anchor : {QPointF(40, -40), QPointF(40, 40), QPointF(-160, -40)}) {
            NumberItem number(1, QPointF(0, 0), 30.0, RED);
            number.apply_extras_state({{"label_guide", true}});
            number.set_label("note", anchor);
            const auto *guide = number.guide();
            QVERIFY(guide && guide->isVisible());
            const auto path = guide->path();
            QCOMPARE(path.elementCount(), 3);
            const auto shape = guide->shape();
            const qreal reach = guide->pen().widthF() / 2 * .7;
            for (int i = 1; i < 3; ++i) {
                const QLineF part(path.elementAt(i - 1), path.elementAt(i));
                const auto normal = part.normalVector().unitVector();
                const QPointF side(normal.dx() * reach, normal.dy() * reach);
                for (const qreal at : {.2, .5, .8}) {
                    QVERIFY(shape.contains(part.pointAt(at) + side));
                    QVERIFY(shape.contains(part.pointAt(at) - side));
                }
            }
            QVERIFY(!shape.contains((QPointF(path.elementAt(0)) + path.elementAt(1) + path.elementAt(2)) / 3));
        }
    }

    void theGuideLineIsDrawnSmooth() {
        NumberItem number(1, QPointF(0, 0), 20.0, RED);
        number.apply_extras_state({{"label_guide", true}});
        number.set_label("note", QPointF(40, 40));
        auto *guide = number.guide();
        QVERIFY(guide && guide->isVisible());
        const auto bounds = guide->boundingRect();
        QImage image(bounds.size().toSize() + QSize(4, 4), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        {
            QPainter painter(&image);
            painter.translate(QPointF(2, 2) - bounds.topLeft());
            QStyleOptionGraphicsItem option;
            guide->paint(&painter, &option, nullptr);
        }
        // The slanted part from the circle shows blended edge pixels, not stairs.
        int blended = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const int alpha = qAlpha(image.pixel(x, y));
                blended += alpha > 0 && alpha < 255;
            }
        QVERIFY2(blended > 10, qPrintable(QString::number(blended)));
    }

    void whileTypingTheLabelTheMouseMovesItAndNeverMovesTheCaret() {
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
        for (const QChar ch : QString("note")) {
            QKeyEvent typed(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QString(ch));
            QApplication::sendEvent(view->viewport(), &typed);
        }
        const int typed_at = scene->undo_stack->count();
        const auto first_letter = [label] {
            const auto box = label->sceneBoundingRect();
            return QPointF(box.left() + 6, box.center().y());
        };
        // A click on the first letter leaves the caret at the end.
        send(view, QEvent::MouseButtonPress, first_letter());
        send(view, QEvent::MouseButtonRelease, first_letter(), Qt::NoButton);
        QVERIFY(label->is_editing());
        QCOMPARE(label->textCursor().position(), 4);
        QVERIFY(!label->textCursor().hasSelection());
        // A drag from inside the text moves the label, still typing, instead of selecting.
        const auto grab = first_letter();
        gesture(view, grab, grab + QPointF(0, 40));
        QCOMPARE(label->anchor(), QPointF(26, 40));
        QCOMPARE(number->pos(), QPointF(200, 200));
        QVERIFY(label->is_editing());
        QCOMPARE(label->textCursor().position(), 4);
        QVERIFY(!label->textCursor().hasSelection());
        QCOMPARE(label->toPlainText(), QString("note"));
        // A double click selects all of it, without confirming the capture.
        const auto middle = label->sceneBoundingRect().center();
        send(view, QEvent::MouseButtonPress, middle);
        send(view, QEvent::MouseButtonRelease, middle, Qt::NoButton);
        send(view, QEvent::MouseButtonDblClick, middle);
        send(view, QEvent::MouseButtonRelease, middle, Qt::NoButton);
        QVERIFY(label->is_editing());
        QCOMPARE(label->textCursor().selectedText(), QString("note"));
        // The typing and the move end as one step.
        send(view, QEvent::MouseButtonPress, QPointF(60, 60));
        send(view, QEvent::MouseButtonRelease, QPointF(60, 60), Qt::NoButton);
        QVERIFY(!label->is_editing());
        QCOMPARE(scene->undo_stack->count(), typed_at + 1);
        scene->undo_stack->undo();
        QCOMPARE(number->label_text(), QString());
        scene->undo_stack->redo();
        QCOMPARE(number->label_text(), QString("note"));
        QCOMPARE(label->anchor(), QPointF(26, 40));
        // Not typing, a double click starts typing with everything selected.
        send(view, QEvent::MouseButtonPress, label->sceneBoundingRect().center());
        send(view, QEvent::MouseButtonRelease, label->sceneBoundingRect().center(), Qt::NoButton);
        send(view, QEvent::MouseButtonPress, QPointF(60, 60));
        send(view, QEvent::MouseButtonRelease, QPointF(60, 60), Qt::NoButton);
        QVERIFY(!label->is_editing());
        const auto again = label->sceneBoundingRect().center();
        send(view, QEvent::MouseButtonPress, again);
        send(view, QEvent::MouseButtonRelease, again, Qt::NoButton);
        send(view, QEvent::MouseButtonDblClick, again);
        send(view, QEvent::MouseButtonRelease, again, Qt::NoButton);
        QVERIFY(label->is_editing());
        QCOMPARE(label->textCursor().selectedText(), QString("note"));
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

    void partsOfANumberBelongToIt() {
        auto [scene, view] = canvas("number");
        Q_UNUSED(view);
        auto *number = put_labelled_number(scene, QPointF(200, 200), QPointF(26, 0));
        QVERIFY(number->guide() && number->guide()->isVisible());
        QCOMPARE(annotation_owner(number), number);
        QCOMPARE(annotation_owner(number->label()), number);
        QCOMPARE(annotation_owner(number->guide()), number);
        QCOMPARE(annotation_owner(nullptr), nullptr);
    }

    void areaLookupsTakeANumberOnceWithItsParts() {
        auto [scene, view] = canvas("number");
        Q_UNUSED(view);
        // Circle, label and guide all inside: the number once, none of its parts on their own.
        auto *inside = put_labelled_number(scene, QPointF(200, 200), QPointF(26, 0));
        auto found = scene->get_drawing_items_in_rect(QRectF(100, 100, 300, 200));
        QCOMPARE(found.size(), 1);
        QCOMPARE(found.first(), inside);
        // Only the label reaches into the area: the number still comes along.
        auto *outside = put_labelled_number(scene, QPointF(200, 520), QPointF(-20, -200));
        const auto label_area = outside->label()->sceneBoundingRect();
        QVERIFY(!outside->sceneBoundingRect().intersects(label_area));
        found = scene->get_drawing_items_in_rect(label_area);
        QCOMPARE(found.size(), 1);
        QCOMPARE(found.first(), outside);
    }

    void clickingANumbersGuideLineSelectsTheNumber() {
        auto [scene, view] = canvas("number");
        // The label well away, so the line runs clear of the circle's click margin.
        auto *number = put_labelled_number(scene, QPointF(200, 200), QPointF(60, 0));
        auto *controller = view->smart_edit_controller.get();
        controller->clear_selection(true);
        // Halfway along the stretch from the circle to the label, clear of both.
        const auto path = number->guide()->path();
        const auto on_line = number->mapToScene((QPointF(path.elementAt(0)) + QPointF(path.elementAt(1))) / 2);
        QVERIFY(!number->contains(number->mapFromScene(on_line)));
        QVERIFY(!number->label()->contains(number->label()->mapFromScene(on_line)));
        QVERIFY(scene->items(on_line).contains(number->guide()));
        QVERIFY(controller->handle_press(QPointF(), on_line, Qt::LeftButton, Qt::NoModifier));
        QCOMPARE(controller->selected_item(), number);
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

    void aNumberCopiesItsPointerAndLabel() {
        NumberItem source(2, QPointF(0, 0), 20.0, RED);
        source.set_arrow_tip(QPointF(0, 70));
        source.set_label("here", QPointF(30, -5));
        std::unique_ptr<QGraphicsItem> cloned(clone_graphics_item(&source));
        auto &copy = dynamic_cast<NumberItem &>(*cloned);
        QCOMPARE(copy.arrow_tip(), std::optional<QPointF>(QPointF(0, 70)));
        QCOMPARE(copy.label_text(), QString("here"));
        QCOMPARE(copy.label()->anchor(), QPointF(30, -5));
        QCOMPARE(copy.label()->parentItem(), &copy);
    }

    void aNumbersLabelStaysOnItsAnchorWhenItsSizeChanges() {
        NumberItem number(1, QPointF(0, 0), 20.0, RED);
        number.set_label("note", QPointF(30, -5));
        const auto middle = [&number] { return number.label()->mapRectToParent(number.label()->boundingRect()).center().y(); };
        QCOMPARE(middle(), -5.0);
        number.apply_extras_state({{"label_size", 4}});
        QCOMPARE(middle(), -5.0);
    }

    void hoveringAHandleChangesTheCursor() {
        auto [scene, view] = canvas("rect");
        auto *item = put_rect(scene);
        view->smart_edit_controller->select_item(item);
        // Selecting queues a cursor refresh; real input arrives after the event loop ran it.
        QApplication::processEvents();
        auto *editor = view->smart_edit_controller->layer_editor.get();
        const auto corner = *handle_of(*editor, HandleType::CORNER_BR);
        send(view, QEvent::MouseMove, handle_point(view, corner), Qt::NoButton);
        QVERIFY(editor->hovered_handle() && editor->hovered_handle()->id == corner.id);
        QCOMPARE(view->viewport()->cursor().shape(), corner.cursor.shape());
        // Over the outline between handles the item shows that it can be moved.
        send(view, QEvent::MouseMove, QPointF(95, 60), Qt::NoButton);
        QVERIFY(!editor->hovered_handle());
        QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
        // Rendering draws the handles in viewport coordinates.
        QImage image(W, H, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter painter(&image);
        editor->render(&painter);
        painter.end();
        // A white handle with the theme outline: its square holds outline pixels.
        const auto square = editor->screen_rect(corner).toAlignedRect();
        int outline = 0;
        for (int x = square.left(); x <= square.right(); ++x)
            for (int y = square.top(); y <= square.bottom(); ++y)
                if (image.pixelColor(x, y) == LayerEditor::HANDLE_COLOR) ++outline;
        QVERIFY(outline > 10);
        QVERIFY(editor->screen_bounds().contains(square));
    }

    void movingAlongAnItemKeepsTheMoveCursor() {
        auto [scene, view] = canvas("rect");
        auto *item = put_rect(scene);
        QApplication::processEvents();
        for (const bool selected : {false, true}) {
            if (selected) {
                view->smart_edit_controller->select_item(item);
                QApplication::processEvents();
            }
            // Along the top edge, clear of the corner and middle handles.
            send(view, QEvent::MouseMove, QPointF(88, 60), Qt::NoButton);
            QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
            CursorLog log(view->viewport());
            for (int i = 1; i <= 4; ++i) send(view, QEvent::MouseMove, QPointF(88 + i * 3, 60), Qt::NoButton);
            QVERIFY2(!log.shapes.contains(Qt::CrossCursor), qPrintable(QString("selected=%1: %2").arg(selected).arg(log.describe())));
            QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
        }
    }

    void leavingAnItemBringsBackTheToolCursor() {
        // Tools with a cursor of their own: the move cursor shows over the item only.
        for (const QString tool : {"text", "number"}) {
            auto [scene, view] = canvas(tool);
            QList<QPointF> path;
            if (tool == "text") {
                auto *text = new_text("note", QPointF(150, 150));
                scene->addItem(text);
                path = {text->sceneBoundingRect().center(), text->sceneBoundingRect().center() + QPointF(3, 0)};
            } else {
                auto *number = put_labelled_number(scene, QPointF(200, 200), QPointF(26, 0));
                path = {number->sceneBoundingRect().center(), number->label()->sceneBoundingRect().center()};
            }
            QApplication::processEvents();
            send(view, QEvent::MouseMove, QPointF(20, 20), Qt::NoButton);
            const auto tool_shape = view->viewport()->cursor().shape();
            QVERIFY2(tool_shape != Qt::SizeAllCursor && tool_shape != Qt::CrossCursor, qPrintable(tool));
            CursorLog log(view->viewport());
            for (const auto &point : path) {
                send(view, QEvent::MouseMove, point, Qt::NoButton);
                QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
            }
            send(view, QEvent::MouseMove, QPointF(20, 20), Qt::NoButton);
            QCOMPARE(view->viewport()->cursor().shape(), tool_shape);
            QVERIFY2(!log.shapes.contains(Qt::CrossCursor), qPrintable(tool + ": " + log.describe()));
        }
    }

    void ctrlShowsTheMoveCursorOverItemsItWouldSelect() {
        // A stroke, and with the host's permission another tool's item, are selected by Ctrl+click only.
        for (const bool cross_tool : {false, true}) {
            auto [scene, view] = canvas("rect", cross_tool);
            QGraphicsItem *item = nullptr;
            if (cross_tool) {
                item = new ArrowItem(QPointF(40, 200), QPointF(240, 200), QPen(RED, 6));
            } else {
                item = new_stroke(6.0);
                item->setPos(40, 200);
            }
            scene->addItem(item);
            QApplication::processEvents();
            const char *tag = cross_tool ? "arrow" : "stroke";
            const QPointF on_item(65, 200);
            send(view, QEvent::MouseMove, on_item, Qt::NoButton);
            QVERIFY2(view->viewport()->cursor().shape() != Qt::SizeAllCursor, tag);
            send(view, QEvent::MouseMove, on_item + QPointF(3, 0), Qt::NoButton, Qt::ControlModifier);
            QVERIFY2(view->viewport()->cursor().shape() == Qt::SizeAllCursor, tag);
            send(view, QEvent::MouseMove, on_item, Qt::NoButton);
            QVERIFY2(view->viewport()->cursor().shape() != Qt::SizeAllCursor, tag);
        }
    }

    void ctrlWithTheMouseAtRestUpdatesTheCursor() {
        auto [scene, view] = canvas("rect");
        auto *stroke = new_stroke(6.0);
        stroke->setPos(40, 200);
        scene->addItem(stroke);
        QApplication::processEvents();
        const QPointF on_stroke(65, 200);
        QCursor::setPos(view->viewport()->mapToGlobal(view->mapFromScene(on_stroke)));
        send(view, QEvent::MouseMove, on_stroke, Qt::NoButton);
        const auto tool_shape = view->viewport()->cursor().shape();
        QVERIFY(tool_shape != Qt::SizeAllCursor);
        const auto key = [view](QEvent::Type type, Qt::KeyboardModifiers modifiers) {
            QKeyEvent event(type, Qt::Key_Control, modifiers);
            QApplication::sendEvent(view, &event);
        };
        key(QEvent::KeyPress, Qt::ControlModifier);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
        key(QEvent::KeyRelease, Qt::NoModifier);
        QCOMPARE(view->viewport()->cursor().shape(), tool_shape);
        // Once selected it drags without Ctrl, so releasing Ctrl keeps the move cursor.
        key(QEvent::KeyPress, Qt::ControlModifier);
        send(view, QEvent::MouseButtonPress, on_stroke, Qt::LeftButton, Qt::ControlModifier);
        send(view, QEvent::MouseButtonRelease, on_stroke, Qt::NoButton, Qt::ControlModifier);
        QCOMPARE(view->smart_edit_controller->selected_item(), stroke);
        key(QEvent::KeyRelease, Qt::NoModifier);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
        send(view, QEvent::MouseMove, on_stroke + QPointF(3, 0), Qt::NoButton);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
    }

    // ---- Which items a click selects ----

    void ctrlSelectsAnyItemOnlyWhenTheHostAllowsIt() {
        QGraphicsScene scene;
        SmartEditController controller(&scene);
        controller.current_tool_id = "text";
        auto *ellipse = new EllipseItem(QRectF(0, 0, 20, 20), QPen(RED, 4));
        auto *text = new_text();
        auto *stroke = new_stroke();
        for (auto *item : std::initializer_list<QGraphicsItem *>{ellipse, text, stroke}) scene.addItem(item);
        QVERIFY(!controller.can_select_item(ellipse, Qt::NoModifier));
        QVERIFY(!controller.can_select_item(ellipse, Qt::ControlModifier));
        // Without the capability Ctrl still picks strokes, as it always did.
        QVERIFY(controller.can_select_item(stroke, Qt::ControlModifier));
        controller.cross_tool_select_enabled = true;
        for (const char *tool : {"text", "cursor", "eraser", "mosaic"}) {
            controller.current_tool_id = tool;
            QVERIFY2(controller.can_select_item(ellipse, Qt::ControlModifier), tool);
            QVERIFY2(controller.can_select_item(text, Qt::ControlModifier), tool);
            QVERIFY2(controller.can_select_item(stroke, Qt::ControlModifier), tool);
        }
        controller.current_tool_id = "rect";
        controller.select_item(ellipse);
        QCOMPARE(controller.get_item_tool_id(ellipse), QString("ellipse"));
        QVERIFY(controller.is_cross_tool_selection());
        controller.clear_selection();
        QVERIFY(!controller.selected_item());
    }

    void aPlainClickSkipsTopTextButCtrlTakesIt() {
        QGraphicsScene scene;
        auto *rect = new RectItem(QRectF(0, 0, 80, 40), QPen(RED, 6));
        auto *text = new_text("overlap");
        text->setZValue(30);
        scene.addItem(rect);
        scene.addItem(text);
        SmartEditController controller(&scene);
        controller.current_tool_id = "rect";
        QVERIFY(controller.handle_press(QPointF(2, 2), QPointF(2, 2), Qt::LeftButton, Qt::NoModifier));
        QCOMPARE(controller.selected_item(), rect);
        // The view must drag the lower item itself: Qt would give the gesture to the text.
        QVERIFY(controller.press_requires_manual_dispatch);
        controller.clear_selection();
        controller.cross_tool_select_enabled = true;
        QVERIFY(controller.handle_press(QPointF(2, 2), QPointF(2, 2), Qt::LeftButton, Qt::ControlModifier));
        QCOMPARE(controller.selected_item(), text);
    }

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

    void theHoverGoesWhereAPressWould() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        auto *text = new TextItem("cover", QPointF(55, 95), text_font(), QColor("black"));
        scene->addItem(text);
        QApplication::processEvents();
        const QPointF on_rect(130, 60), overlap(60, 105), on_text(80, 105);
        QVERIFY(text->sceneBoundingRect().contains(overlap) && text->sceneBoundingRect().contains(on_text));
        QVERIFY(!rect->contains(on_text) && !text->sceneBoundingRect().contains(on_rect));
        send(view, QEvent::MouseMove, QPointF(20, 20), Qt::NoButton);
        const auto tool_shape = view->viewport()->cursor().shape();
        // Past the text the rect tool does not take, to the rect below it.
        for (const auto &point : {on_rect, overlap}) {
            send(view, QEvent::MouseMove, point, Qt::NoButton);
            QCOMPARE(rect->selection_frame_style(), std::optional<Qt::PenStyle>(Qt::DashLine));
            QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
        }
        QCOMPARE(text->selection_frame_style(), std::optional<Qt::PenStyle>());
        send(view, QEvent::MouseMove, on_text, Qt::NoButton);
        QCOMPARE(rect->selection_frame_style(), std::optional<Qt::PenStyle>());
        QCOMPARE(view->viewport()->cursor().shape(), tool_shape);
        // Of two rects only the top one shows it.
        auto *top = new RectItem(QRectF(40, 80, 60, 60), QPen(RED, 4));
        scene->addItem(top);
        QApplication::processEvents();
        send(view, QEvent::MouseMove, QPointF(60, 80), Qt::NoButton);
        QCOMPARE(top->selection_frame_style(), std::optional<Qt::PenStyle>(Qt::DashLine));
        QCOMPARE(rect->selection_frame_style(), std::optional<Qt::PenStyle>());
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(view, &leave);
        QCOMPARE(top->selection_frame_style(), std::optional<Qt::PenStyle>());
    }

    void switchingToolsWithTheMouseAtRestMovesTheHover() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        auto *arrow = new ArrowItem(QPointF(130, 30), QPointF(130, 90), QPen(RED, 6));
        scene->addItem(arrow);
        QApplication::processEvents();
        const QPointF crossing(130, 60);
        QCursor::setPos(view->viewport()->mapToGlobal(view->mapFromScene(crossing)));
        send(view, QEvent::MouseMove, crossing, Qt::NoButton);
        QCOMPARE(rect->selection_frame_style(), std::optional<Qt::PenStyle>(Qt::DashLine));
        scene->tool_controller->activate("arrow");
        QCOMPARE(arrow->selection_frame_style(), std::optional<Qt::PenStyle>(Qt::DashLine));
        QCOMPARE(rect->selection_frame_style(), std::optional<Qt::PenStyle>());
        QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
        // The pen draws over both.
        scene->tool_controller->activate("pen");
        QCOMPARE(arrow->selection_frame_style(), std::optional<Qt::PenStyle>());
        QVERIFY(view->viewport()->cursor().shape() != Qt::SizeAllCursor);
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

    void crossToolSelectionIsHostScoped() {
        auto [plain_scene, plain] = canvas();
        auto [cross_scene, cross] = canvas("cursor", true);
        Q_UNUSED(plain_scene);
        Q_UNUSED(cross_scene);
        QVERIFY(!plain->smart_edit_controller->cross_tool_select_enabled);
        QVERIFY(cross->smart_edit_controller->cross_tool_select_enabled);
    }

    // ---- The wheel ----

    void wheelChangesWidthOpacityNumberAndTextSize() {
        auto [scene, view] = canvas("rect");
        auto &ctx = scene->tool_controller->ctx;
        const double width = ctx.stroke_width;
        wheel(view, 120);
        QCOMPARE(ctx.stroke_width, width + 1);
        wheel(view, -120);
        QCOMPARE(ctx.stroke_width, width);
        // A selected item follows the width.
        auto *item = put_rect(scene);
        view->smart_edit_controller->select_item(item);
        const double item_width = *item->get_stroke_width();
        wheel(view, 120);
        QVERIFY(*item->get_stroke_width() > item_width);
        // Ctrl adjusts opacity in 5% steps.
        const double opacity = ctx.opacity;
        wheel(view, -120, Qt::ControlModifier);
        QVERIFY(std::abs(ctx.opacity - std::max(0.0, opacity - 0.05)) < 1e-6);
        QVERIFY(std::abs(*item->get_visual_opacity() - ctx.opacity) < 0.01);

        scene->tool_controller->activate("number");
        view->smart_edit_controller->clear_selection();
        gesture(view, QPointF(300, 300), QPointF(300, 300), 1);
        const auto numbers = items_of<NumberItem>(scene);
        QCOMPARE(numbers.size(), 1);
        QCOMPARE(numbers.first()->number, 1);
        // Shift moves the next number.
        wheel(view, 120, Qt::ShiftModifier);
        wheel(view, 120, Qt::ShiftModifier);
        gesture(view, QPointF(350, 300), QPointF(350, 300), 1);
        int highest = 0;
        for (auto *number : items_of<NumberItem>(scene)) highest = std::max(highest, number->number);
        QCOMPARE(highest, 4);

        scene->tool_controller->activate("text");
        auto *text = write_text(scene, view, "size");
        QVERIFY(text);
        const double size = text->font_point_size();
        wheel(view, 120);
        QCOMPARE(text->font_point_size(), size + 2);
    }

    // With a tool's Select After Drawing switch off, what it draws stays unselected: the wheel sizes
    // the next number only, and the next click places one at once. The other tools still select.
    void aToolSwitchedOffLeavesWhatItDrewUnselected() {
        auto [scene, view] = canvas("number");
        gesture(view, QPointF(200, 200), QPointF(200, 200), 1);
        QVERIFY(dynamic_cast<NumberItem *>(view->smart_edit_controller->selected_item()));
        view->smart_edit_controller->clear_selection();

        config_->set_app_setting("auto_select_number", false);
        gesture(view, QPointF(300, 200), QPointF(300, 200), 1);
        QCOMPARE(items_of<NumberItem>(scene).size(), 2);
        QVERIFY(!view->smart_edit_controller->selected_item());
        QMap<NumberItem *, double> radii;
        for (auto *number : items_of<NumberItem>(scene)) radii[number] = number->radius;
        auto &ctx = scene->tool_controller->ctx;
        const double width = ctx.stroke_width;
        wheel(view, 120);
        QCOMPARE(ctx.stroke_width, width + 1);
        for (auto it = radii.begin(); it != radii.end(); ++it) QCOMPARE(it.key()->radius, it.value());
        gesture(view, QPointF(400, 200), QPointF(400, 200), 1);
        QCOMPARE(items_of<NumberItem>(scene).size(), 3);

        scene->tool_controller->activate("rect");
        gesture(view, QPointF(60, 260), QPointF(220, 360), 5);
        QVERIFY(dynamic_cast<RectItem *>(view->smart_edit_controller->selected_item()));
        view->smart_edit_controller->clear_selection();
        // Text has no switch: typing goes to the selected text.
        scene->tool_controller->activate("text");
        auto *text = write_text(scene, view, "typed");
        QVERIFY(text);
        QCOMPARE(view->smart_edit_controller->selected_item(), text);
    }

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

    // A click on another text while editing ends this edit and takes the other one in the same click.
    void clickingAnotherTextSwitchesTheEdit() {
        auto [scene, view] = canvas("text");
        auto *first = write_text(scene, view, "first");
        QVERIFY(first);
        view->end_text_edit(first);
        gesture(view, QPointF(300, 220), QPointF(300, 220), 1);
        TextItem *second = nullptr;
        for (auto *text : items_of<TextItem>(scene))
            if (text != first) second = text;
        QVERIFY(second && second->is_editing());
        second->setPlainText("second");
        QApplication::processEvents();
        const auto target = first->mapToScene(first->boundingRect().center());
        gesture(view, target, target, 1);
        QApplication::processEvents();
        QVERIFY(!second->is_editing());
        QCOMPARE(view->smart_edit_controller->selected_item(), static_cast<QGraphicsItem *>(first));
        // A click on empty canvas only ends the edit; it creates no new text.
        const int texts = items_of<TextItem>(scene).size();
        gesture(view, QPointF(450, 340), QPointF(450, 340), 1);
        QCOMPARE(items_of<TextItem>(scene).size(), texts);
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

    // A number's label is not the text tool's: the click that ends its edit goes no further,
    // so the number stays selected and no number is placed.
    void clickingAwayFromANumberLabelOnlyEndsItsEdit() {
        config_->set_text_click_starts_new(true);
        auto [scene, view] = canvas("number");
        auto *number = new NumberItem(1, QPointF(200, 200), 20.0, RED);
        scene->addItem(number);
        scene->undo_stack->push(new AddItemCommand(scene, ItemReference(number)));
        view->smart_edit_controller->select_item(number);
        const auto button = handle_point(view, *handle_of(*view->smart_edit_controller->layer_editor, HandleType::NUMBER_LABEL));
        send(view, QEvent::MouseButtonPress, button);
        send(view, QEvent::MouseButtonRelease, button, Qt::NoButton);
        QCOMPARE(view->get_active_text_item(), number->label());
        gesture(view, QPointF(60, 60), QPointF(60, 60), 1);
        QVERIFY(!view->is_text_editing());
        QCOMPARE(view->smart_edit_controller->selected_item(), static_cast<QGraphicsItem *>(number));
        QCOMPARE(items_of<NumberItem>(scene).size(), 1);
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

    // In rectangle mode the highlighter fills a translucent box; a tiny one is dropped.
    void theHighlighterDrawsBoxesInRectangleMode() {
        config_->update_settings("highlighter", {{"draw_mode", "rect"}});
        auto [scene, view] = canvas("highlighter");
        gesture(view, QPointF(40, 40), QPointF(140, 90));
        const auto boxes = [scene] {
            QList<RectItem *> found;
            for (auto *rect : items_of<RectItem>(scene))
                if (rect->is_highlighter_rect) found << rect;
            return found;
        };
        QCOMPARE(boxes().size(), 1);
        QCOMPARE(boxes().first()->rect(), QRectF(40, 40, 100, 50));
        QVERIFY(boxes().first()->brush().style() != Qt::NoBrush);
        gesture(view, QPointF(200, 200), QPointF(201, 201));
        QCOMPARE(boxes().size(), 1);
        scene->undo_stack->undo();
        QCOMPARE(boxes().size(), 0);
        config_->update_settings("highlighter", {{"draw_mode", "freehand"}});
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

    void theCopyAppearsOnTheFirstPixelOfTheDrag() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        const int items = scene->items().size();
        const QPointF on_border(60, 105);
        send(view, QEvent::MouseButtonPress, on_border, Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, on_border + QPointF(1, 0), Qt::LeftButton, Qt::AltModifier);
        QCOMPARE(scene->items().size(), items + 1);
        auto *copy = view->item_copy->copy();
        QVERIFY(copy && copy != rect);
        QCOMPARE(copy->pos(), rect->pos() + QPointF(1, 0));
        send(view, QEvent::MouseButtonRelease, on_border + QPointF(1, 0), Qt::NoButton, Qt::AltModifier);
        QCOMPARE(rect->pos(), QPointF(0, 0));
    }

    void aSelectedSourceHandsItsSelectionToTheCopy() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        auto *controller = view->smart_edit_controller.get();
        controller->select_item(rect);
        const auto corner_before = handle_of(*controller->layer_editor, HandleType::CORNER_BR)->position;
        send(view, QEvent::MouseButtonPress, QPointF(60, 105), Qt::LeftButton, Qt::AltModifier);
        QCOMPARE(controller->selected_item(), rect);
        send(view, QEvent::MouseMove, QPointF(110, 135), Qt::LeftButton, Qt::AltModifier);
        auto *copy = view->item_copy->copy();
        QVERIFY(copy && copy != rect);
        // From the copy's first move the handles are on it.
        QCOMPARE(controller->selected_item(), copy);
        QCOMPARE(controller->layer_editor->active_layer(), copy);
        send(view, QEvent::MouseMove, QPointF(160, 165), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseButtonRelease, QPointF(160, 165), Qt::NoButton, Qt::AltModifier);
        QCOMPARE(controller->selected_item(), copy);
        QCOMPARE(controller->layer_editor->active_layer(), copy);
        QVERIFY(!controller->layer_editor->is_moving_item());
        QCOMPARE(copy->pos(), QPointF(100, 60));
        QCOMPARE(rect->pos(), QPointF(0, 0));
        // The handles stand where the copy is.
        QCOMPARE(handle_of(*controller->layer_editor, HandleType::CORNER_BR)->position, corner_before + QPointF(100, 60));
    }

    void anUnselectedSourceLeavesTheSelectionAsItWas() {
        auto [scene, view] = canvas("rect");
        auto *selected = put_rect(scene);
        auto *other = new RectItem(QRectF(260, 220, 100, 60), QPen(RED, 4));
        scene->addItem(other);
        auto *controller = view->smart_edit_controller.get();
        controller->select_item(selected);
        send(view, QEvent::MouseButtonPress, QPointF(260, 250), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, QPointF(240, 230), Qt::LeftButton, Qt::AltModifier);
        QVERIFY(view->item_copy->copy());
        QCOMPARE(controller->selected_item(), selected);
        QCOMPARE(controller->layer_editor->active_layer(), selected);
        send(view, QEvent::MouseMove, QPointF(220, 210), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseButtonRelease, QPointF(220, 210), Qt::NoButton, Qt::AltModifier);
        QCOMPARE(items_of<RectItem>(scene).size(), 3);
        QCOMPARE(controller->selected_item(), selected);
        QCOMPARE(controller->layer_editor->active_layer(), selected);
        // With nothing selected, nothing gets selected.
        controller->clear_selection(true);
        gesture(view, QPointF(260, 250), QPointF(300, 300), 5, Qt::AltModifier);
        QCOMPARE(items_of<RectItem>(scene).size(), 4);
        QVERIFY(!controller->selected_item());
        QVERIFY(!controller->layer_editor->is_editing());
    }

    void theHoverAfterACopyFollowsTheUsualRules() {
        // Rectangles are the rect tool's: without Alt the copy under the mouse shows the move cursor.
        {
            auto [scene, view] = canvas("rect");
            auto *rect = put_rect(scene);
            send(view, QEvent::MouseButtonPress, QPointF(60, 105), Qt::LeftButton, Qt::AltModifier);
            send(view, QEvent::MouseMove, QPointF(110, 125), Qt::LeftButton, Qt::AltModifier);
            send(view, QEvent::MouseMove, QPointF(160, 145), Qt::LeftButton);
            send(view, QEvent::MouseButtonRelease, QPointF(160, 145), Qt::NoButton);
            auto *copy = view->smart_edit_controller->hovered_item.get();
            QVERIFY(copy && copy != rect);
            QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
            QVERIFY(is_dashed(*static_cast<RectItem *>(copy)->selection_frame_pen()));
        }
        // Still holding Alt, the copy shows the copy cursor.
        {
            auto [scene, view] = canvas("rect");
            auto *rect = put_rect(scene);
            gesture(view, QPointF(60, 105), QPointF(160, 145), 4, Qt::AltModifier);
            auto *copy = view->smart_edit_controller->hovered_item.get();
            QVERIFY(copy && copy != rect);
            QVERIFY(view->viewport()->cursor() == view->cursor_manager->copy_cursor());
        }
        // The pen does not pick rectangles: without Alt the pen's cursor comes back.
        {
            auto [scene, view] = canvas("pen");
            put_rect(scene);
            send(view, QEvent::MouseButtonPress, QPointF(60, 105), Qt::LeftButton, Qt::AltModifier);
            send(view, QEvent::MouseMove, QPointF(110, 125), Qt::LeftButton, Qt::AltModifier);
            send(view, QEvent::MouseMove, QPointF(160, 145), Qt::LeftButton);
            send(view, QEvent::MouseButtonRelease, QPointF(160, 145), Qt::NoButton);
            QVERIFY(!view->smart_edit_controller->hovered_item.get());
            QVERIFY(view->viewport()->cursor() == *view->cursor_manager->current_cursor);
        }
    }

    void copyingAnotherToolsItemKeepsTheTool() {
        auto [scene, view] = canvas("rect", true);
        auto *arrow = new ArrowItem(QPointF(40, 200), QPointF(240, 200), QPen(RED, 6));
        scene->addItem(arrow);
        gesture(view, QPointF(140, 200), QPointF(140, 260), 5, Qt::AltModifier);
        QCOMPARE(items_of<ArrowItem>(scene).size(), 2);
        QCOMPARE(scene->tool_controller->current_tool_id(), QString("rect"));
        // Ctrl with Alt copies too, without switching.
        gesture(view, QPointF(140, 200), QPointF(140, 320), 5, Qt::AltModifier | Qt::ControlModifier);
        QCOMPARE(items_of<ArrowItem>(scene).size(), 3);
        QCOMPARE(scene->tool_controller->current_tool_id(), QString("rect"));
    }

    void theSourceLosesItsHoverFrameOnceTheCopyLeaves() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        QApplication::processEvents();
        send(view, QEvent::MouseMove, QPointF(60, 105), Qt::NoButton, Qt::AltModifier);
        QVERIFY(rect->selection_frame_pen() && is_dashed(*rect->selection_frame_pen()));
        send(view, QEvent::MouseButtonPress, QPointF(60, 105), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, QPointF(120, 145), Qt::LeftButton, Qt::AltModifier);
        auto *copy = static_cast<RectItem *>(view->item_copy->copy());
        QVERIFY(copy);
        QVERIFY(!rect->selection_frame_pen());
        QVERIFY(!copy->selection_frame_pen());
        send(view, QEvent::MouseButtonRelease, QPointF(120, 145), Qt::NoButton, Qt::AltModifier);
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

    void altPressedOnceTheDragHasStartedStillMoves() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        send(view, QEvent::MouseButtonPress, QPointF(60, 105), Qt::LeftButton);
        send(view, QEvent::MouseMove, QPointF(80, 115), Qt::LeftButton);
        send(view, QEvent::MouseMove, QPointF(120, 135), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseButtonRelease, QPointF(120, 135), Qt::NoButton, Qt::AltModifier);
        QCOMPARE(items_of<RectItem>(scene).size(), 1);
        QCOMPARE(rect->pos(), QPointF(60, 30));
    }

    void releasingAltKeepsTheCopyGoing() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        send(view, QEvent::MouseButtonPress, QPointF(60, 105), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, QPointF(80, 115), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, QPointF(120, 135), Qt::LeftButton);
        send(view, QEvent::MouseMove, QPointF(160, 165), Qt::LeftButton);
        send(view, QEvent::MouseButtonRelease, QPointF(160, 165), Qt::NoButton);
        const auto rects = items_of<RectItem>(scene);
        QCOMPARE(rects.size(), 2);
        QCOMPARE(rect->pos(), QPointF(0, 0));
        auto *copy = rects.first() == rect ? rects.last() : rects.first();
        QCOMPARE(copy->pos(), QPointF(100, 60));
    }

    void textBeingEditedKeepsAlt() {
        auto [scene, view] = canvas("text");
        auto *text = write_text(scene, view);
        QVERIFY(text && view->is_text_editing());
        auto *rect = new RectItem(QRectF(300, 250, 100, 60), QPen(RED, 4));
        scene->addItem(rect);
        // On the text being edited: no copy, still editing.
        const auto inside = text->mapToScene(text->boundingRect().center());
        gesture(view, inside, inside + QPointF(40, 40), 5, Qt::AltModifier);
        QCOMPARE(items_of<TextItem>(scene).size(), 1);
        QVERIFY(view->is_text_editing());
        // Elsewhere the press ends the editing, as any press does, and copies nothing.
        gesture(view, QPointF(300, 280), QPointF(340, 330), 5, Qt::AltModifier);
        QCOMPARE(items_of<RectItem>(scene).size(), 1);
        QCOMPARE(items_of<TextItem>(scene).size(), 1);
        QVERIFY(!view->is_text_editing());
        // On another text, the press moves the editing over to it and copies nothing either.
        auto [scene2, view2] = canvas("text");
        QVERIFY(write_text(scene2, view2) && view2->is_text_editing());
        auto *other = new_text("other", QPointF(300, 250));
        scene2->addItem(other);
        const auto on_other = other->mapToScene(other->boundingRect().center());
        gesture(view2, on_other, on_other + QPointF(40, 40), 5, Qt::AltModifier);
        QCOMPARE(items_of<TextItem>(scene2).size(), 2);
    }

    void altOnAHandleCopiesTheItem() {
        auto [scene, view] = canvas("rect");
        auto *rect = put_rect(scene);
        auto *controller = view->smart_edit_controller.get();
        controller->select_item(rect);
        auto *editor = controller->layer_editor.get();
        // The outer edge of the rotate handle's reach, where a press reaches no annotation.
        const auto rotate = handle_of(*editor, HandleType::ROTATE);
        QVERIFY(rotate);
        const auto at = handle_point(view, *rotate) - QPointF(12, 12);
        QCOMPARE(editor->hit_test(at)->handle_type, HandleType::ROTATE);
        QVERIFY(scene->items(at).size() == 0 || !rect->contains(rect->mapFromScene(at)));
        gesture(view, at, at + QPointF(60, 40), 5, Qt::AltModifier);
        const auto rects = items_of<RectItem>(scene);
        QCOMPARE(rects.size(), 2);
        QCOMPARE(rect->rect(), QRectF(60, 60, 140, 90));
        QCOMPARE(rect->pos(), QPointF(0, 0));
        auto *copy = rects.first() == rect ? rects.last() : rects.first();
        QCOMPARE(copy->rect(), QRectF(60, 60, 140, 90));
        QCOMPARE(copy->pos(), QPointF(60, 40));
        QCOMPARE(controller->selected_item(), copy);
    }

    void altOverWhatIsNoAnnotationCopiesNothing() {
        auto [scene, view] = canvas();
        auto *watermark = new WatermarkItem("w", WatermarkStyle{});
        scene->addItem(watermark);
        const auto on_watermark = watermark->sceneBoundingRect().center();
        const int items = scene->items().size();
        gesture(view, on_watermark, on_watermark + QPointF(40, 40), 5, Qt::AltModifier);
        gesture(view, QPointF(20, 20), QPointF(60, 60), 5, Qt::AltModifier);
        QCOMPARE(scene->items().size(), items);
        QCOMPARE(items_of<WatermarkItem>(scene).size(), 1);
    }

    // Pen and mosaic strokes are drawn again, not copied: Alt over one copies what lies under it, or nothing.
    void altLeavesPenAndMosaicStrokes() {
        auto [scene, view] = canvas();
        const QImage background = scene->background->image();
        const QImage reduced = background.scaled(background.width() / 8, background.height() / 8);
        QPainterPath zigzag(QPointF(0, 0));
        zigzag.lineTo(40, 10);
        zigzag.lineTo(80, 0);
        auto *pen = new StrokeItem(zigzag, QPen(RED, 6), false);
        auto *mosaic = new MosaicItem(zigzag, 20, 8, reduced, scene->sceneRect());
        auto *highlighter = new StrokeItem(zigzag, QPen(Qt::yellow, 14), true);
        QGraphicsItem *strokes[] = {pen, mosaic, highlighter};
        for (int i = 0; i < 3; ++i) {
            scene->addItem(strokes[i]);
            strokes[i]->setPos(300, 60 + 100 * i);
        }
        QApplication::processEvents();
        const auto &copy_cursor = view->cursor_manager->copy_cursor();
        const int steps = scene->undo_stack->count();
        // On the zigzag, in each stroke's own coordinates.
        const QPointF grab(20, 5);
        for (auto *stroke : {static_cast<QGraphicsItem *>(pen), static_cast<QGraphicsItem *>(mosaic)}) {
            const auto at = stroke->mapToScene(grab);
            send(view, QEvent::MouseMove, at, Qt::NoButton, Qt::AltModifier);
            QVERIFY(view->viewport()->cursor() != copy_cursor);
            gesture(view, at, at + QPointF(60, 40), 5, Qt::AltModifier);
            QCOMPARE(stroke->pos(), QPointF(300, stroke == pen ? 60 : 160));
        }
        QCOMPARE(items_of<StrokeItem>(scene).size(), 2);
        QCOMPARE(items_of<MosaicItem>(scene).size(), 1);
        QCOMPARE(scene->undo_stack->count(), steps);
        // A highlighter stroke is copied.
        const auto on_highlighter = highlighter->mapToScene(grab);
        send(view, QEvent::MouseMove, on_highlighter, Qt::NoButton, Qt::AltModifier);
        QVERIFY(view->viewport()->cursor() == copy_cursor);
        gesture(view, on_highlighter, on_highlighter + QPointF(60, 40), 5, Qt::AltModifier);
        QCOMPARE(items_of<StrokeItem>(scene).size(), 3);
        // A pen stroke across a rectangle's border leaves the rectangle to be copied.
        auto *rect = put_rect(scene);
        QPainterPath line(QPointF(40, 105));
        line.lineTo(80, 105);
        auto *across = new StrokeItem(line, QPen(RED, 8), false);
        across->setZValue(rect->zValue() + 1);
        scene->addItem(across);
        QVERIFY(scene->items(QPointF(60, 105)).indexOf(across) < scene->items(QPointF(60, 105)).indexOf(rect));
        gesture(view, QPointF(60, 105), QPointF(100, 145), 5, Qt::AltModifier);
        QCOMPARE(items_of<RectItem>(scene).size(), 2);
        QCOMPARE(items_of<StrokeItem>(scene).size(), 4);
        QCOMPARE(rect->pos(), QPointF());
    }

    // A source raised above its layer still has its copy above it.
    void aCopyNeverGoesUnderItsSource() {
        auto [scene, view] = canvas();
        auto *rect = put_rect(scene);
        rect->setZValue(30.5);
        gesture(view, QPointF(60, 105), QPointF(80, 125), 5, Qt::AltModifier);
        const auto rects = items_of<RectItem>(scene);
        QCOMPARE(rects.size(), 2);
        auto *copy = rects.first() == rect ? rects.last() : rects.first();
        QCOMPARE(copy->zValue(), rect->zValue());
        const auto stack = scene->items(Qt::DescendingOrder);
        QVERIFY(stack.indexOf(copy) < stack.indexOf(rect));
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

    // Dropped after a pause mid-drag, the copy rebuilds at once instead of waiting out the edit delay.
    void aSmartEraseCopyRebuildsAsSoonAsItIsDropped() {
        auto [scene, view] = canvas();
        const QImage background = scene->background->image();
        QPainterPath box;
        box.addRect(QRectF(0, 0, 70, 50));
        auto *source = new MosaicItem(box, 20, 8, background.scaled(background.size() / 8), scene->sceneRect(), true, MosaicKind::SmartErase);
        scene->addItem(source);
        source->setPos(70, 60);
        send(view, QEvent::MouseButtonPress, QPointF(105, 85), Qt::LeftButton, Qt::AltModifier);
        send(view, QEvent::MouseMove, QPointF(165, 125), Qt::LeftButton, Qt::AltModifier);
        auto *copy = dynamic_cast<MosaicItem *>(view->item_copy->copy());
        QVERIFY(copy);
        QTRY_VERIFY(copy->smart_erase_fill()->ready());
        send(view, QEvent::MouseMove, QPointF(205, 145), Qt::LeftButton, Qt::AltModifier);
        QVERIFY(!copy->smart_erase_fill()->ready() && !copy->smart_erase_fill()->running());
        send(view, QEvent::MouseButtonRelease, QPointF(205, 145), Qt::NoButton, Qt::AltModifier);
        QVERIFY(copy->smart_erase_fill()->running() || copy->smart_erase_fill()->ready());
    }

    void altShowsTheCopyCursorOverAnnotationsOnly() {
        auto [scene, view] = canvas("pen");
        put_rect(scene);
        QApplication::processEvents();
        const auto &copy_cursor = view->cursor_manager->copy_cursor();
        const QPointF on_border(60, 105);
        send(view, QEvent::MouseMove, on_border, Qt::NoButton, Qt::AltModifier);
        QVERIFY(view->viewport()->cursor() == copy_cursor);
        send(view, QEvent::MouseMove, QPointF(300, 300), Qt::NoButton, Qt::AltModifier);
        QVERIFY(view->viewport()->cursor() == *view->cursor_manager->current_cursor);
        send(view, QEvent::MouseMove, on_border, Qt::NoButton);
        QVERIFY(view->viewport()->cursor() == *view->cursor_manager->current_cursor);
        // Over a number's label too: the label belongs to the number.
        auto *number = put_number(scene, 1, QPointF(300, 200));
        number->set_label("label");
        const auto on_label = number->label()->mapToScene(number->label()->boundingRect().center());
        send(view, QEvent::MouseMove, on_label, Qt::NoButton, Qt::AltModifier);
        QVERIFY(view->viewport()->cursor() == copy_cursor);
        QCOMPARE(view->smart_edit_controller->hovered_item.get(), number);
        // The label shows it too, so moving over it never flashes the move cursor.
        CursorLog log(view->viewport());
        for (int i = 1; i <= 3; ++i) send(view, QEvent::MouseMove, on_label + QPointF(i, 0), Qt::NoButton, Qt::AltModifier);
        QVERIFY(view->viewport()->cursor() == copy_cursor);
        QVERIFY2(!log.shapes.contains(Qt::SizeAllCursor), qPrintable(log.describe()));
        // Pressing there copies the number, label and all.
        gesture(view, on_label, on_label + QPointF(0, 60), 5, Qt::AltModifier);
        QCOMPARE(items_of<NumberItem>(scene).size(), 2);
    }

    void altWithTheMouseAtRestSwitchesTheCursor() {
        auto [scene, view] = canvas("pen");
        put_rect(scene);
        QApplication::processEvents();
        const QPointF on_border(60, 105);
        QCursor::setPos(view->viewport()->mapToGlobal(view->mapFromScene(on_border)));
        send(view, QEvent::MouseMove, on_border, Qt::NoButton);
        const auto tool_cursor = view->viewport()->cursor();
        QVERIFY(tool_cursor == *view->cursor_manager->current_cursor);
        alt_key(view, QEvent::KeyPress);
        QVERIFY(view->viewport()->cursor() == view->cursor_manager->copy_cursor());
        alt_key(view, QEvent::KeyRelease);
        QVERIFY(view->viewport()->cursor() == tool_cursor);
    }

    void altShowsTheHoverFrameOnItemsTheToolDoesNotPick() {
        auto [scene, view] = canvas("pen");
        auto *rect = put_rect(scene);
        QApplication::processEvents();
        const QPointF on_border(60, 105);
        send(view, QEvent::MouseMove, on_border, Qt::NoButton);
        QVERIFY(!rect->selection_frame_pen());
        send(view, QEvent::MouseMove, on_border + QPointF(1, 0), Qt::NoButton, Qt::AltModifier);
        QVERIFY(rect->selection_frame_pen() && is_dashed(*rect->selection_frame_pen()));
        send(view, QEvent::MouseMove, on_border, Qt::NoButton);
        QVERIFY(!rect->selection_frame_pen());
    }

    // Without a tool the selection takes the hover; with Alt over an annotation it stands aside, so the
    // cursor goes straight to the copy cursor.
    void altOverAnAnnotationOutranksTheSelectionCursor() {
        auto [scene, view] = canvas();
        auto *rect = put_rect(scene);
        QApplication::processEvents();
        const QPointF on_border(60, 105);
        send(view, QEvent::MouseMove, on_border, Qt::NoButton);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
        send(view, QEvent::MouseMove, on_border + QPointF(1, 0), Qt::NoButton, Qt::AltModifier);
        QVERIFY(view->viewport()->cursor() == view->cursor_manager->copy_cursor());
        QVERIFY(rect->selection_frame_pen() && is_dashed(*rect->selection_frame_pen()));
        // Moving on, the selection's move cursor never comes back between the copy cursors.
        CursorLog log(view->viewport());
        for (int i = 2; i <= 4; ++i) send(view, QEvent::MouseMove, on_border + QPointF(i, 0), Qt::NoButton, Qt::AltModifier);
        QVERIFY(view->viewport()->cursor() == view->cursor_manager->copy_cursor());
        QVERIFY2(!log.shapes.contains(Qt::SizeAllCursor), qPrintable(log.describe()));
    }

    // Two black arrows with white borders, the front one down and to the right; the hot spot is its tip.
    void theCopyCursorIsTwoArrowsPointingAtTheFrontTip() {
        auto [scene, view] = canvas();
        const auto cursor = view->cursor_manager->copy_cursor();
        QCOMPARE(cursor.shape(), Qt::BitmapCursor);
        const auto pixmap = cursor.pixmap();
        QCOMPARE(pixmap.deviceIndependentSize(), QSizeF(32, 32));
        QCOMPARE(cursor.hotSpot(), QPoint(1, 1));
        const auto image = pixmap.toImage();
        const auto black = [&image](int x, int y) { const auto c = image.pixelColor(x, y); return c.alpha() > 200 && c.lightness() < 60; };
        const auto white = [&image](int x, int y) { const auto c = image.pixelColor(x, y); return c.alpha() > 200 && c.lightness() > 200; };
        // A black arrow from the hot spot, and a white one behind it showing to its right.
        QVERIFY(black(3, 9));
        QVERIFY(black(2, 14));
        QVERIFY(white(14, 12));
        QVERIFY(white(13, 10));
        QVERIFY(!white(3, 9));
        // Nothing beyond the arrows.
        QCOMPARE(image.pixelColor(28, 4).alpha(), 0);
        QCOMPARE(image.pixelColor(4, 30).alpha(), 0);
        QCOMPARE(image.pixelColor(30, 30).alpha(), 0);
        // Drawn once and reused.
        QCOMPARE(view->cursor_manager->copy_cursor().pixmap().cacheKey(), pixmap.cacheKey());
    }

    // ---- Ctrl shows the arrow off what it would pick ----

    void ctrlShowsTheArrowOffWhatItWouldPick() {
        auto [scene, view] = canvas("pen", true);
        auto *arrow = new ArrowItem(QPointF(40, 200), QPointF(240, 200), QPen(RED, 6));
        scene->addItem(arrow);
        QApplication::processEvents();
        const auto &tool_cursor = *view->cursor_manager->current_cursor;
        send(view, QEvent::MouseMove, QPointF(300, 300), Qt::NoButton);
        QVERIFY(view->viewport()->cursor() == tool_cursor);
        send(view, QEvent::MouseMove, QPointF(302, 300), Qt::NoButton, Qt::ControlModifier);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::ArrowCursor);
        send(view, QEvent::MouseMove, QPointF(140, 200), Qt::NoButton, Qt::ControlModifier);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::SizeAllCursor);
        send(view, QEvent::MouseMove, QPointF(300, 300), Qt::NoButton, Qt::ControlModifier);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::ArrowCursor);
        send(view, QEvent::MouseMove, QPointF(302, 300), Qt::NoButton);
        QVERIFY(view->viewport()->cursor() == tool_cursor);
    }

    void releasingCtrlAtRestBringsBackTheToolCursor() {
        auto [scene, view] = canvas("rect", true);
        QApplication::processEvents();
        const QPointF blank(300, 300);
        QCursor::setPos(view->viewport()->mapToGlobal(view->mapFromScene(blank)));
        send(view, QEvent::MouseMove, blank, Qt::NoButton);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::CrossCursor);
        const auto key = [view](QEvent::Type type, Qt::KeyboardModifiers modifiers) {
            QKeyEvent event(type, Qt::Key_Control, modifiers);
            QApplication::sendEvent(view, &event);
        };
        key(QEvent::KeyPress, Qt::ControlModifier);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::ArrowCursor);
        key(QEvent::KeyRelease, Qt::NoModifier);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::CrossCursor);
    }

    void ctrlKeepsTheToolCursorWithoutCrossToolSelection() {
        auto [scene, view] = canvas("pen", false);
        QApplication::processEvents();
        send(view, QEvent::MouseMove, QPointF(300, 300), Qt::NoButton, Qt::ControlModifier);
        QVERIFY(view->viewport()->cursor() == *view->cursor_manager->current_cursor);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::BitmapCursor);
    }
};

QTEST_MAIN(CanvasViewTests)
#include "test_canvas_view.moc"
