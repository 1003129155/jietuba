#include "canvas/handle_editor.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/background_item.h"
#include <QElapsedTimer>
#include <QThread>
#include <atomic>
#include <memory>
#include "canvas/items/drawing_items.h"
#include "canvas/items/line_item.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/smart_erase_fill.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/text_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/scene.h"
#include "canvas/selection_model.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "canvas/view.h"
#include "collage/collage_canvas.h"
#include "collage/collage_effects.h"
#include "collage/collage_async.h"
#include "collage/collage_export.h"
#include "collage_compose_helper.h"
#include "settings/tool_settings.h"
#include "tools/controller.h"
#include "tools/mosaic.h"
#include "tools/watermark.h"
#include <QApplication>
#include <QDir>
#include <QFontDatabase>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace jietuba;
using namespace jietuba::collage;

namespace {
QImage solid(int w, int h, const QColor &color) {
    QImage image(w, h, QImage::Format_ARGB32_Premultiplied);
    image.fill(color);
    return image;
}

// 纵向两张 200×150 的图：a 在 y 0–150，b 在 150–300。
struct Fixture {
    std::unique_ptr<CollageDocument> doc = std::make_unique<CollageDocument>();
    QList<quint64> ids;
    std::unique_ptr<CollageCanvas> canvas;
    std::unique_ptr<CanvasView> view;

    explicit Fixture(Mode mode = Mode::Vertical, const QImage &a = solid(200, 150, Qt::white), const QImage &b = solid(200, 150, Qt::blue)) {
        doc->set_mode(mode);
        doc->set_gap(0);
        ids = doc->add_images({{"a", a}, {"b", b}});
        doc->clear_history();
        canvas = std::make_unique<CollageCanvas>(doc.get());
        view = std::make_unique<CanvasView>(canvas->scene());
        canvas->bind_view(view.get());
        view->resize(400, 400);
        view->show();
        // 场景没激活时文字拿不到焦点。
        QEvent activate(QEvent::WindowActivate);
        QApplication::sendEvent(view->viewport(), &activate);
        tool("rect");
    }
    ~Fixture() {
        if (view) view->cleanup();
        view.reset();
        canvas.reset();
    }
    CanvasScene *scene() const { return canvas->scene(); }
    void tool(const QString &id) const { scene()->activate_tool(id); }
    void drag(const QPointF &from, const QPointF &to) const {
        auto &tools = *scene()->tool_controller;
        if (!tools.on_press(from, Qt::LeftButton)) return;
        tools.on_move((from + to) / 2);
        tools.on_move(to);
        tools.on_release(to);
        view->smart_edit_controller->clear_selection(true);
    }
    // 画布坐标里的样子，带图片。
    QImage render() const {
        QImage image(200, 300, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setTransform(doc->layout().scene_to_canvas);
        const QRectF area = scene()->scene_rect;
        scene()->render(&painter, area, area);
        return image;
    }
    template<class T> T *only(quint64 layer) const {
        T *found = nullptr;
        for (auto *item : canvas->items_in(layer))
            if (auto *typed = dynamic_cast<T *>(item)) found = typed;
        return found;
    }
};

struct Rendered {
    QImage image;
    ComposeError error = ComposeError::None;
    int calls = 0;
};
Rendered rendered(const Snapshot &snapshot, std::shared_ptr<std::atomic<bool>> cancel = {}) {
    Rendered result;
    QObject guard;
    render_collage(&guard, snapshot, cancel, [&result](const QImage &image, ComposeError error) {
        result.image = image;
        result.error = error;
        ++result.calls;
    });
    if (!QTest::qWaitFor([&result] { return result.calls > 0; }, 20000)) qWarning("export did not finish");
    QApplication::processEvents();
    return result;
}

QImage same_format(const QImage &image) { return image.convertToFormat(QImage::Format_ARGB32_Premultiplied); }

void send(CanvasView *view, QEvent::Type type, const QPointF &scene_pos, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    const QPointF pos = view->mapFromScene(scene_pos);
    QMouseEvent event(type, pos, QPointF(view->viewport()->mapToGlobal(pos.toPoint())), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, modifiers);
    QApplication::sendEvent(view->viewport(), &event);
    QApplication::processEvents();
}

void mouse_drag(CanvasView *view, const QPointF &from, const QPointF &to, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    send(view, QEvent::MouseButtonPress, from, Qt::LeftButton, modifiers);
    for (int i = 1; i <= 5; ++i) send(view, QEvent::MouseMove, from + (to - from) * i / 5.0, Qt::LeftButton, modifiers);
    send(view, QEvent::MouseButtonRelease, to, Qt::NoButton, modifiers);
}
}

class CollageCanvasTests : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        auto *settings = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        get_tool_settings_manager(settings);
        QVERIFY(QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/arial.ttf")) >= 0);
    }

    void theFirstStrokeBringsItsLayerInOneUndoStep() {
        Fixture f;
        f.canvas->layer_name = [] { return QString("ink"); };
        f.drag({20, 20}, {90, 80});
        QCOMPARE(f.doc->state().layers.size(), 3);
        const auto layer = f.canvas->active_layer();
        QVERIFY(layer);
        QCOMPARE(f.doc->state().layer_index(layer), 0);
        QCOMPARE(f.doc->state().layers[0].name, QString("ink"));
        QCOMPARE(f.canvas->items_in(layer).size(), 1);
        QCOMPARE(f.doc->history_size(), 1);
        const auto drawn = f.render();
        // 第二笔落在同一层。
        f.drag({30, 170}, {90, 220});
        QCOMPARE(f.doc->state().layers.size(), 3);
        QCOMPARE(f.canvas->items_in(layer).size(), 2);
        QVERIFY(f.doc->undo());
        QCOMPARE(f.render(), drawn);
        QVERIFY(f.doc->undo());
        QCOMPARE(f.doc->state().layers.size(), 2);
        QCOMPARE(f.canvas->items_in(layer).size(), 0);
        QCOMPARE(f.canvas->active_layer(), quint64(0));
        QVERIFY(!f.doc->can_undo());
        QVERIFY(f.doc->redo());
        QCOMPARE(f.canvas->active_layer(), layer);
        QCOMPARE(f.render(), drawn);
    }

    void aStrokeThatIsNotKeptLeavesNoLayer() {
        Fixture f;
        // 没拖动的矩形、没打字的文字都不留下。
        f.drag({20, 20}, {20, 20});
        f.tool("text");
        QVERIFY(f.scene()->tool_controller->on_press({30, 30}, Qt::LeftButton));
        QVERIFY(f.scene()->focusItem());
        QVERIFY(f.scene()->focusItem()->isVisible());
        f.scene()->setFocusItem(nullptr);
        QCOMPARE(f.doc->state().layers.size(), 2);
        QCOMPARE(f.doc->history_size(), 0);
        f.tool("rect");
        f.drag({20, 20}, {90, 80});
        QCOMPARE(f.doc->state().layers.size(), 3);
        QCOMPARE(f.canvas->items_in(f.canvas->active_layer()).size(), 1);
    }

    void numbersAndTypedTextAlsoBringTheirLayer_data() {
        QTest::addColumn<QString>("tool");
        for (const char *tool : {"number", "text", "pen", "arrow", "ellipse", "highlighter", "mosaic", "spotlight"}) QTest::newRow(tool) << QString(tool);
    }
    void numbersAndTypedTextAlsoBringTheirLayer() {
        QFETCH(QString, tool);
        Fixture f;
        // 马赛克从背景取色。
        f.scene()->background->update_image(solid(200, 300, Qt::red));
        f.tool(tool);
        if (tool == "text") {
            QVERIFY(f.scene()->tool_controller->on_press({30, 30}, Qt::LeftButton));
            auto *text = dynamic_cast<TextItem *>(f.scene()->focusItem());
            QVERIFY(text);
            text->setPlainText("note");
            f.scene()->setFocusItem(nullptr);
        } else {
            f.drag({20, 20}, {90, 80});
        }
        QCOMPARE(f.doc->state().layers.size(), 3);
        QCOMPARE(f.canvas->items_in(f.canvas->active_layer()).size(), 1);
        QCOMPARE(f.doc->history_size(), 1);
        QVERIFY(f.doc->undo());
        QCOMPARE(f.doc->state().layers.size(), 2);
        QCOMPARE(f.canvas->items_in(f.canvas->active_layer()).size(), 0);
    }

