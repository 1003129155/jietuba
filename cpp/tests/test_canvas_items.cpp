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

QList<int> inked_rows(const QImage &image) {
    QList<int> rows;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (image.pixelColor(x, y) != WHITE) {
                rows.append(y);
                break;
            }
    return rows;
}

QImage paint(const QRectF &rect, const WatermarkStyle &style, const QString &text = "WATERMARK", const QRectF &exposed = QRectF(),
             const std::optional<QRectF> &clip = std::nullopt, QImage image = blank()) {
    QPainter painter(&image);
    if (clip) painter.setClipRect(*clip);
    paint_watermark(&painter, rect, text, style, exposed);
    painter.end();
    return image;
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

// Handle centres sit on the selection border: corners and edge midpoints.
QMap<int, QPointF> handle_positions(const QRectF &rect) {
    return {{SelectionItem::HANDLE_TOP_LEFT, rect.topLeft()}, {SelectionItem::HANDLE_TOP, QPointF(rect.center().x(), rect.top())},
            {SelectionItem::HANDLE_TOP_RIGHT, rect.topRight()}, {SelectionItem::HANDLE_LEFT, QPointF(rect.left(), rect.center().y())},
            {SelectionItem::HANDLE_RIGHT, QPointF(rect.right(), rect.center().y())}, {SelectionItem::HANDLE_BOTTOM_LEFT, rect.bottomLeft()},
            {SelectionItem::HANDLE_BOTTOM, QPointF(rect.center().x(), rect.bottom())}, {SelectionItem::HANDLE_BOTTOM_RIGHT, rect.bottomRight()}};
}

const QMap<int, QPoint> OUTWARD = {{SelectionItem::HANDLE_TOP_LEFT, {-1, -1}}, {SelectionItem::HANDLE_TOP, {0, -1}}, {SelectionItem::HANDLE_TOP_RIGHT, {1, -1}},
                                   {SelectionItem::HANDLE_LEFT, {-1, 0}}, {SelectionItem::HANDLE_RIGHT, {1, 0}}, {SelectionItem::HANDLE_BOTTOM_LEFT, {-1, 1}},
                                   {SelectionItem::HANDLE_BOTTOM, {0, 1}}, {SelectionItem::HANDLE_BOTTOM_RIGHT, {1, 1}}};

Qt::CursorShape cursor_for(int handle) {
    switch (handle) {
    case SelectionItem::HANDLE_TOP_LEFT: case SelectionItem::HANDLE_BOTTOM_RIGHT: return Qt::SizeFDiagCursor;
    case SelectionItem::HANDLE_TOP_RIGHT: case SelectionItem::HANDLE_BOTTOM_LEFT: return Qt::SizeBDiagCursor;
    case SelectionItem::HANDLE_TOP: case SelectionItem::HANDLE_BOTTOM: return Qt::SizeVerCursor;
    case SelectionItem::HANDLE_LEFT: case SelectionItem::HANDLE_RIGHT: return Qt::SizeHorCursor;
    default: return Qt::SizeAllCursor;
    }
}

bool is_theme_color(const QImage &image, double x, double y) { return image.pixelColor(int(x), int(y)).name() == get_theme().theme_color().name(); }

int white_pixels_around(const QImage &image, const QPointF &pos, int box = 10) {
    int count = 0;
    for (int dx = -box; dx <= box; ++dx)
        for (int dy = -box; dy <= box; ++dy) {
            const int x = int(pos.x()) + dx, y = int(pos.y()) + dy;
            if (image.rect().contains(x, y) && image.pixelColor(x, y) == WHITE) ++count;
        }
    return count;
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

    QImage render_selection() {
        QImage image(400, 300, QImage::Format_ARGB32);
        image.fill(0xFF000000);
        QPainter painter(&image);
        selection_->render(&painter);
        painter.end();
        return image;
    }

    std::set<int> drawn_handles() {
        get_theme().set_selection_border_width(1);
        get_theme().set_selection_handle_size(ThemeManager::HANDLE_SIZE_MEDIUM);
        const auto image = render_selection();
        std::set<int> drawn;
        const auto positions = handle_positions(SEL);
        for (auto it = positions.begin(); it != positions.end(); ++it)
            if (is_theme_color(image, it.value().x() + OUTWARD[it.key()].x() * 4, it.value().y() + OUTWARD[it.key()].y() * 4)) drawn.insert(it.key());
        return drawn;
    }

    void set_selection(QRectF rect) { model_->set_rect(rect); }

    void hover(const QPointF &pos) {
        QGraphicsSceneHoverEvent event(QEvent::GraphicsSceneHoverMove);
        event.setScenePos(pos);
        event.setPos(selection_->mapFromScene(pos));
        selection_scene_->sendEvent(selection_, &event);
    }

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
        QVERIFY(QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/arial.ttf")) >= 0);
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

    void borderWidthFollowsTheSetting_data() {
        QTest::addColumn<int>("width");
        for (int width : {1, 4, 10}) QTest::addRow("%d", width) << width;
    }

    void borderWidthFollowsTheSetting() {
        QFETCH(int, width);
        get_theme().set_selection_border_width(width);
        QCOMPARE(selection_->border_width(), width);
        const auto image = render_selection();
        const int y = int(SEL.top()) + 20;
        const int left = int(SEL.left());
        QList<int> run;
        for (int x = left - width; x < left + width; ++x)
            if (is_theme_color(image, x, y)) run.append(x);
        QCOMPARE(run.size(), width);
        QCOMPARE(run.first(), left - width / 2);
    }

    void appearanceSettingsAreClampedOrFallBack() {
        auto &theme = get_theme();
        theme.set_selection_border_width(999);
        QCOMPARE(theme.selection_border_width(), ThemeManager::BORDER_WIDTH_OPTIONS.back());
        theme.set_selection_border_width(0);
        QCOMPARE(theme.selection_border_width(), ThemeManager::BORDER_WIDTH_OPTIONS.front());
        theme.set_selection_border_width(QString("not a number"));
        QCOMPARE(theme.selection_border_width(), ThemeManager::DEFAULT_BORDER_WIDTH);
        theme.set_selection_handle_size("huge");
        QCOMPARE(theme.selection_handle_size(), ThemeManager::DEFAULT_HANDLE_SIZE);
        theme.set_selection_handle_style("round");
        QCOMPARE(theme.selection_handle_style(), ThemeManager::HANDLES_ALL);
        // Diameter and ring grow together.
        int previous_diameter = 0, previous_ring = 0;
        for (const auto &size : ThemeManager::HANDLE_SIZE_OPTIONS) {
            theme.set_selection_handle_size(size);
            QVERIFY(theme.selection_handle_diameter() > previous_diameter);
            QVERIFY(theme.selection_handle_ring_width() >= previous_ring);
            QCOMPARE(selection_->handle_size(), theme.selection_handle_diameter());
            previous_diameter = theme.selection_handle_diameter();
            previous_ring = theme.selection_handle_ring_width();
        }
    }

    void largerHandlesDrawMoreWhite() {
        auto &theme = get_theme();
        theme.set_selection_border_width(1);
        theme.set_selection_handle_size(ThemeManager::HANDLE_SIZE_SMALL);
        const int small = white_pixels_around(render_selection(), SEL.topLeft());
        theme.set_selection_handle_size(ThemeManager::HANDLE_SIZE_LARGE);
        const int large = white_pixels_around(render_selection(), SEL.topLeft());
        QVERIFY(large > small);
    }

    void handleStylesDrawEightFourOrNone() {
        get_theme().set_selection_handle_style(ThemeManager::HANDLES_ALL);
        QCOMPARE(drawn_handles().size(), size_t(8));
        get_theme().set_selection_handle_style(ThemeManager::HANDLES_CORNERS);
        QCOMPARE(drawn_handles(), (std::set<int>{SelectionItem::HANDLE_TOP_LEFT, SelectionItem::HANDLE_TOP_RIGHT, SelectionItem::HANDLE_BOTTOM_LEFT,
                                                 SelectionItem::HANDLE_BOTTOM_RIGHT}));
        get_theme().set_selection_handle_style(ThemeManager::HANDLES_NONE);
        QVERIFY(drawn_handles().empty());
        // The rounded preview skips corners; with corners only nothing is left.
        get_theme().set_selection_handle_style(ThemeManager::HANDLES_CORNERS);
        QImage image(400, 300, QImage::Format_ARGB32);
        image.fill(0xFF000000);
        QPainter painter(&image);
        selection_->draw_handles(&painter, SEL, true);
        painter.end();
        const auto positions = handle_positions(SEL);
        for (auto it = positions.begin(); it != positions.end(); ++it)
            QVERIFY(!is_theme_color(image, it.value().x() + OUTWARD[it.key()].x() * 4, it.value().y() + OUTWARD[it.key()].y() * 4));
    }

    void crowdedSelectionsHideTheirHandles() {
        auto &theme = get_theme();
        theme.set_selection_handle_style(ThemeManager::HANDLES_ALL);
        theme.set_selection_handle_size(ThemeManager::HANDLE_SIZE_SMALL);
        theme.set_selection_border_width(1);
        const QRectF flat(SEL.left(), SEL.top(), 160, 24);
        set_selection(flat);
        QVERIFY(!selection_->handles_visible());
        const auto image = render_selection();
        for (const auto &pos : handle_positions(flat)) QCOMPARE(white_pixels_around(image, pos), 0);
        // The border is still drawn.
        QVERIFY(is_theme_color(image, flat.center().x(), flat.top()));
        // The threshold follows the handle size.
        set_selection(QRectF(SEL.left(), SEL.top(), 160, 36));
        QVERIFY(selection_->handles_visible());
        theme.set_selection_handle_size(ThemeManager::HANDLE_SIZE_LARGE);
        QVERIFY(!selection_->handles_visible());
        // Corners only leave one handle fewer per side, so they fit a smaller selection.
        theme.set_selection_handle_size(ThemeManager::HANDLE_SIZE_SMALL);
        set_selection(QRectF(SEL.left(), SEL.top(), 160, 20));
        QVERIFY(!selection_->handles_visible());
        theme.set_selection_handle_style(ThemeManager::HANDLES_CORNERS);
        QVERIFY(selection_->handles_visible());
        // Handles are hidden while dragging and before the selection is confirmed.
        set_selection(SEL);
        model_->start_dragging();
        QVERIFY(!selection_->handles_visible());
        model_->stop_dragging();
        QVERIFY(selection_->handles_visible());
    }

    void everyHandleStaysDraggableWhateverIsDrawn() {
        for (const auto &style : ThemeManager::HANDLE_STYLE_OPTIONS) {
            get_theme().set_selection_handle_style(style);
            for (const QRectF &rect : {SEL, QRectF(SEL.left(), SEL.top(), 160, 24)}) {
                set_selection(rect);
                const auto positions = handle_positions(rect);
                for (auto it = positions.begin(); it != positions.end(); ++it) {
                    hover(it.value());
                    QVERIFY2(selection_->cursor().shape() == cursor_for(it.key()), qPrintable(QString("%1 %2").arg(style).arg(it.key())));
                }
            }
        }
        set_selection(SEL);
        hover(SEL.center());
        QCOMPARE(selection_->cursor().shape(), Qt::SizeAllCursor);
        hover(QPointF(10, 10));
        QCOMPARE(selection_->cursor().shape(), Qt::ArrowCursor);
    }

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

    void textUnderTheSelectionKeepsItsOwnCursor() {
        auto *text = new QGraphicsTextItem("text");
        text->setPos(SEL.center());
        selection_scene_->addItem(text);
        hover(SEL.center() + QPointF(5, 5));
        QCOMPARE(selection_->cursor().shape(), Qt::ArrowCursor);
        QVERIFY(!selection_->hasCursor());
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

    void watermarkStyleIsClamped() {
        const auto style = WatermarkStyle::from_values({{"color", "nope"}, {"font_size", 1000}, {"opacity", 3}, {"layout", "spiral"},
                                                        {"spacing", -5}, {"angle", 400}, {"font_family", QVariant()},
                                                        {"diamond_angle", -400}, {"line_style", "wavy"}});
        QCOMPARE(style.color, WatermarkStyle().color);
        QCOMPARE(style.font_size, MAX_FONT_SIZE);
        QCOMPARE(style.opacity, 1.0);
        QCOMPARE(style.layout, LAYOUT_TILE);
        QCOMPARE(style.spacing, MIN_SPACING);
        QCOMPARE(style.angle, MAX_ANGLE);
        QCOMPARE(style.font_family, QString());
        QCOMPARE(style.diamond_angle, MIN_ANGLE);
        QCOMPARE(style.line_style, LINE_SOLID);
        QVERIFY(style == style.normalized());
        QCOMPARE(watermark_font(ink_style()).pixelSize(), 16);
        auto arial = ink_style();
        arial.font_family = "Arial";
        QCOMPARE(watermark_font(arial).family(), QString("Arial"));
        QVERIFY(arial.with_changes({{"angle", 10}}).angle == 10);
        QVERIFY(arial != arial.with_changes({{"angle", 10}}));
    }

    void drawingOnlyExposedTilesMatchesDrawingEverything_data() {
        QTest::addColumn<QString>("text");
        QTest::newRow("one line") << "WATERMARK";
        QTest::newRow("two lines") << "LINE ONE\nTWO";
    }

    void drawingOnlyExposedTilesMatchesDrawingEverything() {
        QFETCH(QString, text);
        const QRectF rect(13, 7, 290, 181);
        const auto whole = paint(rect, ink_style(), text);
        QImage pieces = blank();
        const int step = 37;
        for (int x = 0; x < 320; x += step)
            for (int y = 0; y < 200; y += step) {
                const QRectF piece(x, y, step, step);
                pieces = paint(rect, ink_style(), text, piece, piece, pieces);
            }
        QCOMPARE(pieces, whole);
        QVERIFY(inked(whole) > 0);
    }

    void tilePlacementFollowsSpacingAngleAndExposure() {
        WatermarkStyle style;
        style.font_size = 24;
        const QRectF screen(0, 0, 2560, 1440);
        const auto everything = watermark_placements(screen, "2026-10-11 14:30", style);
        const auto nearby = watermark_placements(screen, "2026-10-11 14:30", style, QRectF(1000, 600, 400, 300));
        QVERIFY(!nearby.empty() && nearby.size() <= everything.size() / 4);
        QList<size_t> counts;
        for (int spacing : {0, 40, 100}) counts.append(watermark_placements(QRectF(0, 0, 1600, 900), "MARK", ink_style().with_changes({{"spacing", spacing}})).size());
        QVERIFY(counts[0] > counts[1] && counts[1] > counts[2] && counts[2] > 0);
        for (const auto &[centre, angle] : watermark_placements(QRectF(0, 0, 400, 300), "MARK", ink_style().with_changes({{"angle", 15}}))) QCOMPARE(angle, 15.0);
        QCOMPARE(watermark_placements(QRectF(0, 0, 400, 300), "MARK", ink_style().with_changes({{"layout", "center"}, {"angle", 15}})).front().second, 0.0);
        // Tiles never spill outside the rect.
        const QRectF small(60, 40, 120, 80);
        const auto image = paint(small, ink_style());
        QVERIFY(inked(image, small.toRect()) > 0);
        QCOMPARE(inked(image), inked(image, small.toRect()));
    }

    void eachPositionLandsInItsPartOfTheSelection() {
        const QRectF rect(20, 10, 280, 180);
        for (const auto &[layout, anchor] : watermark_anchors()) {
            const auto style = ink_style().with_changes({{"layout", layout}});
            const auto image = paint(rect, style, "MARK");
            QVERIFY2(inked(image) == inked(image, rect.toRect()) && inked(image) > 0, qPrintable(layout));
            const auto placements = watermark_placements(rect, "MARK", style);
            QCOMPARE(placements.size(), size_t(1));
            const auto centre = placements.front().first;
            const double thirds[2] = {(centre.x() - rect.left()) / rect.width(), (centre.y() - rect.top()) / rect.height()};
            const double anchors[2] = {anchor.x(), anchor.y()};
            for (int i = 0; i < 2; ++i) {
                const bool ok = anchors[i] == 0.0 ? thirds[i] < 1.0 / 3 : anchors[i] == 1.0 ? thirds[i] > 2.0 / 3 : (thirds[i] >= 1.0 / 3 && thirds[i] <= 2.0 / 3);
                QVERIFY2(ok, qPrintable(layout));
            }
        }
        QVERIFY(watermark_layouts().contains(LAYOUT_TILE));
        QVERIFY(watermark_layouts().contains(LAYOUT_CENTER));
    }

    // 序号旁的文字改字号，中线仍在原来的位置。
    void aNumberLabelStaysCentredWhenItsSizeChanges() {
        NumberItem number(1, {}, 10, Qt::red);
        number.set_label("tag", QPointF(30, 20));
        const auto middle = [&number] { return number.label()->pos().y() + number.label()->QGraphicsTextItem::boundingRect().height() / 2; };
        QCOMPARE(middle(), 20.0);
        for (const int level : {0, 4}) {
            number.apply_extras_state({{"label_size", level}});
            QCOMPARE(middle(), 20.0);
        }
    }

    void multilineAndNarrowSelectionsStayCentred() {
        const QRectF rect(0, 0, 320, 200);
        const auto style = ink_style().with_changes({{"layout", "center"}});
        const auto one = inked_rows(paint(rect, style, "LINE"));
        const auto two = inked_rows(paint(rect, style, "LINE\nLINE"));
        QVERIFY(two.last() - two.first() > 1.6 * (one.last() - one.first()));
        const QRectF narrow(100, 100, 20, 20);
        const auto placements = watermark_placements(narrow, "A VERY LONG WATERMARK", ink_style().with_changes({{"layout", "top_left"}}));
        QCOMPARE(placements.front().first, narrow.center());
    }

    // ---- Diamond grid ----

    void drawingOnlyExposedPartOfDiamondMatchesDrawingEverything_data() {
        QTest::addColumn<QString>("line_style");
        QTest::addColumn<int>("angle");
        for (const QString &line : {QString("solid"), QString("dash"), QString("none")})
            for (const int angle : {0, -30}) QTest::newRow(qPrintable(QString("%1 %2").arg(line).arg(angle))) << line << angle;
    }

    void drawingOnlyExposedPartOfDiamondMatchesDrawingEverything() {
        QFETCH(QString, line_style);
        QFETCH(int, angle);
        const QRectF rect(13, 7, 290, 181);
        const auto style = diamond_style().with_changes({{"line_style", line_style}, {"diamond_angle", angle}});
        const auto whole = paint(rect, style);
        QImage pieces = blank();
        const int step = 23;
        for (int x = 0; x < 320; x += step)
            for (int y = 0; y < 200; y += step) {
                const QRectF piece(x, y, step, step);
                pieces = paint(rect, style, "WATERMARK", piece, piece, pieces);
            }
        QCOMPARE(pieces, whole);
        QVERIFY(inked(whole) > 0);
    }

    void diamondSizeFollowsSpacingAndFontSizeButNotTheAngle() {
        const auto cell = [](const WatermarkStyle &style) { return watermark_diamond_cell("MARK", style); };
        const double tight = cell(diamond_style().with_changes({{"spacing", 0}}));
        const double normal = cell(diamond_style());
        const double loose = cell(diamond_style().with_changes({{"spacing", 100}}));
        QVERIFY(tight < normal && normal < loose);
        QCOMPARE(cell(diamond_style().with_changes({{"diamond_angle", 33}})), normal);
        QVERIFY(std::abs(cell(diamond_style().with_changes({{"font_size", 2 * diamond_style().font_size}})) - 2 * normal) < 0.15 * 2 * normal);
    }

    void diamondTextsNeverOverlapEvenAtZeroSpacing_data() {
        QTest::addColumn<QString>("text");
        QTest::newRow("one line") << "WATERMARK";
        QTest::newRow("two lines") << "LINE ONE\nTWO";
        QTest::newRow("one letter") << "I";
    }

    void diamondTextsNeverOverlapEvenAtZeroSpacing() {
        QFETCH(QString, text);
        const auto style = diamond_style().with_changes({{"spacing", 0}});
        const auto size = watermark_text_size(text, style);
        const auto placements = watermark_placements(QRectF(0, 0, 600, 400), text, style);
        QVERIFY(placements.size() > 4);
        for (size_t i = 0; i < placements.size(); ++i)
            for (size_t j = i + 1; j < placements.size(); ++j) {
                const auto first = placements[i].first, second = placements[j].first;
                QVERIFY(std::abs(first.x() - second.x()) >= size.width() - 1e-6 || std::abs(first.y() - second.y()) >= size.height() - 1e-6);
            }
    }

    void diamondLinesStopAtTheTextAndDashesAreLighterThanSolid() {
        const QRectF rect(0, 0, 320, 200);
        const auto solid = paint(rect, diamond_style().with_changes({{"line_style", "solid"}}));
        const auto dash = paint(rect, diamond_style().with_changes({{"line_style", "dash"}}));
        const auto bare = paint(rect, diamond_style().with_changes({{"line_style", "none"}}));
        QVERIFY(inked(bare) < inked(dash) && inked(dash) < inked(solid));
        const auto size = watermark_text_size("WATERMARK", diamond_style());
        for (const auto &[centre, angle] : watermark_placements(rect, "WATERMARK", diamond_style())) {
            const QRectF box(centre.x() - size.width() / 2, centre.y() - size.height() / 2, size.width(), size.height());
            const auto region = box.intersected(rect).toAlignedRect();
            if (!region.isEmpty()) QCOMPARE(solid.copy(region), bare.copy(region));
        }
    }

    void diamondHasItsOwnAngleAndTilesIgnoreIt() {
        const QRectF rect(0, 0, 400, 300);
        for (const auto &[centre, angle] : watermark_placements(rect, "MARK", diamond_style().with_changes({{"diamond_angle", 20}, {"angle", -60}}))) QCOMPARE(angle, 20.0);
        for (const auto &[centre, angle] : watermark_placements(rect, "MARK", ink_style().with_changes({{"angle", 15}, {"diamond_angle", 20}}))) QCOMPARE(angle, 15.0);
    }

    void rotatingTheDiamondTurnsTheWholeGridRigidly() {
        const QRectF rect(0, 0, 500, 400);
        const auto nearest_gap = [&](int angle) {
            const auto placements = watermark_placements(rect, "MARK", diamond_style().with_changes({{"diamond_angle", angle}}));
            const size_t middle = placements.size() / 2;
            const auto first = placements[middle].first;
            double best = 1e18;
            for (size_t i = 0; i < placements.size(); ++i)
                if (i != middle) best = std::min(best, std::hypot(first.x() - placements[i].first.x(), first.y() - placements[i].first.y()));
            return best;
        };
        QVERIFY(std::abs(nearest_gap(33) - nearest_gap(0)) < 1e-6 * nearest_gap(0));
    }

    void diamondStaysInsideTheRect() {
        const QRectF small(60, 40, 120, 80);
        const auto image = paint(small, diamond_style().with_changes({{"diamond_angle", -30}}));
        QVERIFY(inked(image, small.toRect()) > 0);
        QCOMPARE(inked(image), inked(image, small.toRect()));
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

    void diamondFieldsBecomeTheDefaultToo() {
        auto *canvas = scene();
        auto *item = WatermarkTool::add(canvas);
        WatermarkTool::change_style(canvas, {{"layout", "diamond"}, {"diamond_angle", 15}, {"line_style", "dash"}});
        QCOMPARE(item->style().layout, QString("diamond"));
        QCOMPARE(item->style().diamond_angle, 15);
        QCOMPARE(item->style().line_style, QString("dash"));
        QVERIFY(WatermarkTool::load_style(config_) == item->style());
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

    void clicksAndTheEraserPassThroughTheWatermark() {
        auto *canvas = scene();
        auto *rect = new RectItem(QRectF(100, 60, 80, 60), QPen(QColor("red"), 4));
        canvas->addItem(rect);
        WatermarkTool::add(canvas);
        const QPointF point(100, 90);
        for (auto *item : canvas->items(point)) QVERIFY(!dynamic_cast<WatermarkItem *>(item));
        SmartEditController controller(canvas);
        controller.set_tool("rect");
        controller.handle_press(point, point, Qt::LeftButton, Qt::NoModifier);
        QCOMPARE(controller.selected_item(), rect);
        draw(canvas, "eraser", QPointF(45, 25), QPointF(270, 170));
        QVERIFY(WatermarkItem::find(canvas));
        // The watermark tool leaves the drawing context alone.
        canvas->activate_tool("pen");
        auto &ctx = canvas->tool_controller->ctx;
        const auto before = std::make_tuple(ctx.color, ctx.stroke_width, ctx.opacity);
        canvas->activate_tool("watermark");
        canvas->activate_tool("pen");
        QVERIFY(std::make_tuple(ctx.color, ctx.stroke_width, ctx.opacity) == before);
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

    void theCurtainDimsMosaicButNotAnnotations() {
        config_->update_settings("spotlight", {{"opacity", 0.5}});
        auto *canvas = scene(QRectF(0, 0, 64, 64), blank(64, 64, GRAY));
        QImage red(8, 8, QImage::Format_ARGB32);
        red.fill(QColor(255, 0, 0));
        QPainterPath path;
        path.addRect(QRectF(0, 0, 16, 16));
        canvas->addItem(new MosaicItem(path, 10, 8, red, QRectF(0, 0, 64, 64), true));
        auto *blue = new RectItem(QRectF(48, 0, 16, 16), QPen(Qt::NoPen));
        blue->setBrush(QColor(0, 0, 255));
        canvas->addItem(blue);
        draw(canvas, "spotlight", QPointF(24, 24), QPointF(40, 40));
        const auto image = ExportService(canvas).export_image(QRectF(0, 0, 64, 64));
        QVERIFY(color_near(image.pixelColor(8, 8), dimmed(QColor(255, 0, 0))));
        QVERIFY(color_near(image.pixelColor(56, 8), QColor(0, 0, 255)));
    }

    void darknessFollowsTheSelectedHoleAndTheToolForNewOnes() {
        config_->update_settings("spotlight", {{"opacity", 0.5}});
        auto *canvas = scene(QRectF(0, 0, 64, 64), blank(64, 64, GRAY));
        draw(canvas, "spotlight", QPointF(20, 20), QPointF(40, 40));
        auto *curtain = SpotlightCurtain::find(canvas);
        auto *item = items_of<SpotlightItem>(canvas).first();
        QVERIFY(std::abs(curtain->opacity() - 0.5) < 1e-6);
        QVERIFY(item->set_visual_opacity(0.25));
        QVERIFY(std::abs(curtain->opacity() - 0.25) < 1e-6);
        QVERIFY(std::abs(*item->get_visual_opacity() - 0.25) < 1e-6);
        QVERIFY(!item->get_stroke_width());
        QVERIFY(!item->scale_stroke_width(2));
        canvas->update_style(std::nullopt, std::nullopt, 0.8);
        QVERIFY(std::abs(curtain->opacity() - 0.25) < 1e-6);
        draw(canvas, "spotlight", QPointF(44, 44), QPointF(60, 60));
        QVERIFY(std::abs(curtain->opacity() - 0.8) < 1e-6);
    }

    // Every annotation names the tool that drew it and its form.
    void everyAnnotationReportsItsKindAndTool() {
        const QPen pen(QColor(255, 0, 0), 3);
        QPainterPath path(QPointF(0, 0));
        path.lineTo(20, 10);
        QPainterPath box;
        box.addRect(QRectF(0, 0, 20, 10));
        auto *marker = new RectItem(QRectF(0, 0, 20, 10), pen);
        marker->is_highlighter_rect = true;
        const std::vector<std::tuple<QGraphicsItem *, AnnotationKind, QString>> cases = {
            {new StrokeItem(path, pen), AnnotationKind::PenStroke, "pen"},
            {new StrokeItem(path, pen, true), AnnotationKind::HighlighterStroke, "highlighter"},
            {new LineItem(QPointF(0, 0), QPointF(20, 10), pen), AnnotationKind::PenLine, "pen"},
            {new LineItem(QPointF(0, 0), QPointF(20, 10), pen, true), AnnotationKind::HighlighterLine, "highlighter"},
            {marker, AnnotationKind::HighlighterRect, "highlighter"},
            {new RectItem(QRectF(0, 0, 20, 10), pen), AnnotationKind::Rect, "rect"},
            {new EllipseItem(QRectF(0, 0, 20, 10), pen), AnnotationKind::Ellipse, "ellipse"},
            {new ArrowItem(QPointF(0, 0), QPointF(20, 10), pen), AnnotationKind::Arrow, "arrow"},
            {new PolylineItem({{0, 0}, {20, 10}, {40, 0}}, pen), AnnotationKind::Polyline, "arrow"},
            {new TextItem("a", QPointF(), QFont(), Qt::red), AnnotationKind::Text, "text"},
            {new NumberItem(1, QPointF(), 10, Qt::red), AnnotationKind::Number, "number"},
            {new MosaicItem(path, 8, 8, gradient(4, 4), QRectF(0, 0, 64, 64), false), AnnotationKind::MosaicStroke, "mosaic"},
            {new MosaicItem(box, 8, 8, gradient(4, 4), QRectF(0, 0, 64, 64), true), AnnotationKind::MosaicBox, "mosaic"},
            {new SpotlightItem(QRectF(0, 0, 20, 10)), AnnotationKind::Spotlight, "spotlight"},
        };
        QGraphicsScene scene;
        SmartEditController controller(&scene);
        for (const auto &[item, kind, tool] : cases) {
            scene.addItem(item);
            const auto *info = annotation_info(item);
            QVERIFY2(info && info->kind == kind, qPrintable(tool));
            QCOMPARE(controller.get_item_tool_id(item).value_or(QString()), tool);
        }
        QGraphicsRectItem plain(QRectF(0, 0, 20, 10));
        QVERIFY(!annotation_info(&plain));
    }

    // A plain click of a tool picks what that tool draws: the rectangle and ellipse tools each
    // other's shapes, but not highlighter rects, mosaic boxes or spotlight holes.
    void aToolPicksOnlyTheAnnotationsItDraws() {
        QVERIFY(draws_freehand("pen", "freehand"));
        QVERIFY(!draws_freehand("pen", "line"));
        QVERIFY(draws_freehand("pen", "rect"));
        QVERIFY(!draws_freehand("highlighter", "rect"));
        QVERIFY(!draws_freehand("mosaic", "rect"));
        QVERIFY(!draws_freehand("rect", QString()));
        QVERIFY(!draws_freehand("arrow", "freehand"));
        for (const char *mode : {"single", "polyline", "anything"}) QVERIFY2(!draws_freehand("arrow", mode), mode);
        QVERIFY(!draws_freehand("arrow", QString()));
        QVERIFY(draws_freehand("pen", "anything"));

        const QPen pen(QColor(255, 0, 0), 3);
        QGraphicsScene scene;
        SmartEditController controller(&scene);
        auto *rect = new RectItem(QRectF(0, 0, 20, 10), pen);
        auto *ellipse = new EllipseItem(QRectF(0, 0, 20, 10), pen);
        auto *marker = new RectItem(QRectF(0, 0, 20, 10), pen);
        marker->is_highlighter_rect = true;
        QPainterPath box;
        box.addRect(QRectF(0, 0, 20, 10));
        auto *mosaic = new MosaicItem(box, 8, 8, gradient(4, 4), QRectF(0, 0, 64, 64), true);
        auto *hole = new SpotlightItem(QRectF(0, 0, 20, 10));
        for (QGraphicsItem *item : std::initializer_list<QGraphicsItem *>{rect, ellipse, marker, mosaic, hole}) scene.addItem(item);
        for (const char *tool : {"rect", "ellipse"}) {
            controller.set_tool(tool);
            QVERIFY2(controller.can_select_item(rect, Qt::NoModifier), tool);
            QVERIFY2(controller.can_select_item(ellipse, Qt::NoModifier), tool);
            for (QGraphicsItem *other : std::initializer_list<QGraphicsItem *>{marker, mosaic, hole}) {
                QVERIFY2(!controller.can_select_item(other, Qt::NoModifier), tool);
                QVERIFY2(!controller.can_select_item(other, Qt::ControlModifier), tool);
            }
        }
    }

    // ---- Polyline arrows ----

    void theHeadFollowsTheLastSegment() {
        // Down the last segment from (100, 0) to its tip at (100, 100). A 4 wide pen draws a 3.6 wide line; its
        // triangle is 12.6 long and 12.6 across, with corners rounded so that the tip and the barbs keep their reach.
        PolylineItem item({{0, 0}, {100, 0}, {100, 100}}, QPen(Qt::red, 4), ArrowItem::STYLE_TRIANGLE);
        const auto path = item.path();
        QVERIFY(std::abs(path.boundingRect().bottom() - 100) < .06);
        QVERIFY(std::abs(path.boundingRect().right() - 106.3) < .1);
        QVERIFY(path.contains(QPointF(100, 99.5)));
        QVERIFY(path.contains(QPointF(104, 90)));
        QVERIFY(!path.contains(QPointF(104, 80)));
        QVERIFY(path.contains(QPointF(50, 0)));
        QVERIFY(!path.contains(QPointF(50, 2.5)));
        // The bare start is a half circle round the end point.
        QVERIFY(path.contains(QPointF(-1.5, 0)));
        QVERIFY(!path.contains(QPointF(-2, 0)));
        QVERIFY(std::abs(path.boundingRect().left() + 1.8) < .06);
    }

    void theHeadOfAStartingSegmentPointsBackAlongIt() {
        // The double style has a head at each end; the first one points right, back along the first segment. Its
        // arms are 3.6 wide with round ends, 10.8 long from the middle of the round tip and 30 degrees off the line.
        PolylineItem item({{200, 100}, {100, 100}, {100, 0}}, QPen(Qt::red, 4), ArrowItem::STYLE_LINE_DOUBLE);
        const auto path = item.path();
        QVERIFY(std::abs(path.boundingRect().right() - 200) < .06);
        QVERIFY(std::abs(path.boundingRect().top()) < .06);
        const QPointF center(198.2, 100);
        const QPointF arm(-std::cos(std::numbers::pi / 6), std::sin(std::numbers::pi / 6));
        QVERIFY(path.contains(center + arm * 5));
        QVERIFY(path.contains(center + QPointF(arm.x(), -arm.y()) * 5));
        QVERIFY(path.contains(center + arm * 12.5));
        QVERIFY(!path.contains(center + arm * 13));
        QVERIFY(!path.contains(QPointF(188.9, 102.5)));
        QVERIFY(!path.contains(QPointF(150, 110)));
    }

    void theCornersAreRounded() {
        PolylineItem item({{0, 0}, {100, 0}, {100, 100}, {200, 100}}, QPen(Qt::red, 10), ArrowItem::STYLE_LINE);
        const auto path = item.path();
        // The line is 9 wide, so the corner circle has radius 4.5; a mitre would reach (104.5, -4.5).
        const QPointF corner(100, 0), diagonal(std::sqrt(.5), -std::sqrt(.5));
        QVERIFY(path.contains(corner));
        QVERIFY(path.contains(corner + diagonal * 4));
        QVERIFY(!path.contains(corner + diagonal * 5));
    }

    void aShortLastSegmentKeepsTheHeadBeforeTheCorner() {
        // A head is 12.6 long and 6.3 to a side; on a last segment 10 long it may reach back 9, so it shrinks by 9 / 12.6.
        PolylineItem item({{0, 0}, {200, 0}, {200, 10}}, QPen(Qt::red, 4), ArrowItem::STYLE_TRIANGLE);
        const auto path = item.path();
        QVERIFY(std::abs(path.boundingRect().right() - 204.5) < .1);
        QVERIFY(std::abs(path.boundingRect().bottom() - 10) < .06);
        QVERIFY(path.contains(QPointF(202.5, 3)));
        QVERIFY(!path.contains(QPointF(205, -1)));
        // The head of a long last segment stays full size.
        PolylineItem long_last({{0, 0}, {200, 0}, {200, 100}}, QPen(Qt::red, 4), ArrowItem::STYLE_TRIANGLE);
        QVERIFY(std::abs(long_last.path().boundingRect().right() - 206.3) < .1);
    }

    void aVeryShortLastSegmentKeepsAHeadTwiceTheLineWidth() {
        // Fitted to a last segment 3 long the head would be 2.7 across, under the 3.6 wide line. It stops at 7.2
        // across (scale 3.6 / 6.3), 7.2 long, and reaches back past the corner; rounding its barbs pulls their back
        // face 0.27 further.
        PolylineItem item({{0, 0}, {200, 0}, {200, 3}}, QPen(Qt::red, 4), ArrowItem::STYLE_TRIANGLE);
        const auto bounds = item.path().boundingRect();
        QVERIFY(std::abs(bounds.right() - 203.67) < .06);
        QVERIFY(std::abs(bounds.top() - (3 - 7.2 - .27)) < .06);
        QVERIFY(std::abs(bounds.bottom() - 3) < .06);
    }

    void repeatedPointsAreIgnored() {
        const QPen pen(Qt::red, 4);
        PolylineItem plain({{0, 0}, {100, 0}, {100, 50}}, pen, ArrowItem::STYLE_SINGLE);
        PolylineItem repeated({{0, 0}, {0.2, 0}, {100, 0}, {100.3, 0.1}, {100, 50}}, pen, ArrowItem::STYLE_SINGLE);
        QCOMPARE(repeated.path(), plain.path());
        QVERIFY(PolylineItem({{5, 5}}, pen).path().isEmpty());
        QVERIFY(PolylineItem({{5, 5}, {5.1, 5}, {5.2, 5.1}}, pen).path().isEmpty());
        QVERIFY(PolylineItem({}, pen).path().isEmpty());
    }

    void aPlainStyleIsTheLineWithRoundEnds() {
        // The line is 0.9 of the pen width and ends in half circles: nothing else reaches past the ends or beside them.
        const auto near = [](const QRectF &a, const QRectF &b) {
            return qAbs(a.left() - b.left()) < .06 && qAbs(a.top() - b.top()) < .06 && qAbs(a.right() - b.right()) < .06 && qAbs(a.bottom() - b.bottom()) < .06;
        };
        const QPen pen(Qt::red, 10);
        const ArrowItem arrow(QPointF(0, 0), QPointF(200, 0), pen, ArrowItem::STYLE_PLAIN);
        QVERIFY(near(arrow.path().boundingRect(), QRectF(-4.5, -4.5, 209, 9)));
        QVERIFY(arrow.path().contains(QPointF(-4, 0)));
        QVERIFY(!arrow.path().contains(QPointF(-4, 4)));
        // The corner is a circle of radius 4.5 round the turning point, and so is the end at y 120.
        const PolylineItem polyline({{0, 0}, {200, 0}, {200, 120}}, pen, ArrowItem::STYLE_PLAIN);
        QVERIFY(near(polyline.path().boundingRect(), QRectF(-4.5, -4.5, 209, 129)));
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

    void aTaperingStyleKeepsOneWidthAlongAPolyline() {
        // The single style is as wide as its head's neck, 17.6, from the tail on; the corner is a circle of radius 8.8.
        PolylineItem item({{0, 50}, {100, 50}, {100, 150}}, QPen(Qt::red, 10), ArrowItem::STYLE_SINGLE);
        const auto path = item.path();
        QVERIFY(path.contains(QPointF(1, 58)));
        QVERIFY(!path.contains(QPointF(1, 59.5)));
        QVERIFY(path.contains(QPointF(50, 41.5)));
        QVERIFY(!path.contains(QPointF(50, 40.5)));
        QVERIFY(path.contains(QPointF(108, 80)));
        QVERIFY(!path.contains(QPointF(109.5, 80)));
        QVERIFY(path.contains(QPointF(106, 44)));
        QVERIFY(!path.contains(QPointF(106.5, 43.5)));
    }

    void aHollowPolylineIsOnlyItsOutline() {
        PolylineItem item({{0, 50}, {100, 50}, {100, 150}}, QPen(Qt::red, 20), ArrowItem::STYLE_HOLLOW);
        QVERIFY(item.shape().contains(QPointF(60, 50)));
        // The shaft is 35.2 wide and the outline 6.8 deep inside it: 7 off the axis is left clear, 15 is painted.
        QImage image(200, 200, QImage::Format_ARGB32_Premultiplied);
        image.fill(WHITE);
        QPainter painter(&image);
        item.paint(&painter, nullptr, nullptr);
        painter.end();
        QCOMPARE(image.pixelColor(60, 50), WHITE);
        QCOMPARE(image.pixelColor(60, 57), WHITE);
        QCOMPARE(image.pixelColor(60, 65), QColor(Qt::red));
        QCOMPARE(image.pixelColor(60, 36), QColor(Qt::red));
        QCOMPARE(image.pixelColor(60, 30), WHITE);
        // The band is as deep at the corner, where the shaft's two sides meet the round join.
        QCOMPARE(image.pixelColor(100, 50), WHITE);
        QCOMPARE(image.pixelColor(110, 40), QColor(Qt::red));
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

    void aCurvedShaftFollowsTheDrawnCurve() {
        // The quadratic from (0, 0) through (60, 40) to (120, 0) has its control point at (60, 80): it passes
        // (30, 30) heading along (120, 80) and (60, 40) heading along x. The shaft is 7.2 wide.
        ArrowItem arrow(QPointF(0, 0), QPointF(120, 0), QPen(Qt::red, 8), "triangle_double");
        arrow.set_control_point(QPointF(60, 40));
        const auto path = arrow.path();
        const QPointF normal(-80 / std::hypot(120., 80.), 120 / std::hypot(120., 80.));
        for (const auto &on : {QPointF(30, 30), QPointF(60, 40), QPointF(90, 30), QPointF(30, 30) + normal * 3, QPointF(30, 30) - normal * 3})
            QVERIFY(path.contains(on));
        for (const auto &off : {QPointF(60, 46), QPointF(60, 34), QPointF(30, 30) + normal * 6, QPointF(30, 30) - normal * 6})
            QVERIFY(!path.contains(off));
        // The heads point along the curve at its ends, (0.6, 0.8) out of the start: 3 past the tip is clear.
        QVERIFY(path.contains(QPointF(6, 8)));
        QVERIFY(!path.contains(QPointF(-1.8, -2.4)));
    }

    void aBendTighterThanTheShaftIsFilledAndOutlinedAlike() {
        // Out of the start the curve doubles back round the first bend point, much tighter than the 13.5 wide shaft,
        // which folds over itself there. Its outline still holds everything filled.
        ArrowItem arrow(QPointF(250, 400), QPointF(410, 400), QPen(Qt::red, 15), "bar");
        arrow.set_control_point(QPointF(330, 352));
        arrow.set_bend_points(std::array<QPointF, 2>{{QPointF(230, 412), QPointF(378, 368)}});
        const auto &body = arrow.body();
        for (const auto &on : {QPointF(250, 400), QPointF(230, 412), QPointF(330, 352), QPointF(378, 368), QPointF(410, 400)}) {
            QVERIFY(body.fill.contains(on));
            QVERIFY(body.outline.contains(on));
            QVERIFY(arrow.shape().contains(on));
        }
        for (const auto &off : {QPointF(300, 420), QPointF(330, 400), QPointF(330, 330)}) QVERIFY(!body.fill.contains(off));
        // Away from the edge, inside the fill and inside the outline agree.
        const auto box = body.fill.boundingRect();
        for (qreal y = box.top(); y < box.bottom(); y += 1.5)
            for (qreal x = box.left(); x < box.right(); x += 1.5) {
                const QPointF p(x, y);
                const auto inside = body.fill.contains(p);
                bool near_edge = false;
                for (const auto &d : {QPointF(1.5, 0), QPointF(-1.5, 0), QPointF(0, 1.5), QPointF(0, -1.5)}) near_edge = near_edge || body.fill.contains(p + d) != inside;
                if (!near_edge) QVERIFY2(body.outline.contains(p) == inside, qPrintable(QString("%1, %2").arg(x).arg(y)));
            }
    }

    void aTranslucentPolylineThatCrossesItselfIsFilledOnce() {
        QColor red(255, 0, 0, 128);
        PolylineItem item({{10, 10}, {110, 110}, {110, 10}, {10, 110}}, QPen(red, 6), ArrowItem::STYLE_LINE);
        QVERIFY(item.path().contains(QPointF(60, 60)));
        QVERIFY(item.path().contains(QPointF(60.5, 59.5)));
        QImage image(130, 130, QImage::Format_ARGB32_Premultiplied);
        image.fill(WHITE);
        QPainter painter(&image);
        item.paint(&painter, nullptr, nullptr);
        painter.end();
        const auto crossing = image.pixelColor(60, 60), along = image.pixelColor(35, 35);
        QVERIFY(crossing != WHITE);
        QCOMPARE(crossing, along);
    }

    void aPolylineWritesAndReadsItsPoints() {
        const QPen pen(Qt::red, 4);
        PolylineItem item({{0, 0}, {10, 20}, {30, 5}}, pen, ArrowItem::STYLE_LINE);
        QVariantMap state;
        item.write_geometry(state);
        QCOMPARE(state.value("points").toList().size(), 3);
        PolylineItem other({{0, 0}, {50, 0}}, pen, ArrowItem::STYLE_LINE);
        QVERIFY(other.read_geometry(state));
        QCOMPARE(other.points(), item.points());
        QCOMPARE(other.path(), item.path());
        // Anything that is not two or more points is refused and leaves the item as it was.
        QVERIFY(!other.read_geometry({}));
        QVERIFY(!other.read_geometry({{"points", QVariantList{QPointF(1, 1)}}}));
        QVERIFY(!other.read_geometry({{"points", QVariantList{QPointF(1, 1), QString("x")}}}));
        QCOMPARE(other.points(), item.points());
        // The other annotations keep their geometry in their own fields.
        ArrowItem arrow(QPointF(0, 0), QPointF(20, 10), pen);
        QVariantMap untouched;
        arrow.write_geometry(untouched);
        QVERIFY(untouched.isEmpty());
        QVERIFY(!arrow.read_geometry(state));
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

    void aPolylineFollowsItsStyleWidthAndOpacity() {
        PolylineItem item({{0, 0}, {100, 0}, {100, 100}}, QPen(Qt::red, 4), ArrowItem::STYLE_LINE);
        const auto thin = item.path().boundingRect();
        item.set_stroke_width(12);
        QVERIFY(item.path().boundingRect().width() > thin.width());
        QCOMPARE(item.get_stroke_width().value_or(0), 12.);
        item.set_arrow_style("unknown");
        QCOMPARE(item.arrow_style(), ArrowItem::STYLE_LINE);
        item.set_arrow_style(ArrowItem::STYLE_DOUBLE);
        QCOMPARE(item.arrow_style(), ArrowItem::STYLE_DOUBLE);
        QVERIFY(item.set_visual_opacity(.5));
        QVERIFY(std::abs(item.get_visual_opacity().value_or(0) - .5) < .01);
        QCOMPARE(PolylineItem({{0, 0}, {10, 0}}, QPen(Qt::red, 4), "nonsense").arrow_style(), ArrowItem::STYLE_SINGLE);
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

    void plainItemsHaveNoRecord() {
        const QGraphicsRectItem plain;
        QVERIFY(!record_item(&plain));
    }

    void aHoveredPolylineShowsADashedLineThroughItsPoints() {
        struct HoverView : QGraphicsView, DrawingEditContext {
            using QGraphicsView::QGraphicsView;
            QGraphicsItem *selected_drawing_item() const override { return nullptr; }
            bool hovering = false;
            bool can_show_hover_cursor(QGraphicsItem *) const override { return hovering; }
        };
        QGraphicsScene scene(0, 0, 220, 120);
        HoverView view(&scene);
        auto *item = new PolylineItem({{10, 60}, {110, 60}, {110, 20}}, QPen(Qt::red, 12), ArrowItem::STYLE_LINE);
        scene.addItem(item);
        const auto bluish = [&] {
            QImage image(220, 120, QImage::Format_ARGB32_Premultiplied);
            image.fill(WHITE);
            QPainter painter(&image);
            item->paint(&painter, nullptr, nullptr);
            painter.end();
            int count = 0;
            for (int x = 0; x < image.width(); ++x)
                for (int y = 0; y < image.height(); ++y)
                    if (image.pixelColor(x, y).blue() > image.pixelColor(x, y).red() + 40) ++count;
            return count;
        };
        QCOMPARE(bluish(), 0);
        view.hovering = true;
        item->hover_enter(nullptr);
        QVERIFY(bluish() > 50);
        view.hovering = false;
        item->hover_leave(nullptr);
        QCOMPARE(bluish(), 0);
    }

    void theArrowToolPicksPolylinesButThePenToolDoesNot() {
        QGraphicsScene scene;
        SmartEditController controller(&scene);
        auto *polyline = new PolylineItem({{0, 0}, {20, 10}, {40, 0}}, QPen(Qt::red, 3));
        auto *arrow = new ArrowItem(QPointF(0, 0), QPointF(20, 10), QPen(Qt::red, 3));
        scene.addItem(polyline);
        scene.addItem(arrow);
        controller.set_tool("arrow");
        QVERIFY(controller.can_select_item(polyline, Qt::NoModifier));
        QVERIFY(controller.can_select_item(arrow, Qt::NoModifier));
        controller.set_tool("pen");
        QVERIFY(!controller.can_select_item(polyline, Qt::NoModifier));
        QVERIFY(!controller.can_select_item(polyline, Qt::ControlModifier));
        QCOMPARE(controller.get_item_tool_id(polyline).value_or(QString()), QString("arrow"));
    }

    void spotlightSelectionAndRoundedHoles() {
        config_->update_settings("spotlight", {{"opacity", 0.5}});
        auto *canvas = scene(QRectF(0, 0, 64, 64), blank(64, 64, GRAY));
        draw(canvas, "spotlight", QPointF(10, 10), QPointF(50, 50));
        auto *item = items_of<SpotlightItem>(canvas).first();
        ExportService exporter(canvas);
        QVERIFY(color_near(exporter.export_image(QRectF(0, 0, 64, 64)).pixelColor(11, 11), GRAY));
        item->set_corner_radius(12);
        const auto rounded = exporter.export_image(QRectF(0, 0, 64, 64));
        QVERIFY(color_near(rounded.pixelColor(11, 11), dimmed(GRAY)));
        QVERIFY(color_near(rounded.pixelColor(30, 30), GRAY));
        QVERIFY(!item->hole_path().contains(QPointF(11, 11)));

        // Only the spotlight tool selects holes, and the whole hole counts; the curtain does not.
        auto *rect = new RectItem(QRectF(10, 10, 20, 20), QPen(QColor(255, 0, 0), 3));
        canvas->addItem(rect);
        SmartEditController controller(canvas);
        QCOMPARE(controller.get_item_tool_id(item), QString("spotlight"));
        for (const char *tool : {"rect", "ellipse", "highlighter", "cursor"}) {
            controller.set_tool(tool);
            QVERIFY2(!controller.can_select_item(item, Qt::NoModifier), tool);
            QVERIFY2(!controller.can_show_hover_cursor(item), tool);
        }
        controller.set_tool("spotlight");
        QVERIFY(controller.can_select_item(item, Qt::NoModifier));
        QVERIFY(!controller.can_select_item(rect, Qt::NoModifier));
        controller.cross_tool_select_enabled = true;
        canvas->removeItem(rect);
        delete rect;
        item->set_corner_radius(0);
        for (const auto &[pos, expected] : std::initializer_list<std::pair<QPointF, bool>>{{QPointF(40, 40), true}, {QPointF(10, 30), true}, {QPointF(4, 4), false}}) {
            controller.clear_selection(true);
            controller.set_tool("pen");
            controller.handle_press(pos, pos, Qt::LeftButton, Qt::ControlModifier);
            QVERIFY2((controller.selected_item() == item) == expected, qPrintable(QString("%1,%2 selected %3").arg(pos.x()).arg(pos.y()).arg(controller.selected_item() ? typeid(*controller.selected_item()).name() : "none")));
        }
    }

    // ---- Mosaic ----

    void rectMosaicFillsAndSelectsItselfButFreehandDoesNot() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}});
        auto *canvas = scene(QRectF(0, 0, 64, 64), gradient());
        QSignalSpy auto_selected(canvas, &CanvasScene::item_auto_select_requested);
        draw(canvas, "mosaic", QPointF(10, 10), QPointF(50, 40));
        const auto mosaics = items_of<MosaicItem>(canvas);
        QCOMPARE(mosaics.size(), 1);
        QVERIFY(mosaics.first()->fill_mode());
        QVERIFY(mosaics.first()->shows_selection_frame());
        QCOMPARE(mosaics.first()->rect(), QRectF(10, 10, 40, 30));
        QCOMPARE(canvas->undo_stack->count(), 1);
        QCOMPARE(auto_selected.count(), 1);
        // A tiny drag is a misclick.
        draw(canvas, "mosaic", QPointF(10, 50), QPointF(14, 54));
        QCOMPARE(items_of<MosaicItem>(canvas).size(), 1);
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_FREEHAND}});
        draw(canvas, "mosaic", QPointF(10, 50), QPointF(50, 55));
        QCOMPARE(items_of<MosaicItem>(canvas).size(), 2);
        QCOMPARE(auto_selected.count(), 1);
        // setRect means nothing for freehand strokes.
        MosaicItem freehand(QPainterPath(QPointF(5, 5)), 8, 8, gradient(4, 4), QRectF(0, 0, 64, 64), false);
        const auto before = freehand.path();
        freehand.setRect(QRectF(0, 0, 30, 30));
        QCOMPARE(freehand.path(), before);
        QVERIFY(!freehand.shows_selection_frame());
    }

    void aSingleClickMosaicPaintsARoundDot() {
        auto *canvas = scene(QRectF(0, 0, 64, 64), gradient());
        draw(canvas, "mosaic", QPointF(32, 32), QPointF(32, 32));
        const auto mosaics = items_of<MosaicItem>(canvas);
        QCOMPARE(mosaics.size(), 1);
        const auto bounds = mosaics.first()->shape().boundingRect();
        QVERIFY(bounds.width() > 2 && std::abs(bounds.width() - bounds.height()) < 1);
        QVERIFY(mosaics.first()->shape().contains(QPointF(32, 32)));
        const auto before = ExportService(canvas).export_base_image_only(QRectF(0, 0, 64, 64));
        const auto after = ExportService(canvas).export_image(QRectF(0, 0, 64, 64));
        QVERIFY(before.pixelColor(31, 33) != after.pixelColor(31, 33) || before.pixelColor(33, 31) != after.pixelColor(33, 31));
    }

    void blockSizeAndStyleChangeTheItemOnly() {
        QPainterPath path;
        path.addRect(QRectF(0, 0, 32, 32));
        MosaicItem item(path, 10, 8, gradient(8, 8), QRectF(0, 0, 64, 64), true);
        QCOMPARE(item.block_size(), 8);
        const auto smaller = gradient(16, 16);
        item.set_block_size(4, smaller);
        QCOMPARE(item.block_size(), 4);
        QCOMPARE(item.reduced_image(), smaller);
        QCOMPARE(item.kind(), MosaicKind::Pixelate);
        item.set_kind(MosaicKind::Blur);
        QCOMPARE(item.kind(), MosaicKind::Blur);
        QVERIFY(!item.smart_erase_fill());
        QCOMPARE(*item.get_stroke_width(), 10.0);
        item.translate_background_anchor(-8, 4);
        QCOMPARE(item.background_rect(), QRectF(-8, 4, 64, 64));
        QCOMPARE(MosaicTool::clamp_block_size(6), 4);
        QCOMPARE(MosaicTool::clamp_block_size(999), MosaicTool::MAX_BLOCK_SIZE);
        QCOMPARE(MosaicTool::clamp_block_size(QString("x")), MosaicTool::DEFAULT_BLOCK_SIZE);
    }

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

    // An export while a worker has the rebuild waits for it instead of starting another; one still queued
    // behind other work is computed by the export itself, and the worker then has nothing left to do.
    void anExportNeverRebuildsTwice() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}, {"style", MosaicTool::STYLE_SMART_ERASE}});
        auto *canvas = scene(QRectF(0, 0, 160, 120), square_on_grey());
        int runs = smart_erase_runs();
        draw(canvas, "mosaic", QPointF(52, 32), QPointF(98, 68));
        auto *item = items_of<MosaicItem>(canvas).first();
        QVERIFY(item->smart_erase_in_progress());
        // The worker computes meanwhile; its result has not been delivered, no event having run.
        QThread::msleep(30);
        QVERIFY(item->smart_erase_fill()->running());
        QVERIFY(color_near(ExportService(canvas).export_image(QRectF(0, 0, 160, 120)).pixelColor(75, 50), GRAY));
        QVERIFY(item->smart_erase_fill()->ready());
        QTest::qWait(50);
        QCOMPARE(smart_erase_runs(), runs + 1);

        item->setPos(0, 30);
        runs = smart_erase_runs();
        {
            PoolBlock block;
            QVERIFY(item->smart_erase_in_progress());
            QVERIFY(color_near(ExportService(canvas).export_image(QRectF(0, 0, 160, 120)).pixelColor(75, 80), GRAY));
            QCOMPARE(smart_erase_runs(), runs + 1);
        }
        QTest::qWait(50);
        QCOMPARE(smart_erase_runs(), runs + 1);
    }

    // A shape just drawn stays blue while it rebuilds; a rebuild with no gesture (undo, redo) keeps the
    // previous picture. Past SLOW_MS both show blue with a band of light crossing it.
    void aRebuildIsMarkedOnlyWhenDrawnOrSlow() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}, {"style", MosaicTool::STYLE_SMART_ERASE}});
        auto *canvas = scene(QRectF(0, 0, 160, 120), square_on_grey());
        QGraphicsView view(canvas);
        view.setFrameShape(QFrame::NoFrame);
        view.setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        view.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        view.setSceneRect(0, 0, 160, 120);
        view.resize(160, 120);
        const auto shown = [&view] { return view.viewport()->grab().toImage(); };
        const QColor red(220, 30, 30);
        MosaicItem *item = nullptr;
        {
            PoolBlock block;
            draw(canvas, "mosaic", QPointF(52, 32), QPointF(98, 68));
            item = items_of<MosaicItem>(canvas).first();
            QVERIFY(item->smart_erase_in_progress());
            QVERIFY(!color_near(shown().pixelColor(55, 35), GRAY, 8));
        }
        QTRY_VERIFY(item->smart_erase_fill()->ready());
        QVERIFY(color_near(shown().pixelColor(75, 50), GRAY));

        PoolBlock block;
        canvas->undo_stack->undo();
        canvas->undo_stack->redo();
        QVERIFY(item->smart_erase_in_progress());
        const auto at_once = shown();
        QVERIFY(color_near(at_once.pixelColor(75, 50), red));
        QVERIFY(color_near(at_once.pixelColor(55, 35), GRAY));
        QTest::qWait(SmartEraseFill::SLOW_MS + 60);
        const auto slow = shown();
        QVERIFY(!color_near(slow.pixelColor(55, 35), GRAY, 8));
        QTest::qWait(300);
        QVERIFY(shown().copy(52, 32, 46, 36) != slow.copy(52, 32, 46, 36));
    }

    // Releasing a move or a resize starts the rebuild at once instead of after the edit delay.
    void aRebuildStartsWhenAMoveOrResizeIsReleased() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}, {"style", MosaicTool::STYLE_SMART_ERASE}});
        auto *canvas = scene(QRectF(0, 0, 160, 120), square_on_grey());
        draw(canvas, "mosaic", QPointF(52, 32), QPointF(98, 68));
        auto *item = items_of<MosaicItem>(canvas).first();
        QTRY_VERIFY(item->smart_erase_fill()->ready());
        SmartEditController controller(canvas);
        controller.set_selected_item(item);
        controller.move_initial_state = controller.capture_layer_state(item);
        item->setPos(6, 0);
        QVERIFY(!item->smart_erase_fill()->running());
        controller.finalize_move_edit();
        QVERIFY(item->smart_erase_fill()->running());
        QTRY_VERIFY(item->smart_erase_fill()->ready());

        LayerEditor editor;
        editor.start_edit(item);
        const auto corner = std::find_if(editor.handles.begin(), editor.handles.end(), [](const EditHandle &h) { return h.handle_type == HandleType::CORNER_BR; });
        QVERIFY(corner != editor.handles.end());
        const EditHandle handle = *corner;
        editor.start_drag(handle, handle.position);
        editor.drag_to(handle.position + QPointF(10, 10));
        QVERIFY(!item->smart_erase_fill()->running());
        editor.end_drag();
        QVERIFY(item->smart_erase_fill()->running());
        QTRY_VERIFY(item->smart_erase_fill()->ready());
    }

    void aSmartEraseStrokeComputesOnlyAfterRelease() {
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_FREEHAND}, {"style", MosaicTool::STYLE_SMART_ERASE}});
        auto *canvas = scene(QRectF(0, 0, 160, 120), square_on_grey());
        canvas->activate_tool("mosaic");
        auto *controller = canvas->tool_controller.get();
        controller->on_press(QPointF(55, 50), Qt::LeftButton);
        controller->on_move(QPointF(95, 50));
        auto *item = items_of<MosaicItem>(canvas).first();
        QTest::qWait(50);
        QVERIFY(!item->smart_erase_fill()->ready());
        controller->on_release(QPointF(95, 50));
        QTRY_VERIFY(item->smart_erase_fill()->ready());
        QVERIFY(item->smart_erase_fill()->patch().has_value());
    }

    void switchingKindsCreatesAndDropsTheSmartEraseFill() {
        QPainterPath path;
        path.addRect(QRectF(10, 10, 20, 20));
        MosaicItem item(path, 10, 8, gradient(8, 8), QRectF(0, 0, 64, 64), true);
        QVERIFY(!item.smart_erase_fill());
        item.set_kind(MosaicKind::SmartErase);
        QVERIFY(item.smart_erase_fill());
        // Outside a scene there is nothing to sample yet.
        QVERIFY(!item.smart_erase_fill()->ready());
        item.set_kind(MosaicKind::Blur);
        QVERIFY(!item.smart_erase_fill());
        QCOMPARE(MosaicTool::kind_of(MosaicTool::STYLE_SMART_ERASE), MosaicKind::SmartErase);
        QCOMPARE(MosaicTool::kind_of("anything"), MosaicKind::Pixelate);
        QCOMPARE(MosaicTool::style_of(MosaicKind::Blur), MosaicTool::STYLE_BLUR);
    }

    void theEraserRemovesAndRestoresMosaicAndShapes() {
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

    // ---- Smart selection levels ----

    void smartSelectionLevelsOnlyGrowOutwards() {
        std::vector<SmartRect> chain;
        append_level(chain, {10, 10, 50, 50});
        // Within two pixels on every side it is the same level.
        append_level(chain, {9, 9, 51, 52});
        QCOMPARE(chain.size(), size_t(1));
        // A smaller rect never steps outwards.
        append_level(chain, {20, 20, 30, 30});
        QCOMPARE(chain.size(), size_t(1));
        append_level(chain, {0, 0, 100, 100});
        append_level(chain, {0, 0, 1920, 1080});
        QCOMPARE(chain.size(), size_t(3));
        QCOMPARE(chain.back(), (SmartRect{0, 0, 1920, 1080}));
    }
};

QTEST_MAIN(CanvasItemTests)
#include "test_canvas_items.moc"
