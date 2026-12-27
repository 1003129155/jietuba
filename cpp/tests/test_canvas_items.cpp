#include "test_fonts.h"
#include "pool_block.h"
#include "canvas/handle_editor.h"
#include "canvas/items/annotation_kind.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/background_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/item_clone.h"
#include "canvas/items/item_record.h"
#include "canvas/items/line_item.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/selection_item.h"
#include "canvas/items/smart_erase_fill.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/scene.h"
#include "canvas/selection_model.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "canvas/view.h"
#include "canvas/export.h"
#include "core/theme.h"
#include "settings/tool_settings.h"
#include "tools/controller.h"
#include "tools/highlighter.h"
#include "tools/mosaic.h"
#include "tools/watermark.h"
#include "tools/watermark_input_dialog.h"
#include <QApplication>
#include <QDir>
#include <QFontDatabase>
#include <QGraphicsSceneHoverEvent>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsView>
#include <QPainter>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <cmath>
#include <numbers>
#include <set>
#include <typeinfo>

using namespace jietuba;

namespace {
const QColor WHITE(255, 255, 255);
const QColor GRAY(128, 128, 128);
const QRectF SEL(120, 90, 160, 120);
const QDateTime NOW(QDate(2026, 10, 11), QTime(9, 5, 7));

WatermarkStyle ink_style() {
    WatermarkStyle style;
    style.color = "#000000";
    style.font_size = 16;
    style.opacity = 1.0;
    return style;
}

WatermarkStyle diamond_style() { return ink_style().with_changes({{"layout", "diamond"}}); }

QImage blank(int w = 320, int h = 200, const QColor &color = WHITE) {
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}

int inked(const QImage &image, const QRect &rect = QRect()) {
    const auto area = rect.isNull() ? image.rect() : rect;
    int count = 0;
    for (int x = area.left(); x <= area.right(); ++x)
        for (int y = area.top(); y <= area.bottom(); ++y)
            if (image.pixelColor(x, y) != WHITE) ++count;
    return count;
}

bool color_near(const QColor &actual, const QColor &expected, int tolerance = 2) {
    return std::abs(actual.red() - expected.red()) <= tolerance && std::abs(actual.green() - expected.green()) <= tolerance
        && std::abs(actual.blue() - expected.blue()) <= tolerance;
}

QColor dimmed(const QColor &color, double darkness = 0.5) {
    return QColor(static_cast<int>(std::lround(color.red() * (1 - darkness))), static_cast<int>(std::lround(color.green() * (1 - darkness))),
                  static_cast<int>(std::lround(color.blue() * (1 - darkness))));
}

QImage gradient(int w = 64, int h = 64) {
    QImage image(w, h, QImage::Format_ARGB32);
    for (int x = 0; x < w; ++x)
        for (int y = 0; y < h; ++y) image.setPixelColor(x, y, QColor(x * 255 / std::max(1, w - 1), y * 255 / std::max(1, h - 1), 128));
    return image;
}

template <typename T>
QList<T *> items_of(QGraphicsScene *scene) {
    QList<T *> found;
    for (auto *item : scene->items())
        if (auto *typed = dynamic_cast<T *>(item)) found.append(typed);
    return found;
}

void draw(CanvasScene *scene, const QString &tool, const QPointF &start, const QPointF &end) {
    scene->activate_tool(tool);
    auto *controller = scene->tool_controller.get();
    controller->on_press(start, Qt::LeftButton);
    controller->on_move((start + end) / 2);
    controller->on_move(end);
    controller->on_release(end);
}
}

class CanvasItemTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;
    std::vector<std::unique_ptr<CanvasScene>> scenes_;
    std::unique_ptr<SelectionModel> model_;
    std::unique_ptr<QGraphicsScene> selection_scene_;
    SelectionItem *selection_ = nullptr;

    CanvasScene *scene(const QRectF &selection = QRectF(40, 20, 240, 160), const QImage &image = blank()) {
        auto *created = scenes_.emplace_back(std::make_unique<CanvasScene>(image, QRectF(QPointF(0, 0), image.size()), true)).get();
        created->selection_model->initialize_confirmed_rect(selection);
        return created;
    }

    void set_selection(QRectF rect) { model_->set_rect(rect); }

    void mouse(QEvent::Type type, const QPointF &pos) {
        QGraphicsSceneMouseEvent event(type);
        event.setButton(type == QEvent::GraphicsSceneMouseMove ? Qt::NoButton : Qt::LeftButton);
        event.setButtons(type == QEvent::GraphicsSceneMouseRelease ? Qt::NoButton : Qt::LeftButton);
        event.setScenePos(pos);
        event.setPos(selection_->mapFromScene(pos));
        event.setAccepted(false);
        selection_scene_->sendEvent(selection_, &event);
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
        // The offscreen platform has no font directory; watermarks need a real font.
        QVERIFY(QFontDatabase::addApplicationFont(system_font_file("arial.ttf")) >= 0);
    }

    void init() {
        settings_->clear();
        get_theme().reset_to_defaults();
        config_->update_settings("watermark", ink_style().to_values());
        config_->set_screenshot_watermark_text("WATERMARK");
        model_ = std::make_unique<SelectionModel>();
        model_->activate();
        set_selection(SEL);
        model_->confirm();
        selection_scene_ = std::make_unique<QGraphicsScene>(0, 0, 400, 300);
        selection_ = new SelectionItem(model_.get());
        selection_scene_->addItem(selection_);
    }

    void cleanup() {
        selection_scene_.reset();
        model_.reset();
        scenes_.clear();
        get_theme().reset_to_defaults();
    }

    // ---- Selection appearance ----

    void draggingResizesOrMovesTheSelection() {
        QSignalSpy dragging(model_.get(), &SelectionModel::draggingChanged);
        mouse(QEvent::GraphicsSceneMousePress, SEL.bottomRight());
        QVERIFY(model_->is_dragging());
        mouse(QEvent::GraphicsSceneMouseMove, SEL.bottomRight() + QPointF(30, 20));
        mouse(QEvent::GraphicsSceneMouseRelease, SEL.bottomRight() + QPointF(30, 20));
        QVERIFY(!model_->is_dragging());
        QCOMPARE(model_->rect(), QRectF(SEL.topLeft(), QSizeF(190, 140)));
        QCOMPARE(dragging.count(), 2);
        // Dragging past the opposite edge flips into a normalized rect.
        mouse(QEvent::GraphicsSceneMousePress, QPointF(SEL.left(), SEL.top() + 70));
        mouse(QEvent::GraphicsSceneMouseMove, QPointF(SEL.left() + 250, SEL.top() + 70));
        mouse(QEvent::GraphicsSceneMouseRelease, QPointF(SEL.left() + 250, SEL.top() + 70));
        QCOMPARE(model_->rect(), QRectF(310, 90, 60, 140));
        // The body moves it; a constraint only touches resizes.
        selection_->resize_constraint = [](const QRectF &rect, const QRectF &, int) { return QRectF(rect.topLeft(), QSizeF(rect.width(), rect.width())); };
        mouse(QEvent::GraphicsSceneMousePress, QPointF(340, 160));
        mouse(QEvent::GraphicsSceneMouseMove, QPointF(300, 150));
        mouse(QEvent::GraphicsSceneMouseRelease, QPointF(300, 150));
        QCOMPARE(model_->rect(), QRectF(270, 80, 60, 140));
        mouse(QEvent::GraphicsSceneMousePress, QPointF(330, 220));
        mouse(QEvent::GraphicsSceneMouseMove, QPointF(350, 220));
        mouse(QEvent::GraphicsSceneMouseRelease, QPointF(350, 220));
        QCOMPARE(model_->rect(), QRectF(270, 80, 80, 80));
    }

    // ---- Watermark text, style and drawing ----

    void timeTokensExpandAndStrayDollarsStay() {
        QCOMPARE(expand_text("ACME $yyyy-MM-dd$ $HH:mm$", NOW), QString("ACME 2026-10-11 09:05"));
        QCOMPARE(expand_text("  line1\n$HH:mm:ss$  ", NOW), QString("line1\n09:05:07"));
        QCOMPARE(expand_text("cost $5", NOW), QString("cost $5"));
        QCOMPARE(expand_text("$$", NOW), QString("$"));
        QCOMPARE(expand_text("$yyyyMMddHHmmss$", NOW), QString("20261011090507"));
        for (const auto &format : watermark_time_formats()) {
            const auto text = expand_text(time_token(format.format), NOW);
            QVERIFY2(!text.isEmpty() && !text.contains('$') && text != format.format, format.name);
            QCOMPARE(time_format_short_name(format.format), QString(format.name));
        }
    }

    // ---- The watermark in a scene ----

    void theWatermarkFollowsTheSelectionAndExports() {
        auto *canvas = scene();
        auto *item = WatermarkTool::add(canvas);
        QVERIFY(item);
        QCOMPARE(item->text(), QString("WATERMARK"));
        QCOMPARE(item->rect(), QRectF(40, 20, 240, 160));
        QCOMPARE(item->zValue(), WatermarkItem::Z_VALUE);
        QRectF moved(10, 10, 200, 150);
        canvas->selection_model->set_rect(moved);
        QCOMPARE(item->rect(), moved);
        ExportService exporter(canvas);
        QVERIFY(inked(exporter.export_image(moved)) > 0);
        // Pins and OCR get the plain background.
        QCOMPARE(inked(exporter.export_base_image_only(moved)), 0);
        // Exporting directly gives the same pixels as the canvas.
        const auto direct = apply_watermark(blank().copy(moved.toRect()), item->text(), item->style());
        QCOMPARE(direct.convertToFormat(QImage::Format_ARGB32), exporter.export_image(moved).convertToFormat(QImage::Format_ARGB32));
    }

    void addingIsUndoableAndThereIsOnlyOne() {
        auto *canvas = scene();
        auto *item = WatermarkTool::add(canvas);
        QCOMPARE(WatermarkTool::add(canvas), item);
        QCOMPARE(items_of<WatermarkItem>(canvas), QList<WatermarkItem *>{item});
        canvas->undo_stack->undo();
        QCOMPARE(WatermarkItem::find(canvas), nullptr);
        // Redo puts it on the current selection.
        QRectF now(0, 0, 100, 100);
        canvas->selection_model->set_rect(now);
        canvas->undo_stack->redo();
        QCOMPARE(WatermarkItem::find(canvas), item);
        QCOMPARE(item->rect(), now);

        auto *automatic = scene();
        QVERIFY(WatermarkTool::add(automatic, false));
        QVERIFY(!automatic->undo_stack->canUndo());
    }

    void styleChangesBecomeTheDefaultOutsideUndo() {
        auto *canvas = scene();
        auto *item = WatermarkTool::add(canvas);
        WatermarkTool::change_style(canvas, {{"font_size", 40}, {"layout", "bottom_right"}, {"spacing", 70}, {"angle", 10}});
        QCOMPARE(item->style().font_size, 40);
        QCOMPARE(item->style().layout, QString("bottom_right"));
        QCOMPARE(item->style().spacing, 70);
        QCOMPARE(item->style().angle, 10);
        QVERIFY(WatermarkTool::load_style(config_) == item->style());
        canvas->undo_stack->undo();
        QCOMPARE(WatermarkItem::find(canvas), nullptr);
    }

    void applyingTheTextRestampsTheTime() {
        auto *canvas = scene();
        auto *item = new WatermarkItem("ACME $yyyy-MM-dd HH:mm:ss$", ink_style(), NOW);
        canvas->addItem(item);
        QCOMPARE(item->text(), QString("ACME 2026-10-11 09:05:07"));
        QCOMPARE(WatermarkTool::change_text(canvas, "ACME $yyyy-MM-dd HH:mm:ss$"), item);
        QVERIFY(item->created_at() > NOW);
        QCOMPARE(item->text(), expand_text(item->template_text(), item->created_at()));
        QCOMPARE(config_->get_screenshot_watermark_text(), QString("ACME $yyyy-MM-dd HH:mm:ss$"));
        QCOMPARE(WatermarkTool::current_template(config_), QString("ACME $yyyy-MM-dd HH:mm:ss$"));
    }

    void autoWatermarkFollowsTheLastCapture() {
        config_->set_app_setting("screenshot_watermark_auto", true);
        auto *with = scene();
        WatermarkTool::add(with);
        WatermarkTool::remember(with);
        QCOMPARE(WatermarkTool::auto_template(config_), QString("WATERMARK"));
        auto *without = scene();
        WatermarkTool::remember(without);
        QCOMPARE(WatermarkTool::auto_template(config_), QString());
        // Captures that bypass the canvas get it stamped directly.
        WatermarkTool::remember(with);
        QVERIFY(inked(WatermarkTool::apply_to_image(blank(), config_, NOW)) > 0);
        config_->set_app_setting("screenshot_watermark_auto", false);
        QCOMPARE(WatermarkTool::auto_template(config_), QString());
        QCOMPARE(inked(WatermarkTool::apply_to_image(blank(), config_, NOW)), 0);
    }

    // ---- Spotlight ----

    void spotlightsAreUndoableAndShareOneCurtain() {
        config_->update_settings("spotlight", {{"opacity", 0.5}});
        auto *canvas = scene(QRectF(0, 0, 64, 64), blank(64, 64, GRAY));
        draw(canvas, "spotlight", QPointF(10, 10), QPointF(14, 14));
        QVERIFY(items_of<SpotlightItem>(canvas).isEmpty());
        draw(canvas, "spotlight", QPointF(10, 10), QPointF(40, 30));
        QCOMPARE(items_of<SpotlightItem>(canvas).size(), 1);
        QVERIFY(items_of<SpotlightItem>(canvas).first()->sceneBoundingRect().contains(QRectF(10, 10, 30, 20)));
        canvas->undo_stack->undo();
        QVERIFY(items_of<SpotlightItem>(canvas).isEmpty());
        ExportService exporter(canvas);
        QVERIFY(color_near(exporter.export_image(QRectF(0, 0, 64, 64)).pixelColor(4, 60), GRAY));

        draw(canvas, "spotlight", QPointF(8, 8), QPointF(40, 40));
        draw(canvas, "spotlight", QPointF(24, 24), QPointF(56, 56));
        QCOMPARE(items_of<SpotlightItem>(canvas).size(), 2);
        QCOMPARE(items_of<SpotlightCurtain>(canvas).size(), 1);
        QCOMPARE(SpotlightCurtain::find(canvas), SpotlightCurtain::of(canvas));
        const auto image = exporter.export_image(QRectF(0, 0, 64, 64));
        for (const QPoint &inside : {QPoint(30, 30), QPoint(12, 12), QPoint(50, 50)}) QVERIFY(color_near(image.pixelColor(inside), GRAY));
        QVERIFY(color_near(image.pixelColor(4, 60), dimmed(GRAY)));
    }

    // ---- Polyline arrows ----

    void repeatedPointsAreIgnored() {
        const QPen pen(Qt::red, 4);
        PolylineItem plain({{0, 0}, {100, 0}, {100, 50}}, pen, ArrowItem::STYLE_SINGLE);
        PolylineItem repeated({{0, 0}, {0.2, 0}, {100, 0}, {100.3, 0.1}, {100, 50}}, pen, ArrowItem::STYLE_SINGLE);
        QCOMPARE(repeated.path(), plain.path());
        QVERIFY(PolylineItem({{5, 5}}, pen).path().isEmpty());
        QVERIFY(PolylineItem({{5, 5}, {5.1, 5}, {5.2, 5.1}}, pen).path().isEmpty());
        QVERIFY(PolylineItem({}, pen).path().isEmpty());
    }

    void everyArrowStyleMakesAPolylineOutline() {
        QCOMPARE(ArrowItem::STYLES.size(), 10);
        for (const auto &style : ArrowItem::STYLES)
            for (const qreal width : {1., 3., 9., 20.}) {
                PolylineItem item({{10, 10}, {150, 20}, {60, 120}, {200, 150}}, QPen(Qt::red, static_cast<int>(width)), style);
                const auto bounds = item.path().boundingRect();
                QVERIFY2(!item.path().isEmpty(), qPrintable(style));
                QVERIFY2(bounds.adjusted(-.01, -.01, .01, .01).contains(QPointF(200, 150)), qPrintable(style));
                QVERIFY2(bounds.adjusted(-.01, -.01, .01, .01).contains(QPointF(150, 20)), qPrintable(QString("%1 %2").arg(style).arg(width)));
                QVERIFY2(!item.shape().isEmpty(), qPrintable(style));
            }
    }

    void anArrowKeepsItsHeadsWhileAnEndIsDragged() {
        // A swept head's neck lies on the shaft's sides, where joining the two by a boolean operation dropped
        // pieces of the arrow for some angles. Every point of the axis and both barbs stay inside at every angle.
        // A head is 13.2 to a side and reaches back 1.96 times that, but at most 34 % of the length.
        for (int degrees = 0; degrees < 360; ++degrees)
            for (const qreal length : {60., 150.}) {
                const auto half = std::min(13.2, length * .34 / 1.96), depth = half * 1.96;
                const auto a = degrees * std::numbers::pi / 180;
                const QPointF out(std::cos(a), std::sin(a)), side(-out.y(), out.x()), start(300, 300), end = start + out * length;
                const ArrowItem arrow(start, end, QPen(Qt::red, 6), "double");
                const auto path = arrow.path();
                const auto at = QString("%1 degrees, %2 long").arg(degrees).arg(length);
                for (qreal t = 1; t < length - 1; t += 2) QVERIFY2(path.contains(start + out * t), qPrintable(at));
                for (const auto &[tip, back] : {std::pair{end, -out}, std::pair{start, out}})
                    for (const qreal s : {-1., 1.}) QVERIFY2(path.contains(tip + back * (depth * .87) + side * (s * half * .65)), qPrintable(at));
                QCOMPARE(arrow.body().outline.toSubpathPolygons().size(), 1);
            }
    }

    void thePointsCanBeEditedButTwoStay() {
        PolylineItem item({{0, 0}, {40, 0}, {40, 40}}, QPen(Qt::red, 4), ArrowItem::STYLE_LINE);
        const auto before = item.path();
        item.set_point(1, QPointF(80, 0));
        QVERIFY(item.path() != before);
        QCOMPARE(item.points().at(1), QPointF(80, 0));
        item.set_point(7, QPointF(1, 1));
        item.set_point(-1, QPointF(1, 1));
        QCOMPARE(item.points().size(), 3);
        item.insert_point(1, QPointF(20, 20));
        QCOMPARE(item.points(), (QList<QPointF>{{0, 0}, {20, 20}, {80, 0}, {40, 40}}));
        item.insert_point(99, QPointF(1, 2));
        QCOMPARE(item.points().last(), QPointF(1, 2));
        item.remove_point(4);
        item.remove_point(9);
        QCOMPARE(item.points().size(), 4);
        item.remove_point(1);
        item.remove_point(1);
        QCOMPARE(item.points(), (QList<QPointF>{{0, 0}, {40, 40}}));
        item.remove_point(0);
        QCOMPARE(item.points().size(), 2);
        item.set_points({{0, 0}, {30, 0}});
        QVERIFY(item.path().boundingRect().right() > 29);
    }

    void aCopiedArrowKeepsAScaledWidth() {
        ArrowItem arrow({0, 0}, {100, 0}, QPen(Qt::red, 3));
        PolylineItem polyline({{0, 0}, {100, 0}, {100, 100}}, QPen(Qt::red, 3));
        for (ArrowStyledItem *item : std::initializer_list<ArrowStyledItem *>{&arrow, &polyline}) {
            item->scale_stroke_width(1.25);
            QCOMPARE(item->base_width, 3.75);
            std::unique_ptr<QGraphicsItem> copy(clone_graphics_item(item));
            auto *styled = dynamic_cast<ArrowStyledItem *>(copy.get());
            QVERIFY(styled);
            QCOMPARE(styled->base_width, 3.75);
            QCOMPARE(styled->path(), item->path());
        }
    }