    // 选中图片再画：新图层在这张图上面、别的图下面；被图盖住的部分看不到也点不到。
    void aLayerSitsBetweenImagesInSightAndUnderTheMouse() {
        Fixture f(Mode::Free);
        f.doc->set_free_rects({{f.ids[0], QRect(100, 0, 100, 100)}, {f.ids[1], QRect(0, 0, 200, 300)}});
        f.canvas->set_active_layer(f.ids[1]);
        f.scene()->update_style(QColor(Qt::red), 10.0);
        f.drag({20, 20}, {180, 80});
        const auto layer = f.canvas->active_layer();
        QCOMPARE(f.doc->state().layer_index(layer), 1);
        auto image = f.render();
        QCOMPARE(image.pixelColor(20, 50), QColor(Qt::red));
        QCOMPARE(image.pixelColor(180, 50), QColor(Qt::white));
        auto *controller = f.view->smart_edit_controller.get();
        QVERIFY(!controller->handle_press({}, {180, 50}, Qt::LeftButton, Qt::NoModifier));
        QVERIFY(controller->handle_press({}, {20, 50}, Qt::LeftButton, Qt::NoModifier));
        QCOMPARE(controller->selected_item(), f.canvas->items_in(layer).first());
        controller->handle_release({}, {20, 50}, Qt::LeftButton);
        // 图层提到最上面就露出来，也能点中。
        QVERIFY(f.doc->bring_to_front({layer}));
        controller->clear_selection(true);
        QCOMPARE(f.render().pixelColor(180, 50), QColor(Qt::red));
        QVERIFY(controller->handle_press({}, {180, 50}, Qt::LeftButton, Qt::NoModifier));
        controller->handle_release({}, {180, 50}, Qt::LeftButton);
    }

    void aLockedOrHiddenLayerIsLeftAlone() {
        Fixture f;
        f.drag({20, 20}, {90, 80});
        const auto layer = f.canvas->active_layer();
        auto *rect = f.only<RectItem>(layer);
        auto *controller = f.view->smart_edit_controller.get();
        QSignalSpy refused(f.canvas.get(), &CollageCanvas::stroke_refused);
        controller->select_item(rect);
        QVERIFY(f.doc->set_layers_locked({layer}, true));
        QVERIFY(!controller->selected_item());
        QVERIFY(rect->isVisible());
        f.drag({30, 170}, {90, 220});
        QCOMPARE(refused.size(), 1);
        QCOMPARE(f.canvas->items_in(layer).size(), 1);
        QVERIFY(!controller->handle_press({}, {20, 50}, Qt::LeftButton, Qt::NoModifier));
        QVERIFY(!f.canvas->begin_transform({layer}));
        QVERIFY(!f.canvas->remove_layers({layer}));
        f.tool("eraser");
        f.drag({10, 50}, {30, 50});
        QVERIFY(rect->scene());
        QVERIFY(f.doc->set_layers_locked({layer}, false));
        QVERIFY(f.doc->set_layers_visible({layer}, false));
        QVERIFY(!rect->isVisible());
        f.tool("rect");
        f.drag({30, 170}, {90, 220});
        QCOMPARE(refused.size(), 3);
        QVERIFY(f.doc->undo());
        QVERIFY(rect->isVisible());
    }

    // 锁定的标注压在上面时，鼠标拖动的是它下面那个能改的。
    void aDragGoesPastALockedAnnotationToTheOneBelow() {
        Fixture f;
        f.drag({20, 20}, {90, 80});
        auto *below = f.only<RectItem>(f.canvas->active_layer());
        const auto top = f.canvas->add_layer();
        f.drag({20, 20}, {90, 80});
        auto *above = f.only<RectItem>(top);
        QVERIFY(above && above != below);
        QVERIFY(f.doc->set_layers_locked({top}, true));
        mouse_drag(f.view.get(), {20, 50}, {50, 60});
        QCOMPARE(above->pos(), QPointF());
        QCOMPARE(below->pos(), QPointF(30, 10));
        // 选中它，当前图层跟着换过去。
        QCOMPARE(f.canvas->active_layer(), item_layer(below));
    }

    void theEraserTakesOnlyTheActiveLayer() {
        Fixture f;
        f.drag({20, 20}, {90, 80});
        const auto first = f.canvas->active_layer();
        const auto second = f.canvas->add_layer();
        f.drag({20, 20}, {90, 80});
        f.tool("eraser");
        f.drag({10, 50}, {30, 50});
        QCOMPARE(f.canvas->items_in(first).size(), 1);
        QCOMPARE(f.canvas->items_in(second).size(), 0);
        // 只剩空图层时不再往下擦。
        f.drag({10, 50}, {30, 50});
        QCOMPARE(f.canvas->items_in(first).size(), 1);
        QVERIFY(f.doc->undo());
        QCOMPARE(f.canvas->items_in(second).size(), 1);
        QCOMPARE(item_layer(f.canvas->items_in(second).first()), second);
    }

    void anAltDragCopiesIntoTheSourceLayer() {
        Fixture f;
        f.drag({20, 20}, {90, 80});
        const auto first = f.canvas->active_layer();
        const auto second = f.canvas->add_layer();
        mouse_drag(f.view.get(), {20, 50}, {70, 100}, Qt::AltModifier);
        QCOMPARE(f.canvas->items_in(first).size(), 2);
        QCOMPARE(f.canvas->items_in(second).size(), 0);
        for (auto *item : f.canvas->items_in(first)) QCOMPARE(item_local_z(item), 20.0);
        QVERIFY(f.doc->bring_to_front({first}));
        for (auto *item : f.canvas->items_in(first)) QVERIFY(item->zValue() > f.doc->state().layer_z(second, 98));
    }

    // 绕 (100, 100) 缩到一半：每个点都按同一个变换走，转过、带标签的也一样。
    void scalingALayerMovesEveryPointOfEveryItem() {
        Fixture f;
        f.tool("arrow");
        f.drag({20, 20}, {120, 60});
        const auto layer = f.canvas->active_layer();
        f.tool("rect");
        f.drag({40, 100}, {100, 140});
        f.tool("number");
        f.drag({150, 200}, {150, 200});
        auto *arrow = f.only<ArrowItem>(layer);
        auto *rect = f.only<RectItem>(layer);
        auto *number = f.only<NumberItem>(layer);
        QVERIFY(arrow && rect && number);
        rect->setTransformOriginPoint(rect->rect().center());
        rect->setRotation(30);
        number->set_label("label");
        const QList<QGraphicsItem *> items{arrow, rect, number, number->label()};
        const auto points = [&items] {
            QList<QPolygonF> all;
            for (auto *item : items) all << item->mapToScene(item->boundingRect());
            return all;
        };
        const auto before = points();
        const auto before_bounds = f.canvas->layer_bounds(layer);
        const auto before_image = f.render();
        const int steps = f.doc->history_size();
        QTransform half;
        half.translate(100, 100);
        half.scale(.5, .5);
        half.translate(-100, -100);
        QVERIFY(f.canvas->begin_transform({layer}));
        f.canvas->update_transform(QTransform::fromScale(3, 3));
        f.canvas->update_transform(half);
        f.canvas->end_transform();
        const auto check = [&](const QList<QPolygonF> &actual) {
            for (int i = 0; i < actual.size(); ++i)
                for (int k = 0; k < actual[i].size(); ++k)
                    if (QLineF(actual[i][k], half.map(before[i][k])).length() > 1e-6) return false;
            return true;
        };
        QVERIFY(check(points()));
        QVERIFY(QLineF(f.canvas->layer_bounds(layer).topLeft(), half.map(before_bounds.topLeft())).length() < 1e-6);
        QCOMPARE(f.doc->history_size(), steps + 1);
        const auto scaled_image = f.render();
        // 缩放后单个对象照样能改：拖箭头末端。
        LayerEditor editor;
        QVERIFY(editor.start_edit(arrow));
        const auto tip = arrow->mapToScene(arrow->end_pos);
        QCOMPARE(tip, half.map(QPointF(120, 60)));
        const auto handle = editor.hit_test(tip);
        QVERIFY(handle && handle->handle_type == HandleType::ARROW_END);
        editor.start_drag(*handle, handle->position);
        editor.drag_to({150, 90});
        editor.end_drag(f.doc->history());
        QVERIFY(QLineF(arrow->mapToScene(arrow->end_pos), QPointF(150, 90)).length() < 1e-6);
        editor.stop_edit();
        QVERIFY(f.doc->undo());
        QCOMPARE(f.render(), scaled_image);
        QVERIFY(f.doc->undo());
        QCOMPARE(points(), before);
        QCOMPARE(f.render(), before_image);
        QVERIFY(f.doc->redo());
        QCOMPARE(f.render(), scaled_image);
    }

    void aCancelledOrEmptyTransformRecordsNothing() {
        Fixture f;
        f.drag({20, 20}, {90, 80});
        const auto layer = f.canvas->active_layer();
        const auto before = f.render();
        QVERIFY(f.canvas->begin_transform({layer}));
        f.canvas->update_transform(QTransform::fromTranslate(30, 0));
        QVERIFY(f.render() != before);
        // 压扁成一条线的变换退不回来，不采用。
        f.canvas->update_transform(QTransform::fromScale(0, 1));
        f.canvas->end_transform(true);
        QCOMPARE(f.render(), before);
        QVERIFY(f.canvas->begin_transform({layer}));
        f.canvas->end_transform();
        QCOMPARE(f.doc->history_size(), 1);
        QVERIFY(!f.canvas->begin_transform({f.ids[0]}));
        QVERIFY(!f.canvas->begin_transform({f.canvas->add_layer()}));
    }

    void aWatermarkStaysOnTheCanvasWhenItsLayerMoves() {
        Fixture f;
        f.drag({20, 20}, {90, 80});
        const auto layer = f.canvas->active_layer();
        f.scene()->tool_settings_manager->set_screenshot_watermark_text("mark");
        auto *mark = WatermarkTool::add(f.scene());
        QCOMPARE(item_layer(mark), layer);
        QVERIFY(f.canvas->begin_transform({layer}));
        f.canvas->update_transform(QTransform::fromTranslate(30, 10));
        f.canvas->end_transform();
        QCOMPARE(mark->pos(), QPointF());
        QCOMPARE(f.only<RectItem>(layer)->pos(), QPointF(30, 10));
    }

    void removingALayerTakesItsItemsAndUndoBringsThemBack() {
        Fixture f;
        f.tool("number");
        f.drag({50, 50}, {50, 50});
        const auto first = f.canvas->active_layer();
        const auto second = f.canvas->add_layer();
        f.drag({50, 200}, {50, 200});
        QCOMPARE(NumberSequence::count_numbers(f.scene()), 2);
        const auto before = f.render();
        const int steps = f.doc->history_size();
        QVERIFY(f.canvas->remove_layers({second}));
        QCOMPARE(f.doc->history_size(), steps + 1);
        QCOMPARE(f.doc->state().layer_index(second), -1);
        QCOMPARE(NumberSequence::count_numbers(f.scene()), 1);
        QCOMPARE(f.canvas->items_in(first).size(), 1);
        QVERIFY(f.doc->undo());
        QCOMPARE(f.render(), before);
        QVERIFY(f.canvas->items_in(second).first()->isVisible());
        QVERIFY(!f.canvas->remove_layers({99999}));
    }

    // 撤销删图层，层里叠着的图元按原来的上下放回。
    void undoingALayerRemovalKeepsItsStacking() {
        Fixture f;
        const auto layer = f.canvas->add_layer();
        for (const QColor color : {QColor(Qt::red), QColor(Qt::green), QColor(Qt::blue)}) {
            auto *rect = new RectItem(QRectF(10, 10, 20, 20), QPen(color, 2));
            rect->setBrush(color);
            f.scene()->add_annotation(rect);
        }
        QCOMPARE(f.canvas->items_in(layer).size(), 3);
        const auto before = f.render();
        QCOMPARE(before.pixelColor(20, 20), QColor(Qt::blue));
        QVERIFY(f.canvas->remove_layers({layer}));
        QVERIFY(f.doc->undo());
        QCOMPARE(f.render(), before);
    }

    // 删掉聚光灯所在的图层，它的幕布也拿走；撤销时带着原来的暗度回来。
    void aRemovedSpotlightLayerTakesItsCurtain() {
        Fixture f;
        const auto curtains = [&f] {
            int count = 0;
            for (auto *item : f.scene()->items()) count += dynamic_cast<SpotlightCurtain *>(item) != nullptr;
            return count;
        };
        f.tool("spotlight");
        f.scene()->update_style(std::nullopt, std::nullopt, .5);
        f.drag({0, 0}, {100, 140});
        const auto layer = f.canvas->active_layer();
        const auto before = f.render();
        QCOMPARE(curtains(), 1);
        for (int round = 0; round < 2; ++round) {
            QVERIFY(round ? f.doc->redo() : f.canvas->remove_layers({layer}));
            QCOMPARE(curtains(), 0);
            QVERIFY(f.doc->undo());
            QCOMPARE(curtains(), 1);
            QCOMPARE(f.render(), before);
        }
        QVERIFY(f.doc->redo());
        f.doc->clear_history();
        QCOMPARE(curtains(), 0);
    }

    // 删序号会给其余的重排，锁定图层里的不动。
    void deletingANumberDoesNotRenumberALockedLayer() {
        Fixture f;
        f.tool("number");
        f.drag({50, 50}, {50, 50});
        auto *one = f.only<NumberItem>(f.canvas->active_layer());
        const auto kept = f.canvas->add_layer();
        f.drag({50, 100}, {50, 100});
        auto *two = f.only<NumberItem>(kept);
        const auto third = f.canvas->add_layer();
        f.drag({50, 200}, {50, 200});
        auto *three = f.only<NumberItem>(third);
        QCOMPARE(three->number, 3);
        QVERIFY(f.doc->set_layers_locked({kept}, true));
        f.view->smart_edit_controller->select_item(one);
        f.view->smart_edit_controller->delete_selected(true, true);
        QCOMPARE(two->number, 2);
        QVERIFY(f.doc->undo());
        QCOMPARE(one->number, 1);
        QCOMPARE(three->number, 3);
    }

    // 图层不跟单张图走；整张拼图缩放、加外边距时一起变。
    void aLayerFollowsTheWholeCollageButNoSingleImage() {
        Fixture f;
        f.drag({20, 200}, {90, 250});
        auto *rect = f.only<RectItem>(f.canvas->active_layer());
        const auto corner = [&] { return f.doc->layout().scene_to_canvas.map(rect->mapToScene(rect->rect().topLeft())); };
        QCOMPARE(corner(), QPointF(20, 200));
        QVERIFY(f.doc->set_gap(40));
        QCOMPARE(corner(), QPointF(20, 200));
        QVERIFY(f.doc->undo());
        QVERIFY(f.doc->move_down({f.ids[0]}));
        QCOMPARE(corner(), QPointF(20, 200));
        QVERIFY(f.doc->undo());
        QVERIFY(f.doc->set_fixed_width(100));
        QCOMPARE(f.doc->layout().canvas, QSize(100, 150));
        QCOMPARE(corner(), QPointF(10, 100));
        QVERIFY(f.doc->undo());
        QVERIFY(f.doc->set_margins({.top = 7, .left = 5}));
        QCOMPARE(corner(), QPointF(25, 207));
        // 场景里的图片和标注保持对得上。
        QCOMPARE(f.render().pixelColor(5 + 100, 7 + 200), QColor(Qt::blue));
    }