private:
    // One annotation of every kind, each with settings that are not the defaults.
    static std::vector<std::unique_ptr<QGraphicsItem>> samples(QGraphicsScene *scene) {
        std::vector<std::unique_ptr<QGraphicsItem>> items;
        QPainterPath path({20, 20});
        path.lineTo(60, 90);
        path.cubicTo({80, 20}, {110, 130}, {150, 60});
        QPen dashed(QColor(200, 30, 30, 160), 5.5);
        apply_line_style(dashed, "dashed_dense");
        items.emplace_back(new StrokeItem(path, dashed));
        items.emplace_back(new StrokeItem(path, QPen(QColor("#FFFF00"), 14), true));
        items.emplace_back(new LineItem({20, 30}, {140, 90}, dashed));
        items.emplace_back(new LineItem({20, 30}, {140, 90}, QPen(QColor("#FFFF00"), 14), true));
        items.emplace_back(new RectItem({20, 30, 90, 50}, dashed, 12));
        auto *marker = new RectItem({20, 30, 90, 50}, QPen(QColor("#80FFFF00"), 2));
        marker->setBrush(QColor("#80FFFF00"));
        marker->is_highlighter = marker->is_highlighter_rect = true;
        marker->setZValue(10);
        items.emplace_back(marker);
        items.emplace_back(new EllipseItem({20, 30, 90, 50}, dashed));
        auto *arrow = new ArrowItem({20, 30}, {140, 100}, QPen(QColor(0, 90, 200, 200), 4), ArrowItem::STYLE_HOLLOW);
        arrow->scale_stroke_width(1.3);
        arrow->set_control_point({90, 20});
        arrow->set_bend_point(0, {50, 90});
        items.emplace_back(arrow);
        auto *polyline = new PolylineItem({{20, 30}, {80, 100}, {140, 40}}, QPen(QColor(0, 90, 200), 4), ArrowItem::STYLE_DOUBLE);
        polyline->scale_stroke_width(1.3);
        items.emplace_back(polyline);
        QFont font("Arial", 15);
        font.setBold(true);
        font.setUnderline(true);
        auto *text = new TextItem("two words\nand more", {30, 30}, font, QColor(10, 120, 10, 220), false);
        text->setTextWidth(70);
        text->set_outline(true, QColor("#FFAA00"), .12);
        text->set_shadow(true, QColor("#99000000"));
        text->set_background(true, QColor("#40FF0000"));
        items.emplace_back(text);
        auto *number = new NumberItem(7, {70, 60}, 16.5, QColor(90, 0, 160, 230), NumberItem::STYLE_HOLLOW_BG);
        number->number_order = 4;
        number->set_arrow_tip(QPointF(60, 30));
        number->toggle_arrow();
        number->set_label("tag", QPointF(-30, 34));
        number->apply_extras_state({{"label_size", 4}, {"label_guide", true}, {"label_outline", true}});
        items.emplace_back(number);
        const auto ink = BackgroundItem::reduce_image(striped(), 12);
        items.emplace_back(new MosaicItem(path, 18, 12, ink, QRectF(0, 0, 200, 160), false, MosaicKind::Blur));
        QPainterPath box;
        box.addRect(20, 30, 90, 50);
        items.emplace_back(new MosaicItem(box, 1, 12, ink, QRectF(0, 0, 200, 160), true));
        auto *hole = new SpotlightItem({20, 30, 90, 50}, 9);
        SpotlightCurtain::of(scene)->setOpacity(.45);
        items.emplace_back(hole);
        return items;
    }
    static QImage striped() {
        QImage image(200, 160, QImage::Format_ARGB32_Premultiplied);
        image.fill(WHITE);
        QPainter painter(&image);
        for (int x = 0; x < 200; x += 20) painter.fillRect(x, 0, 9, 160, QColor(x, 200 - x, 120));
        return image;
    }
    static QImage picture_of(QGraphicsScene &scene) {
        QImage image = striped();
        QPainter painter(&image);
        scene.render(&painter, QRectF(0, 0, 200, 160), QRectF(0, 0, 200, 160));
        return image;
    }

private slots:
    void everyAnnotationSurvivesBeingWrittenDown() {
        std::set<QString> kinds;
        QGraphicsScene holder(0, 0, 200, 160);
        for (auto &sample : samples(&holder)) {
            QGraphicsScene first(0, 0, 200, 160), second(0, 0, 200, 160);
            auto *item = sample.release();
            first.addItem(item);
            if (dynamic_cast<SpotlightItem *>(item)) SpotlightCurtain::of(&first)->setOpacity(.45);
            item->setTransformOriginPoint(60, 50);
            item->setRotation(20);
            item->setScale(.9);
            item->setTransform(QTransform::fromScale(1.2, .8));
            item->moveBy(8, 5);
            item->setOpacity(.8);
            item->setZValue(item->zValue() + 1);
            const auto record = record_item(item);
            QVERIFY(record);
            kinds.insert(record->kind);
            // By way of a file.
            const auto read = records_from_bytes(records_to_bytes({*record}, first.sceneRect()));
            QVERIFY(read);
            QCOMPARE(read->size(), 1);
            QVERIFY2(read->first() == *record, qPrintable(record->kind));
            auto *copy = create_item(read->first());
            QVERIFY(copy);
            place_item(copy, read->first());
            second.addItem(copy);
            const auto expected = picture_of(first);
            QVERIFY2(expected != striped(), qPrintable(record->kind));
            QVERIFY2(picture_of(second) == expected, qPrintable(record->kind));
            // Nothing is left out: writing the copy down gives the same values.
            const auto again = record_item(copy);
            QCOMPARE(again->kind, record->kind);
            QCOMPARE(again->values, record->values);
        }
        QCOMPARE(kinds.size(), size_t(AnnotationKind::Polyline) + 1);
    }

    // The ink of a pin made from a capture is the whole screen's, for each of its mosaics.
    void mosaicsShareTheInkInAFileAndOnlyWhatShowsIsKept() {
        const QRectF shown(0, 0, 200, 160), screen(-630, -410, 1920, 1080);
        QImage picture(1920, 1080, QImage::Format_RGB32);
        for (int y = 0; y < picture.height(); ++y)
            for (int x = 0; x < picture.width(); ++x) picture.setPixel(x, y, qRgb(x * 7 % 256, y * 5 % 256, (x + y) % 256));
        const auto ink = BackgroundItem::reduce_image(picture, 8);
        QPainterPath box;
        box.addRect(-20, 30, 120, 90);
        QPainterPath corner;
        corner.addRect(150, 100, 80, 80);
        QGraphicsScene first(shown), second(shown);
        QList<ItemRecord> records;
        for (const auto &path : {box, corner}) {
            auto *item = new MosaicItem(path, 1, 8, ink, screen, true, records.isEmpty() ? MosaicKind::Pixelate : MosaicKind::Blur);
            first.addItem(item);
            records.append(*record_item(item));
        }
        const auto read = records_from_bytes(records_to_bytes(records, shown));
        QVERIFY(read);
        QCOMPARE(read->size(), 2);
        QCOMPARE((*read)[0].reduced_image.cacheKey(), (*read)[1].reduced_image.cacheKey());
        QVERIFY(read->first().reduced_image.width() < 40);
        for (const auto &record : *read) {
            auto *copy = create_item(record);
            place_item(copy, record);
            second.addItem(copy);
        }
        const auto expected = picture_of(first);
        QVERIFY(expected != striped());
        QCOMPARE(picture_of(second), expected);
    }

    void aFileThatIsNotWholeGivesNoRecordsAndAnUnknownKindIsLeftOut() {
        const RectItem rect({20, 30, 90, 50}, QPen(Qt::red, 3));
        auto odd = *record_item(&rect);
        odd.kind = "Hologram";
        auto incomplete = *record_item(&rect);
        incomplete.values.remove("pen");
        const auto bytes = records_to_bytes({odd, *record_item(&rect), incomplete}, {0, 0, 200, 160});
        const auto read = records_from_bytes(bytes);
        QVERIFY(read);
        QCOMPARE(read->size(), 1);
        QCOMPARE(read->first(), *record_item(&rect));
        for (const qsizetype size : {qsizetype(0), qsizetype(1), bytes.size() / 2, bytes.size() - 1}) QVERIFY(!records_from_bytes(bytes.left(size)));
        auto later = bytes;
        later[0] = 99;
        QVERIFY(!records_from_bytes(later));
    }

    void aWatermarkKeepsTheMomentItWasMade() {
        const WatermarkItem mark("on $yyyy-MM-dd$", diamond_style(), NOW);
        const auto read = record_item(&mark);
        QVERIFY(read);
        QGraphicsScene scene;
        const std::unique_ptr<QGraphicsItem> item(create_item(*read));
        const auto *copy = dynamic_cast<WatermarkItem *>(item.get());
        QVERIFY(copy);
        QCOMPARE(copy->text(), QString("on 2026-10-11"));
        QCOMPARE(copy->template_text(), mark.template_text());
        QCOMPARE(copy->style(), mark.style());
    }

    // ---- Mosaic ----

    // A grey screenshot with a red square that a smart-erase box covers.
    static QImage square_on_grey() {
        auto image = blank(160, 120, GRAY);
        QPainter painter(&image);
        painter.fillRect(QRect(60, 40, 30, 20), QColor(220, 30, 30));
        return image;
    }

    void smartEraseExportsTheRebuiltBackgroundBeforeTheWorkerRuns() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}, {"style", MosaicTool::STYLE_SMART_ERASE}});
        auto *canvas = scene(QRectF(0, 0, 160, 120), square_on_grey());
        draw(canvas, "mosaic", QPointF(52, 32), QPointF(98, 68));
        const auto mosaics = items_of<MosaicItem>(canvas);
        QCOMPARE(mosaics.size(), 1);
        QCOMPARE(mosaics.first()->kind(), MosaicKind::SmartErase);
        // No event loop has run, so only the export itself can have rebuilt the pixels.
        QVERIFY(!mosaics.first()->smart_erase_fill()->ready());
        const auto image = ExportService(canvas).export_image(QRectF(0, 0, 160, 120));
        for (const QPoint p : {QPoint(60, 40), QPoint(75, 50), QPoint(89, 59)})
            QVERIFY2(color_near(image.pixelColor(p), GRAY), qPrintable(QString("%1,%2 is %3").arg(p.x()).arg(p.y()).arg(image.pixelColor(p).name())));
        QVERIFY(color_near(image.pixelColor(20, 20), GRAY));
        QVERIFY(mosaics.first()->smart_erase_fill()->ready());
    }

    void smartEraseRebuildsAfterTheItemMoves() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}, {"style", MosaicTool::STYLE_SMART_ERASE}});
        auto *canvas = scene(QRectF(0, 0, 160, 120), square_on_grey());
        draw(canvas, "mosaic", QPointF(52, 32), QPointF(98, 68));
        auto *item = items_of<MosaicItem>(canvas).first();
        QTRY_VERIFY(item->smart_erase_fill()->ready());
        QVERIFY(item->smart_erase_fill()->patch().has_value());
        // Down off the square: the square shows again, the box now covers plain grey.
        item->setPos(0, 30);
        QVERIFY(!item->smart_erase_fill()->ready());
        QTRY_VERIFY(item->smart_erase_fill()->ready());
        const auto image = ExportService(canvas).export_image(QRectF(0, 0, 160, 120));
        QVERIFY(color_near(image.pixelColor(75, 50), QColor(220, 30, 30)));
        QVERIFY(color_near(image.pixelColor(75, 80), GRAY));
    }

    void anUndoneSmartEraseKeepsNoPixelsAndRebuildsOnRedo() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}, {"style", MosaicTool::STYLE_SMART_ERASE}});
        auto *canvas = scene(QRectF(0, 0, 160, 120), square_on_grey());
        draw(canvas, "mosaic", QPointF(52, 32), QPointF(98, 68));
        auto *item = items_of<MosaicItem>(canvas).first();
        QTRY_VERIFY(item->smart_erase_fill()->ready());
        canvas->undo_stack->undo();
        QVERIFY(!item->scene());
        QVERIFY(!item->smart_erase_fill()->ready());
        QVERIFY(!item->smart_erase_fill()->patch().has_value());
        // The square shows again.
        QVERIFY(color_near(ExportService(canvas).export_image(QRectF(0, 0, 160, 120)).pixelColor(75, 50), QColor(220, 30, 30)));
        canvas->undo_stack->redo();
        QCOMPARE(item->scene(), canvas);
        QTRY_VERIFY(item->smart_erase_fill()->ready());
        QVERIFY(color_near(ExportService(canvas).export_image(QRectF(0, 0, 160, 120)).pixelColor(75, 50), GRAY));
    }

    void theEraserRemovesAndRestoresMosaicAndShapes() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_FREEHAND}, {"style", MosaicTool::STYLE_PIXELATE}});
        auto *canvas = scene(QRectF(0, 0, 64, 64), gradient());
        draw(canvas, "mosaic", QPointF(10, 10), QPointF(50, 12));
        auto *rect = new RectItem(QRectF(5, 5, 50, 10), QPen(QColor("red"), 3));
        canvas->addItem(rect);
        canvas->undo_stack->push(new AddItemCommand(canvas, ItemReference(rect)));
        QCOMPARE(items_of<MosaicItem>(canvas).size(), 1);
        draw(canvas, "eraser", QPointF(30, 11), QPointF(30, 11));
        // One click takes everything under it, as one step.
        QVERIFY(items_of<MosaicItem>(canvas).isEmpty());
        QVERIFY(!rect->scene());
        canvas->undo_stack->undo();
        QCOMPARE(items_of<MosaicItem>(canvas).size(), 1);
        QCOMPARE(rect->scene(), canvas);
        // Mosaic stays below normal annotations.
        QVERIFY(items_of<MosaicItem>(canvas).first()->zValue() < rect->zValue());
    }

    // ---- A screen with two pixels per coordinate ----

    // Every pixel says where it is.
    static QImage dense_screen(int width, int height) {
        QImage image(width, height, QImage::Format_RGB32);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) image.setPixel(x, y, qRgb(x, y, 90));
        image.setDevicePixelRatio(2);
        return image;
    }

    void aDenseScreenIsExportedPixelForPixel() {
        const auto screen = dense_screen(128, 96);
        CanvasScene canvas(screen, QRectF(100, 50, 64, 48), true);
        ExportService exporter(&canvas);
        QList<std::pair<QSize, qreal>> hooked;
        exporter.export_hooks.add([&](const QImage &image, const QRectF &) {
            hooked.append({image.size(), image.devicePixelRatio()});
            return image;
        });
        // 10 and 12 coordinates into the screen, 20 by 15 of them: pixels (20, 24) to (59, 53).
        const QRectF selection(110, 62, 20, 15);
        for (const auto &image : {exporter.export_image(selection), exporter.export_base_image_only(selection)}) {
            QCOMPARE(image.size(), QSize(40, 30));
            const auto pixels = image.convertToFormat(QImage::Format_RGB32);
            QCOMPARE(pixels.pixel(0, 0), qRgb(20, 24, 90));
            QCOMPARE(pixels.pixel(1, 0), qRgb(21, 24, 90));
            QCOMPARE(pixels.pixel(39, 29), qRgb(59, 53, 90));
            // Files and the clipboard count pixels; 144 dots per inch tells viewers it was half that large on screen.
            QCOMPARE(image.devicePixelRatio(), 1.0);
            QCOMPARE(qRound(image.dotsPerMeterX() * 0.0254), 144);
            QCOMPARE(qRound(image.dotsPerMeterY() * 0.0254), 144);
        }
        QCOMPARE(hooked, (QList<std::pair<QSize, qreal>>{{QSize(40, 30), 2.0}}));
    }

    void aWatermarkOnADenseScreenLooksTheSameHoweverItIsApplied() {
        auto screen = blank(640, 400);
        screen.setDevicePixelRatio(2);
        CanvasScene canvas(screen, QRectF(0, 0, 320, 200), true);
        canvas.selection_model->initialize_confirmed_rect(QRectF(40, 20, 240, 160));
        auto *item = WatermarkTool::add(&canvas);
        QVERIFY(item);
        const auto exported = ExportService(&canvas).export_image(QRectF(40, 20, 240, 160));
        QCOMPARE(exported.size(), QSize(480, 320));
        QVERIFY(inked(exported) > 0);
        auto piece = screen.copy(80, 40, 480, 320);
        piece.setDevicePixelRatio(2);
        auto direct = apply_watermark(piece, item->text(), item->style());
        QCOMPARE(direct.devicePixelRatio(), 2.0);
        direct.setDevicePixelRatio(1);
        QCOMPARE(direct.convertToFormat(QImage::Format_ARGB32), exported.convertToFormat(QImage::Format_ARGB32));
    }

    void mosaicBlocksKeepTheirSizeOnADenseScreen() {
        CanvasScene canvas(dense_screen(128, 96), QRectF(0, 0, 64, 48), true);
        // 8 coordinates are 16 pixels: 8 by 6 blocks and the edge pixels around them.
        const auto reduced = canvas.background->reduced_image(8);
        QCOMPARE(reduced.size(), QSize(10, 8));
        // The mean of columns and rows 0 to 15.
        QVERIFY(color_near(reduced.pixelColor(1, 1), QColor(8, 8, 90)));
        QVERIFY(color_near(reduced.pixelColor(8, 6), QColor(120, 88, 90)));
    }
};

QTEST_MAIN(CanvasItemTests)
#include "test_canvas_items.moc"