    void imagesAndAnnotationsUndoInTheOrderTheyWereMade() {
        Fixture f;
        QList<QImage> shots{f.render()};
        const auto record = [&] { shots << f.render(); };
        f.drag({20, 20}, {90, 80});
        record();
        const auto layer = f.canvas->active_layer();
        QVERIFY(f.doc->move_down({f.ids[0]}));
        record();
        QVERIFY(f.canvas->begin_transform({layer}));
        f.canvas->update_transform(QTransform::fromTranslate(40, 90));
        f.canvas->end_transform();
        record();
        QVERIFY(f.doc->send_to_back({layer}));
        record();
        QVERIFY(f.doc->bring_to_front({layer}));
        record();
        QVERIFY(f.doc->set_layers_visible({layer}, false));
        record();
        QVERIFY(f.canvas->remove_layers({layer}));
        record();
        const int steps = f.doc->history_size();
        QCOMPARE(steps, 7);
        for (int i = steps; i > 0; --i) {
            QCOMPARE(f.render(), shots[i]);
            QVERIFY(f.doc->undo());
        }
        QCOMPARE(f.render(), shots[0]);
        for (int i = 1; i <= steps; ++i) {
            QVERIFY(f.doc->redo());
            QCOMPARE(f.render(), shots[i]);
        }
    }

    // 画箭头、挪图、改箭头、隐藏、删除：一步步退回去再重做，每一步都和当时一样。
    void anEditedArrowGoesBackAndForthWithItsLayer() {
        Fixture f;
        f.tool("arrow");
        QList<Snapshot> states{f.canvas->snapshot()};
        const auto record = [&] { states << f.canvas->snapshot(); };
        f.drag({20, 20}, {150, 80});
        record();
        const auto layer = f.canvas->active_layer();
        auto *arrow = f.only<ArrowItem>(layer);
        QVERIFY(arrow);
        QVERIFY(f.doc->move_down({f.ids[0]}));
        record();
        LayerEditor editor;
        QVERIFY(editor.start_edit(arrow));
        const auto handle = editor.hit_test(arrow->end_pos);
        QVERIFY(handle);
        editor.start_drag(*handle, handle->position);
        editor.drag_to({150, 200});
        editor.end_drag(f.doc->history());
        editor.stop_edit();
        QCOMPARE(arrow->end_pos, QPointF(150, 200));
        record();
        QVERIFY(f.doc->set_layers_visible({layer}, false));
        record();
        QVERIFY(f.canvas->remove_layers({layer}));
        record();
        const int steps = f.doc->history_size();
        QCOMPARE(steps, 5);
        for (int i = steps; i > 0; --i) {
            QVERIFY2(f.canvas->snapshot() == states[i], qPrintable(QString::number(i)));
            QVERIFY(f.doc->undo());
        }
        QVERIFY(f.canvas->snapshot() == states[0]);
        for (int i = 1; i <= steps; ++i) {
            QVERIFY(f.doc->redo());
            QVERIFY2(f.canvas->snapshot() == states[i], qPrintable(QString::number(i)));
        }
        // 撤销删除后另画一笔：原来的重做没了，接着编的编号不和旧图层重复。
        QVERIFY(f.doc->undo());
        QVERIFY(f.doc->undo());
        const auto next = f.canvas->add_layer();
        QVERIFY(next && next != layer);
        f.canvas->set_active_layer(next);
        f.drag({30, 30}, {60, 120});
        QVERIFY(!f.doc->can_redo());
        QCOMPARE(f.canvas->items_in(layer).size(), 1);
        QCOMPARE(f.canvas->items_in(next).size(), 1);
        QCOMPARE(arrow->end_pos, QPointF(150, 200));
    }

    void typingEndsBeforeItsLayerGoes() {
        Fixture f;
        f.drag({20, 20}, {90, 80});
        const auto layer = f.canvas->active_layer();
        f.tool("text");
        QVERIFY(f.scene()->tool_controller->on_press({30, 30}, Qt::LeftButton));
        dynamic_cast<TextItem *>(f.scene()->focusItem())->setPlainText("typing");
        QVERIFY(f.canvas->remove_layers({layer}));
        QCOMPARE(f.canvas->items_in(layer).size(), 0);
        QCOMPARE(f.doc->history_size(), 3);
        QVERIFY(f.doc->undo());
        QCOMPARE(f.only<TextItem>(layer)->toPlainText(), QString("typing"));
        QVERIFY(f.doc->undo());
        QVERIFY(!f.only<TextItem>(layer));
        QVERIFY(f.only<RectItem>(layer));
    }

    void aStrokeWithoutALayerYetIsNotSaved() {
        Fixture f;
        f.tool("text");
        QVERIFY(f.scene()->tool_controller->on_press({30, 30}, Qt::LeftButton));
        dynamic_cast<TextItem *>(f.scene()->focusItem())->setPlainText("typing");
        QVERIFY(f.canvas->snapshot().drawings.isEmpty());
        f.canvas->finish_text();
        QCOMPARE(f.canvas->snapshot().drawings.size(), 1);
        // 点下还没打字的空框不存，打了一半的存。
        QVERIFY(f.scene()->tool_controller->on_press({30, 90}, Qt::LeftButton));
        const auto layer = f.canvas->active_layer();
        QCOMPARE(f.canvas->snapshot().drawings[layer].size(), 1);
        dynamic_cast<TextItem *>(f.scene()->focusItem())->setPlainText("half");
        QCOMPARE(f.canvas->snapshot().drawings[layer].size(), 2);
    }

    void exportDrawsImagesAndAnnotationsInLayerOrder() {
        Fixture f(Mode::Free);
        f.doc->set_free_rects({{f.ids[0], QRect(100, 0, 100, 100)}, {f.ids[1], QRect(0, 0, 200, 300)}});
        f.canvas->set_active_layer(f.ids[1]);
        f.scene()->update_style(QColor(Qt::red), 10.0);
        f.drag({20, 20}, {180, 80});
        const auto layer = f.canvas->active_layer();
        auto result = rendered(f.canvas->snapshot());
        QCOMPARE(result.calls, 1);
        QCOMPARE(result.error, ComposeError::None);
        QCOMPARE(result.image.size(), QSize(200, 300));
        QCOMPARE(result.image.pixelColor(20, 50), QColor(Qt::red));
        QCOMPARE(result.image.pixelColor(180, 50), QColor(Qt::white));
        QCOMPARE(same_format(result.image), f.render());
        // 上面的图藏起来，压在下面的边就露出来。
        QVERIFY(f.doc->set_layers_visible({f.ids[0]}, false));
        QCOMPARE(rendered(f.canvas->snapshot()).image.pixelColor(180, 50), QColor(Qt::red));
        QVERIFY(f.doc->set_layers_visible({layer}, false));
        QCOMPARE(rendered(f.canvas->snapshot()).image.pixelColor(20, 50), QColor(Qt::blue));
    }

    // 每一种标注导出后和画布上看到的一样。选中框不进成品。
    void exportMatchesTheCanvas_data() {
        QTest::addColumn<QString>("tool");
        for (const char *tool : {"rect", "ellipse", "arrow", "pen", "highlighter", "number", "text", "spotlight"}) QTest::newRow(tool) << QString(tool);
    }
    void exportMatchesTheCanvas() {
        QFETCH(QString, tool);
        Fixture f;
        f.tool(tool);
        if (tool == "text") {
            QVERIFY(f.scene()->tool_controller->on_press({30, 30}, Qt::LeftButton));
            dynamic_cast<TextItem *>(f.scene()->focusItem())->setPlainText("note");
            f.canvas->finish_text();
        } else {
            f.drag({20, 120}, {150, 200});
        }
        f.view->smart_edit_controller->clear_selection(true);
        const auto expected = f.render();
        QVERIFY(expected != same_format(compose(f.doc->state(), f.doc->layout())));
        f.view->smart_edit_controller->select_item(f.canvas->items_in(f.canvas->active_layer()).first());
        QCOMPARE(same_format(rendered(f.canvas->snapshot()).image), expected);
    }

    // 大图分块画：横跨几块的线没有接缝，整张缩小、带外边距时也对得上。
    void exportHasNoSeamsBetweenTiles() {
        Snapshot snapshot;
        CollageImage image;
        image.id = 1;
        image.pixels = image.original = solid(2600, 2200, Qt::white);
        image.size = image.pixels.size();
        snapshot.images = {image};
        snapshot.layers = {{2, LayerKind::Vector, "ink"}, {1, LayerKind::Image, "a"}};
        snapshot.layout.fixed_width = 1310;
        snapshot.layout.margins = {.left = 10};
        const LineItem line({100, 100}, {2500, 2000}, QPen(Qt::red, 30));
        TextItem text("Seamless", {1700, 900}, QFont("Arial", 120), Qt::blue);
        snapshot.drawings[2] = {*record_item(&line), *record_item(&text)};
        const auto layout = layout_of(snapshot);
        QCOMPARE(layout.canvas, QSize(1310, 1100));
        const auto result = rendered(snapshot);
        QImage whole = compose(snapshot, layout);
        {
            QGraphicsScene scene(0, 0, 2600, 2200);
            for (const auto &record : snapshot.drawings[2]) {
                auto *item = create_item(record);
                place_item(item, record);
                scene.addItem(item);
            }
            QPainter painter(&whole);
            painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
            scene.render(&painter, QRectF(10, 0, 1300, 1100), QRectF(0, 0, 2600, 2200));
        }
        QCOMPARE(result.image.size(), whole.size());
        // 只容许舍入带来的细微差别。
        int worst = 0;
        for (int y = 0; y < whole.height(); ++y)
            for (int x = 0; x < whole.width(); ++x) {
                const QRgb a = result.image.pixel(x, y), b = whole.pixel(x, y);
                worst = std::max({worst, std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
            }
        QVERIFY2(worst <= 8, qPrintable(QString::number(worst)));
        QCOMPARE(result.image.pixelColor(10 + 650, 525), QColor(Qt::red));
    }

    // 每个绘制层一张幕布：两层聚光灯叠着，各自压暗下面的内容。
    void eachSpotlightLayerDarkensWhatIsBelowIt() {
        Snapshot snapshot;
        CollageImage image;
        image.id = 1;
        image.pixels = image.original = solid(100, 100, Qt::white);
        image.size = image.pixels.size();
        snapshot.images = {image};
        snapshot.layers = {{3, LayerKind::Vector, "b"}, {2, LayerKind::Vector, "a"}, {1, LayerKind::Image, "i"}};
        QGraphicsScene scene(0, 0, 100, 100);
        auto *hole = new SpotlightItem(QRectF(0, 0, 50, 100));
        scene.addItem(hole);
        hole->set_visual_opacity(.5);
        snapshot.drawings[2] = {*record_item(hole)};
        hole->setRect(QRectF(0, 0, 100, 50));
        snapshot.drawings[3] = {*record_item(hole)};
        const auto result = rendered(snapshot).image;
        QCOMPARE(result.pixelColor(20, 20).red(), 255);
        QVERIFY(std::abs(result.pixelColor(80, 20).red() - 128) <= 1);
        QVERIFY(std::abs(result.pixelColor(20, 80).red() - 128) <= 1);
        QVERIFY(std::abs(result.pixelColor(80, 80).red() - 64) <= 1);
    }

    void aWatermarkIsExportedOverTheWholeCanvas() {
        Fixture f;
        f.scene()->tool_settings_manager->set_screenshot_watermark_text("mark");
        WatermarkTool::add(f.scene());
        f.scene()->selection_model->initialize_confirmed_rect(f.scene()->scene_rect);
        QCOMPARE(same_format(rendered(f.canvas->snapshot()).image), f.render());
    }

    void aTransparentBackgroundStaysTransparent() {
        Fixture f;
        QVERIFY(f.doc->set_background({BackgroundKind::Transparent}));
        QVERIFY(f.doc->set_gap(40));
        f.scene()->update_style(QColor(Qt::red), 10.0);
        f.drag({20, 20}, {180, 170});
        const auto image = rendered(f.canvas->snapshot()).image;
        QVERIFY(image.hasAlphaChannel());
        QCOMPARE(image.pixelColor(100, 160).alpha(), 0);
        QCOMPARE(image.pixelColor(100, 170), QColor(Qt::red));
    }

    void aCancelledExportDeliversNothing() {
        Fixture f;
        f.drag({20, 20}, {90, 80});
        const auto result = rendered(f.canvas->snapshot(), std::make_shared<std::atomic<bool>>(true));
        QCOMPARE(result.calls, 1);
        QCOMPARE(result.error, ComposeError::Canceled);
        QVERIFY(result.image.isNull());
        // 窗口先关：不再回调。
        int calls = 0;
        {
            QObject guard;
            render_collage(&guard, f.canvas->snapshot(), {}, [&calls](const QImage &, ComposeError) { ++calls; });
        }
        QTest::qWait(100);
        QCOMPARE(calls, 0);
    }

    // 黑白相间的细条纹，每块的平均是中间的灰，盖住了就一眼看得出。
    static QImage stripes(int width, int height) {
        QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) image.setPixelColor(x, y, x % 2 ? Qt::white : Qt::black);
        return image;
    }
    static void mosaic(const Fixture &f, const QString &style, const QPointF &from, const QPointF &to, int block = 10, bool box = true) {
        f.scene()->tool_settings_manager->update_settings("mosaic", {{"style", style}, {"block_size", block}, {"draw_mode", box ? MosaicTool::MODE_RECT : MosaicTool::MODE_FREEHAND}});
        f.tool("mosaic");
        f.drag(from, to);
    }
    static const SmartEraseFill *settled(const Fixture &f, quint64 layer) {
        const auto *fill = f.only<MosaicItem>(layer)->smart_erase_fill();
        if (!QTest::qWaitFor([fill] { return fill->ready(); }, 20000)) qWarning("smart erase did not finish");
        QApplication::processEvents();
        return fill;
    }
    static int worst_difference(const QImage &a, const QImage &b) {
        int worst = a.size() == b.size() ? 0 : 255;
        for (int y = 0; worst < 255 && y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x) {
                const QColor p = a.pixelColor(x, y), q = b.pixelColor(x, y);
                worst = std::max({worst, std::abs(p.red() - q.red()), std::abs(p.green() - q.green()), std::abs(p.blue() - q.blue()), std::abs(p.alpha() - q.alpha())});
            }
        return worst;
    }

    // 马赛克取的是本层以下的一切：图片和更低各层的标注，不含上面的。
    void aMosaicCoversEverythingBelowItsLayer() {
        Fixture f(Mode::Vertical, stripes(200, 150));
        QCOMPARE(f.render().pixelColor(51, 51), QColor(Qt::white));
        mosaic(f, MosaicTool::STYLE_PIXELATE, {20, 20}, {120, 120});
        const auto covered = f.canvas->active_layer();
        const QColor gray(128, 128, 128);
        const auto plain = f.render();
        for (const int x : {20, 51, 52, 119}) QCOMPARE(plain.pixelColor(x, 51), gray);
        QCOMPARE(plain.pixelColor(121, 51), QColor(Qt::white));

        // 下面一层画一条 10 像素宽的红，正好占满一列块。
        f.canvas->set_active_layer(f.ids[0]);
        const auto low = f.canvas->add_layer();
        f.scene()->activate_tool("pen");
        f.scene()->update_style(QColor(Qt::red), 10.0, 1.0);
        f.drag({55, 0}, {55, 149});
        QCOMPARE(f.canvas->active_layer(), low);
        QVERIFY(f.doc->state().layer_index(low) > f.doc->state().layer_index(covered));
        QCOMPARE(f.render().pixelColor(55, 55), QColor(Qt::red));
        QCOMPARE(f.render().pixelColor(65, 55), gray);

        // 上面一层画的盖在马赛克上，不会混进去。
        f.canvas->set_active_layer(covered);
        const auto high = f.canvas->add_layer();
        f.scene()->update_style(QColor(Qt::green), 10.0, 1.0);
        f.drag({0, 85}, {150, 85});
        QCOMPARE(f.render().pixelColor(95, 85), QColor(Qt::green));
        QVERIFY(f.doc->set_layers_visible({high}, false));
        QCOMPARE(f.render().pixelColor(95, 85), gray);
        // 下面那层藏起来，红也从马赛克里消失。
        QVERIFY(f.doc->set_layers_visible({low}, false));
        QCOMPARE(f.render(), plain);
        // 图也藏起来：盖住的只剩底色。
        QVERIFY(f.doc->set_layers_visible({f.ids[0]}, false));
        QCOMPARE(f.render().pixelColor(55, 55), background_color(f.doc->state()));
        while (f.doc->can_undo()) f.doc->undo();
        while (f.doc->can_redo()) f.doc->redo();
        QCOMPARE(f.render().pixelColor(55, 55), background_color(f.doc->state()));
    }

    // 下面的标注正在拖，还没松手，盖着它的马赛克就跟着变；没有变化时不会一直重画。
    void aMosaicFollowsAnItemBeingDraggedBelowIt() {
        Fixture f;
        f.tool("pen");
        f.scene()->update_style(QColor(Qt::red), 10.0, 1.0);
        f.drag({55, 0}, {55, 140});
        const auto low = f.canvas->active_layer();
        f.canvas->add_layer();
        mosaic(f, MosaicTool::STYLE_PIXELATE, {20, 20}, {120, 120});
        QCOMPARE(f.render().pixelColor(55, 55), QColor(Qt::red));
        f.only<StrokeItem>(low)->moveBy(30, 0);
        QApplication::processEvents();
        const auto moved = f.render();
        QCOMPARE(moved.pixelColor(55, 55), QColor(Qt::white));
        QCOMPARE(moved.pixelColor(85, 55), QColor(Qt::red));
        QSignalSpy changes(f.scene(), &QGraphicsScene::changed);
        QTest::qWait(100);
        QVERIFY2(changes.size() <= 2, qPrintable(QString::number(changes.size())));
    }

    // 换一种块大小、挪动马赛克，都重新取样；块对着画布左上角排。
    void aMosaicTakesNewPixelsWhereItGoes() {
        Fixture f;
        mosaic(f, MosaicTool::STYLE_PIXELATE, {25, 100}, {95, 180}, 16);
        const auto layer = f.canvas->active_layer();
        // 白图到 150 为止，第 9 行块是 144–160：6 行白、10 行蓝。
        QCOMPARE(f.render().pixelColor(50, 158), QColor(96, 96, 255));
        QCOMPARE(f.render().pixelColor(50, 146), QColor(96, 96, 255));
        QCOMPARE(f.render().pixelColor(50, 143), QColor(Qt::white));
        f.view->smart_edit_controller->select_item(f.only<MosaicItem>(layer));
        QVERIFY(MosaicTool::apply_block_size_change(10, f.view.get()));
        f.view->smart_edit_controller->clear_selection(true);
        QCOMPARE(f.render().pixelColor(50, 149), QColor(Qt::white));
        QCOMPARE(f.render().pixelColor(50, 151), QColor(Qt::blue));
        QVERIFY(f.canvas->begin_transform({layer}));
        f.canvas->update_transform(QTransform::fromTranslate(0, 90));
        f.canvas->end_transform();
        QCOMPARE(f.render().pixelColor(50, 250), QColor(Qt::blue));
        QCOMPARE(f.render().pixelColor(50, 110), QColor(Qt::white));
    }

    // 透明背景：图片边缘的那圈块里只有一部分有内容，底下的条纹不能透出来。
    void aMosaicOverASeeThroughEdgeHidesThePicture_data() {
        QTest::addColumn<QString>("style");
        QTest::newRow("pixelate") << MosaicTool::STYLE_PIXELATE;
        QTest::newRow("blur") << MosaicTool::STYLE_BLUR;
    }
    void aMosaicOverASeeThroughEdgeHidesThePicture() {
        QFETCH(QString, style);
        Fixture f(Mode::Free, stripes(146, 100));
        QVERIFY(f.doc->remove_layers({f.ids[1]}));
        QVERIFY(f.doc->set_background({BackgroundKind::Transparent}));
        QVERIFY(f.doc->set_margins({.top = 0, .bottom = 0, .left = 3, .right = 60}));
        mosaic(f, style, {60, 0}, {200, 100}, 16);
        const auto exported = rendered(f.canvas->snapshot());
        QCOMPARE(exported.error, ComposeError::None);
        QCOMPARE(exported.image.size(), QSize(209, 100));
        for (int x = 70; x < 149; ++x) {
            const QColor color = exported.image.pixelColor(x, 50);
            QCOMPARE(color.alpha(), 255);
            // 最后一块只有 5 列内容，三白两黑，平均 153；原图的 0 和 255 都不该出现。
            QVERIFY2(color.red() >= 120 && color.red() <= 156, qPrintable(QString("%1: %2").arg(x).arg(color.red())));
        }
        // 块里什么都没有的地方仍然透明。
        QCOMPARE(exported.image.pixelColor(195, 50).alpha(), 0);
    }

    // 分块、分次取样和整张一次缩小的结果一样，包括右边和下边不满一块的地方。
    void blocksTakenPiecemealMatchTheWholePicture() {
        QImage picture(333, 277, QImage::Format_RGB32);
        for (int y = 0; y < picture.height(); ++y)
            for (int x = 0; x < picture.width(); ++x) picture.setPixelColor(x, y, QColor((x * 7 + y) % 256, (y * 5) % 256, (x * y) % 256));
        Layout layout;
        layout.canvas = picture.size();
        for (const int block : {2, 10, 32}) {
            BlockGrid grid(picture.size(), block);
            int taken = 0;
            const auto pixels = [&](const QRect &area) {
                ++taken;
                return picture.copy(area);
            };
            for (const QRect area : {QRect(300, 200, 33, 77), QRect(0, 0, 50, 50), QRect(0, 0, 333, 277)}) QVERIFY(grid.cover(area, pixels));
            QCOMPARE(grid.ink(layout, false).image, BackgroundItem::reduce_image(picture, block));
            const int once = taken;
            QVERIFY(grid.cover(picture.rect(), pixels));
            QCOMPARE(taken, once);
            picture.setPixelColor(5, 5, Qt::red);
            grid.forget(QRect(5, 5, 1, 1));
            QVERIFY(grid.cover(picture.rect(), pixels));
            QCOMPARE(taken, once + 1);
            QCOMPARE(grid.ink(layout, false).image, BackgroundItem::reduce_image(picture, block));
        }
    }

    // 只存算过的那片：大画布上一小块马赛克只占几十个块，用不着的放掉。
    void aMosaicGridKeepsOnlyWhatItCovers() {
        QImage picture(600, 600, QImage::Format_RGB32);
        for (int y = 0; y < picture.height(); ++y)
            for (int x = 0; x < picture.width(); ++x) picture.setPixelColor(x, y, QColor((x * 7 + y) % 256, (y * 5) % 256, (x * y) % 256));
        Layout layout;
        layout.canvas = picture.size();
        const QImage whole = BackgroundItem::reduce_image(picture, 10);
        const auto pixels = [&picture](const QRect &area) { return picture.copy(area); };
        // 块大小 10 时一次取 250 像素见方。
        BlockGrid grid(picture.size(), 10);
        QVERIFY(grid.cover(QRect(400, 400, 50, 50), pixels));
        auto ink = grid.ink(layout, false);
        QCOMPARE(ink.rect, QRectF(250, 250, 250, 250));
        QCOMPARE(ink.image.size(), QSize(27, 27));
        QCOMPARE(ink.image.copy(1, 1, 25, 25), whole.copy(26, 26, 25, 25));
        // 扩到画布右下角：那一圈照抄边上的块，和整张缩小时一样。
        QVERIFY(grid.cover(QRect(400, 400, 180, 180), pixels));
        ink = grid.ink(layout, false);
        QCOMPARE(ink.rect, QRectF(250, 250, 350, 350));
        QCOMPARE(ink.image.copy(1, 1, 36, 36), whole.copy(26, 26, 36, 36));
        grid.keep(QRect(400, 400, 50, 50));
        QCOMPARE(grid.ink(layout, false).image.copy(1, 1, 25, 25), whole.copy(26, 26, 25, 25));
        grid.keep(QRect(10, 10, 5, 5));
        QVERIFY(grid.ink(layout, false).image.isNull());
        QVERIFY(grid.cover(QRect(10, 10, 5, 5), pixels));
        QCOMPARE(grid.ink(layout, false).rect, QRectF(0, 0, 250, 250));
        grid.keep({});
        QVERIFY(grid.ink(layout, false).image.isNull());

        BlockGrid huge(QSize(20000, 20000), 4);
        QVERIFY(huge.cover(QRect(5, 5, 16, 16), [](const QRect &area) { return solid(area.width(), area.height(), Qt::red); }));
        QVERIFY(huge.ink(layout, false).image.sizeInBytes() < 64 * 1024);
    }

    // 图层再多，导出也是一层画完接着下一层，不会越调越深。
    // 回调抓着的东西（导出用的场景就在里面）只能在界面线程释放，后台线程不留副本。
    void whatACallbackHoldsIsReleasedOnTheInterfaceThread() {
        struct Held {
            std::atomic<int> &elsewhere;
            QThread *home = QThread::currentThread();
            ~Held() { if (QThread::currentThread() != home) ++elsewhere; }
        };
        std::atomic<int> elsewhere{0};
        for (int i = 0; i < 600; ++i) {
            auto guard = std::make_unique<QObject>();
            std::weak_ptr<Held> watched;
            {
                const auto held = std::make_shared<Held>(elsewhere);
                watched = held;
                run_async<bool>(guard.get(), "collage_test", [] { return true; }, [held](const bool &) {});
            }
            // 一半的轮次里窗口先没了。
            if (i % 2) guard.reset();
            QElapsedTimer waited;
            waited.start();
            while (!watched.expired() && waited.elapsed() < 5000) QCoreApplication::processEvents();
            QVERIFY(watched.expired());
        }
        QCOMPARE(elsewhere.load(), 0);
    }

    void exportingThousandsOfLayersFinishes() {
        Fixture f;
        auto snapshot = f.canvas->snapshot();
        RectItem rect(QRectF(10, 10, 20, 20), QPen(Qt::red, 2));
        const auto record = record_item(&rect);
        QVERIFY(record);
        for (quint64 i = 0; i < 5000; ++i) {
            snapshot.layers.prepend({1000 + i, LayerKind::Vector, "layer"});
            snapshot.drawings[1000 + i] = {*record};
        }
        const auto result = rendered(snapshot);
        QCOMPARE(result.error, ComposeError::None);
        QCOMPARE(result.calls, 1);
        const QColor edge = result.image.pixelColor(10, 20);
        QVERIFY2(edge.red() > 200 && edge.green() < 60, qPrintable(edge.name()));
    }

    // 自由排版下挪图把画布撑大：下层的聚光灯、上层的马赛克照样和导出一致。
    void effectsStayRightWhenTheCanvasGrows() {
        Fixture f(Mode::Free, stripes(200, 150));
        f.tool("pen");
        f.scene()->update_style(QColor(Qt::red), 10.0, 1.0);
        f.drag({55, 0}, {55, 140});
        f.canvas->add_layer();
        f.tool("spotlight");
        f.drag({0, 0}, {90, 90});
        f.canvas->add_layer();
        mosaic(f, MosaicTool::STYLE_PIXELATE, {20, 20}, {160, 160});
        for (const int step : {1, 2, 3}) {
            QVERIFY(f.doc->set_free_rects({{f.ids[1], QRect(30 * step, 150 + 20 * step, 200, 150)}}, true));
            QApplication::processEvents();
            const auto layout = f.doc->layout();
            QCOMPARE(layout.canvas.width(), 200 + 30 * step);
            QImage shown(layout.canvas, QImage::Format_ARGB32_Premultiplied);
            shown.fill(background_color(f.doc->state()));
            QPainter painter(&shown);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setTransform(layout.scene_to_canvas);
            const QRectF area = f.scene()->scene_rect;
            f.scene()->render(&painter, area, area);
            painter.end();
            const int worst = worst_difference(same_format(rendered(f.canvas->snapshot()).image), shown);
            QVERIFY2(worst <= 1, qPrintable(QString("step %1: %2").arg(step).arg(worst)));
        }
    }

    // 马赛克上面再叠马赛克、模糊，手涂的，都和导出一致。
    void stackedEffectsExportAsTheyLook() {
        Fixture f(Mode::Vertical, stripes(200, 150));
        mosaic(f, MosaicTool::STYLE_PIXELATE, {20, 20}, {120, 170}, 10);
        f.canvas->add_layer();
        f.tool("rect");
        f.scene()->update_style(QColor(Qt::red), 6.0, 1.0);
        f.drag({30, 30}, {90, 90});
        f.canvas->add_layer();
        mosaic(f, MosaicTool::STYLE_BLUR, {60, 60}, {180, 200}, 16);
        f.canvas->add_layer();
        f.scene()->update_style(std::nullopt, 30.0);
        mosaic(f, MosaicTool::STYLE_PIXELATE, {10, 100}, {190, 100}, 32, false);
        const auto before = f.render();
        const auto result = rendered(f.canvas->snapshot());
        QCOMPARE(result.error, ComposeError::None);
        QCOMPARE(same_format(result.image), before);
    }

    // 整张缩小后块也跟着缩小，块仍占整数个成品像素。
    void aMosaicScalesWithTheWholeCollage() {
        Fixture f(Mode::Vertical, stripes(200, 150));
        mosaic(f, MosaicTool::STYLE_PIXELATE, {20, 20}, {120, 180}, 10);
        QVERIFY(f.doc->set_fixed_width(100));
        const auto image = rendered(f.canvas->snapshot()).image;
        QCOMPARE(image.size(), QSize(100, 150));
        for (const int x : {10, 11, 12, 40, 59}) QVERIFY(std::abs(image.pixelColor(x, 30).red() - 128) <= 2);
        // 5 像素一块，图的交界正好在 75。
        QCOMPARE(image.pixelColor(30, 76), QColor(Qt::blue));
        QVERIFY(std::abs(image.pixelColor(30, 74).red() - 128) <= 2);
    }

    // 智能消除：结果和拿整张成品去算一样；近处变了重算，远处变了不动。
    void smartEraseRebuildsFromWhatIsBelowIt() {
        QImage picture = solid(1500, 300, QColor(200, 220, 240));
        {
            QPainter painter(&picture);
            painter.fillRect(60, 60, 30, 30, Qt::black);
        }
        Fixture f(Mode::Free, picture, solid(40, 40, Qt::blue));
        f.doc->set_free_rects({{f.ids[0], QRect(0, 0, 1500, 300)}, {f.ids[1], QRect(1400, 200, 40, 40)}});
        QVERIFY(f.doc->bring_to_front({f.ids[1]}));
        f.canvas->set_active_layer(f.ids[1]);
        mosaic(f, MosaicTool::STYLE_SMART_ERASE, {50, 50}, {100, 100});
        const auto layer = f.canvas->active_layer();
        const auto *fill = settled(f, layer);
        QVERIFY(fill->patch());
        const auto whole = compute_smart_erase({compose(f.doc->state(), f.doc->layout()), QRectF(0, 0, 1500, 300), f.only<MosaicItem>(layer)->shape()});
        QCOMPARE(fill->patch()->scene_rect, whole->scene_rect);
        QCOMPARE(fill->patch()->image, whole->image);
        const auto erased = rendered(f.canvas->snapshot());
        QCOMPARE(erased.error, ComposeError::None);
        for (const QPoint at : {QPoint(60, 60), QPoint(75, 75), QPoint(89, 89)}) QVERIFY(std::abs(erased.image.pixelColor(at).red() - 200) <= 3);

        // 1000 像素以外的图挪动：不重算。
        const auto kept = fill->patch()->image.cacheKey();
        f.doc->set_free_rects({{f.ids[1], QRect(1300, 100, 40, 40)}});
        QApplication::processEvents();
        QVERIFY(fill->ready());
        QCOMPARE(fill->patch()->image.cacheKey(), kept);
        // 挪到旁边：旧结果马上作废，不会继续显示。
        f.doc->set_free_rects({{f.ids[1], QRect(110, 50, 40, 40)}});
        QVERIFY(!fill->ready());
        settled(f, layer);
        QVERIFY(fill->patch());
        QVERIFY(fill->patch()->image.cacheKey() != kept);
        // 没等画布算完就导出，成品自己算。
        f.doc->undo();
        f.doc->undo();
        QVERIFY(!fill->ready());
        QCOMPARE(rendered(f.canvas->snapshot()).image, erased.image);
    }

    // 上层的马赛克盖着消除过的地方：消除算好后它跟着更新。
    void aMosaicOverASmartEraseSeesTheResult() {
        QImage picture = solid(200, 150, Qt::white);
        {
            QPainter painter(&picture);
            painter.fillRect(60, 60, 30, 30, Qt::black);
        }
        Fixture f(Mode::Vertical, picture);
        mosaic(f, MosaicTool::STYLE_SMART_ERASE, {50, 50}, {100, 100});
        const auto erased = f.canvas->active_layer();
        f.canvas->add_layer();
        mosaic(f, MosaicTool::STYLE_PIXELATE, {40, 40}, {110, 110});
        settled(f, erased);
        QTRY_VERIFY(f.render().pixelColor(75, 75).red() >= 250);
        QCOMPARE(worst_difference(same_format(rendered(f.canvas->snapshot()).image), f.render()), 0);
    }

    // 每层一张幕布，各有各的暗度；移动、隐藏、删掉一层不影响另一层。
    void spotlightLayersKeepTheirOwnDarkness() {
        Fixture f;
        f.tool("spotlight");
        f.scene()->update_style(std::nullopt, std::nullopt, .5);
        f.drag({0, 0}, {100, 140});
        const auto low = f.canvas->active_layer();
        const auto one = f.render();
        QCOMPARE(one.pixelColor(50, 50), QColor(Qt::white));
        QVERIFY(std::abs(one.pixelColor(150, 50).red() - 128) <= 1);
        const auto high = f.canvas->add_layer();
        f.scene()->update_style(std::nullopt, std::nullopt, .8);
        f.drag({0, 0}, {200, 70});
        const auto both = f.render();
        QCOMPARE(both.pixelColor(50, 50), QColor(Qt::white));
        QVERIFY(std::abs(both.pixelColor(150, 50).red() - 128) <= 1);
        QVERIFY(std::abs(both.pixelColor(50, 100).red() - 51) <= 1);
        QVERIFY(std::abs(both.pixelColor(150, 100).red() - 25) <= 2);
        QVERIFY(worst_difference(same_format(rendered(f.canvas->snapshot()).image), both) <= 1);
        QCOMPARE(f.only<SpotlightItem>(low)->get_visual_opacity(), std::optional<qreal>(.5));
        QCOMPARE(f.only<SpotlightItem>(high)->get_visual_opacity(), std::optional<qreal>(.8));
        QVERIFY(f.doc->set_layers_visible({high}, false));
        QCOMPARE(f.render(), one);
        QVERIFY(f.doc->undo());
        QVERIFY(f.canvas->remove_layers({low}));
        QVERIFY(std::abs(f.render().pixelColor(150, 100).red() - 51) <= 1);
        QCOMPARE(f.render().pixelColor(150, 50), QColor(Qt::white));
        QVERIFY(f.doc->undo());
        QCOMPARE(f.render(), both);
        // 画布变大，幕布跟着铺满。
        f.doc->set_margins({.top = 0, .bottom = 0, .left = 0, .right = 60});
        const auto wide = rendered(f.canvas->snapshot()).image;
        QImage shown(260, 300, QImage::Format_ARGB32_Premultiplied);
        shown.fill(background_color(f.doc->state()));
        QPainter painter(&shown);
        f.scene()->render(&painter, QRectF(shown.rect()), QRectF(shown.rect()));
        painter.end();
        QVERIFY(worst_difference(same_format(wide), shown) <= 1);
        QVERIFY(shown.pixelColor(250, 100).red() < 60);
    }

    // 每层最多一个水印；锁定的层不再加，也不改。
    void eachLayerHasItsOwnWatermark() {
        Fixture f;
        f.scene()->tool_settings_manager->set_screenshot_watermark_text("one");
        auto *first = WatermarkTool::add(f.scene());
        const auto low = f.canvas->active_layer();
        QCOMPARE(WatermarkTool::add(f.scene()), first);
        const auto high = f.canvas->add_layer();
        QVERIFY(!WatermarkItem::find(f.scene()));
        auto *second = WatermarkTool::add(f.scene());
        QVERIFY(second && second != first);
        QCOMPARE(item_layer(second), high);
        QCOMPARE(WatermarkTool::change_text(f.scene(), "two"), second);
        WatermarkTool::change_style(f.scene(), {{"font_size", 40}});
        QCOMPARE(first->text(), QString("one"));
        QVERIFY(first->style().font_size != 40);
        QCOMPARE(second->style().font_size, 40);
        // 画布变了，两层都跟着铺满。
        f.doc->set_margins({.top = 0, .bottom = 0, .left = 0, .right = 60});
        QCOMPARE(first->rect(), f.scene()->scene_rect);
        QCOMPARE(second->rect(), f.scene()->scene_rect);
        QVERIFY(f.doc->set_layers_locked({high}, true));
        QSignalSpy refused(f.canvas.get(), &CollageCanvas::stroke_refused);
        QVERIFY(!WatermarkTool::add(f.scene()));
        QCOMPARE(refused.size(), 1);
        QVERIFY(!WatermarkTool::change_text(f.scene(), "three"));
        QCOMPARE(second->text(), QString("two"));
        f.canvas->set_active_layer(low);
        QCOMPARE(WatermarkItem::find(f.scene()), first);
    }

    // 荧光笔在有内容处正片叠底，在透明处只留自己的颜色。
    void aHighlighterMultipliesOntoPicturesAndLaysOnNothing() {
        Fixture f;
        QVERIFY(f.doc->set_background({BackgroundKind::Transparent}));
        QVERIFY(f.doc->set_gap(40));
        f.tool("highlighter");
        f.scene()->update_style(QColor(255, 255, 0), 20.0, 1.0);
        f.drag({100, 100}, {100, 250});
        const auto image = rendered(f.canvas->snapshot()).image;
        QCOMPARE(image.pixelColor(100, 120), QColor(255, 255, 0));
        QCOMPARE(image.pixelColor(100, 170), QColor(255, 255, 0));
        QCOMPARE(image.pixelColor(100, 230), QColor(Qt::black));
        QCOMPARE(image.pixelColor(10, 170).alpha(), 0);
    }

    // 文字还没落定就关：不留悬空引用；文档先走也一样。
    void closingInEitherOrderIsSafe() {
        for (const bool document_first : {false, true}) {
            Fixture f;
            f.drag({20, 20}, {90, 80});
            QVERIFY(f.canvas->remove_layers({f.canvas->active_layer()}));
            f.tool("text");
            QVERIFY(f.scene()->tool_controller->on_press({30, 30}, Qt::LeftButton));
            dynamic_cast<TextItem *>(f.scene()->focusItem())->setPlainText("typing");
            f.view->cleanup();
            f.view.reset();
            if (document_first) f.doc.reset();
            f.canvas.reset();
            if (f.doc) QVERIFY(f.doc->set_gap(3));
        }
    }
};

QTEST_MAIN(CollageCanvasTests)
#include "test_collage_canvas.moc"
