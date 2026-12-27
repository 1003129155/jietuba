#include "canvas/items/drawing_items.h"
#include "canvas/items/line_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/scene.h"
#include "canvas/undo.h"
#include "logic_tests.h"
#include "settings/tool_settings.h"
#include "tools/base.h"
#include "tools/highlighter.h"
#include "tools/pen.h"
#include <QApplication>
#include <QFile>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QScreen>
#include <QWindow>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLinearGradient>
#include <QPainter>
#include <QSettings>
#include <QSignalSpy>
#include <QStyleOptionGraphicsItem>
#include <QTemporaryDir>
#include <QTest>
#include <QtMath>
#include <cmath>
#include <functional>
#include <memory>

using namespace jietuba;

namespace {
constexpr int W = 360, H = 240;

QPointF point(const QJsonValue &value) {
    const auto pair = value.toArray();
    return {pair[0].toDouble(), pair[1].toDouble()};
}

bool near(double a, double b) { return std::abs(a - b) <= 1e-6; }

QPen test_pen(const QString &kind) {
    QPen pen = kind == "highlighter" ? QPen(QColor(255, 210, 0, 140), 12) : QPen(QColor(220, 40, 60, kind == "solid" ? 255 : 160), 4);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    if (kind == "dashed") {
        pen.setStyle(Qt::DashLine);
        pen.setDashPattern({3, 2});
    }
    return pen;
}

QImage background() {
    QImage image(W, H, QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image);
    QLinearGradient gradient(0, 0, W, H);
    gradient.setColorAt(0, QColor("#2a3d66"));
    gradient.setColorAt(1, QColor("#e8eefc"));
    painter.fillRect(image.rect(), gradient);
    painter.end();
    return image;
}

// The background is a prepared image: a gradient brush differs by one level in partial repaints,
// a pixmap blits identically.
std::unique_ptr<QGraphicsScene> make_scene() {
    auto scene = std::make_unique<QGraphicsScene>(0, 0, W, H);
    scene->addItem(new QGraphicsPixmapItem(QPixmap::fromImage(background())));
    return scene;
}

QImage render(QGraphicsScene &scene, const QRectF &source = QRectF(0, 0, W, H)) {
    QImage image(int(source.width()), int(source.height()), QImage::Format_ARGB32_Premultiplied);
    image.fill(0);
    QPainter painter(&image);
    scene.render(&painter, QRectF(0, 0, source.width(), source.height()), source);
    painter.end();
    return image;
}

// A slow, dense loop (integer samples) and a few fast strokes: long enough to span several chunks.
QList<QPointF> loop_points() {
    QList<QPointF> points;
    for (int i = 0; i < 260; ++i) {
        const double a = i / 260.0 * 2 * M_PI;
        points.append(QPointF(std::nearbyint(170 + 110 * std::cos(a) + 6 * std::sin(a * 9)), std::nearbyint(120 + 80 * std::sin(a))));
    }
    for (int i = 1; i < 8; ++i) points.append(QPointF(170 + 20 * i, 120 + (i % 2 ? 25 : -25)));
    return points;
}

// Draws loop_points into a StrokeItem the way the pen tool does, not finished yet; with_line holds
// Shift for steps 120..139.
struct Drawn {
    FreehandStroke stroke;
    StrokeItem *item;
};
Drawn draw(QGraphicsScene &scene, const QString &kind, bool with_line = false, const std::function<void(StrokeItem *)> &on_step = {}) {
    const auto points = loop_points();
    Drawn drawn{FreehandStroke(points[0], 45, true), nullptr};
    drawn.item = new StrokeItem(drawn.stroke.path, test_pen(kind), kind == "highlighter");
    scene.addItem(drawn.item);
    for (int k = 0; k + 1 < points.size(); ++k) {
        const bool straight = with_line && k >= 120 && k < 140;
        const QPointF target = straight ? QPointF(points[k + 1].x(), points[k + 1].y() + (k - 120) * 4) : points[k + 1];
        if (drawn.stroke.extend(target, straight)) {
            drawn.item->extend_path(drawn.stroke.path, drawn.stroke.take_dirty_from());
            if (on_step) on_step(drawn.item);
        }
    }
    return drawn;
}

// A stroke built from a whole path at once, as pin windows clone them.
StrokeItem *built(QGraphicsScene &scene, const QString &kind, std::optional<QPainterPath> path = std::nullopt) {
    if (!path) {
        QGraphicsScene scratch;
        path = draw(scratch, kind).stroke.path;
    }
    auto *item = new StrokeItem(*path, test_pen(kind), kind == "highlighter");
    scene.addItem(item);
    return item;
}

int differing(const QImage &a, const QImage &b) {
    int count = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x) count += a.pixel(x, y) != b.pixel(x, y);
    return count;
}
}

namespace {
// The view repaints itself piece by piece; grabWindow reads what has piled up in the window while a
// fresh grab repaints everything. A pixel left behind anywhere makes them differ.
class Screen {
public:
    explicit Screen(QGraphicsScene *scene, qreal scale = 1, QPointF centre = QPointF(180, 120)) : view(scene) {
        view.setViewportUpdateMode(QGraphicsView::SmartViewportUpdate);  // as CanvasView
        view.setFrameShape(QFrame::NoFrame);
        view.setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        view.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        view.resize(W, H);
        view.scale(scale, scale);
        view.centerOn(centre);
        view.show();
        settle();
    }
    static void settle() {
        for (int i = 0; i < 3; ++i) QCoreApplication::processEvents();
    }
    int stale_pixels() {
        settle();
        const QImage shown = view.windowHandle()->screen()->grabWindow(view.winId()).toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
        const QImage fresh = view.grab().toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
        return shown == fresh ? 0 : differing(shown, fresh);
    }
    QGraphicsView view;
};

QImage gradient_image() {
    QImage image(W, H, QImage::Format_ARGB32);
    QPainter painter(&image);
    QLinearGradient gradient(0, 0, W, H);
    gradient.setColorAt(0, QColor("#2a3d66"));
    gradient.setColorAt(1, QColor("#e8eefc"));
    painter.fillRect(image.rect(), gradient);
    painter.end();
    return image;
}

// Slow drawing, a few big jumps, a Shift line flung across the whole canvas, freehand again, then
// out past where the stroke started.
QList<std::pair<QPointF, bool>> gesture() {
    QList<std::pair<QPointF, bool>> steps;
    for (int i = 0; i < 60; ++i) steps.append({QPointF(40 + i * 1.6, 60 + 14 * std::sin(i / 6.0)), false});
    for (const QPointF &p : {QPointF(330, 40), QPointF(60, 230), QPointF(300, 210), QPointF(140, 20)}) steps.append({p, false});
    for (const QPointF &p : {QPointF(355, 10), QPointF(5, 235), QPointF(355, 235), QPointF(5, 5), QPointF(180, 238), QPointF(358, 120), QPointF(150, 130)})
        steps.append({p, true});
    for (int i = 0; i < 40; ++i) steps.append({QPointF(150 + i * 5, 130 + 40 * std::sin(i / 4.0)), false});
    for (const QPointF &p : {QPointF(-60, -40), QPointF(420, 300), QPointF(200, 120)}) steps.append({p, false});
    return steps;
}

ToolContext canvas_context(CanvasScene &scene) {
    ToolContext ctx;
    ctx.scene = &scene;
    ctx.selection = scene.selection_model;
    ctx.undo_stack = scene.undo_stack;
    ctx.color = QColor("#e5484d");
    ctx.stroke_width = 4;
    ctx.opacity = 0.8;
    return ctx;
}

template <typename T> int count_items(QGraphicsScene &scene) {
    int count = 0;
    for (auto *item : scene.items()) count += dynamic_cast<T *>(item) != nullptr;
    return count;
}
}

class FreehandTests : public QObject {
    Q_OBJECT
    QJsonObject fixtures_;
private slots:
    void initTestCase() {
        QFile file(JIETUBA_FREEHAND_FIXTURE_PATH);
        QVERIFY(file.open(QIODevice::ReadOnly));
        fixtures_ = QJsonDocument::fromJson(file.readAll()).object();
        QVERIFY(!fixtures_.isEmpty());
    }

    void snapsLikeTheReference() {
        for (const auto &value : fixtures_["snaps"].toArray()) {
            const auto o = value.toObject();
            const auto end = snap_line_end(point(o["anchor"]), point(o["pos"]), o["step"].toInt());
            QVERIFY2(near(end.x(), point(o["end"]).x()) && near(end.y(), point(o["end"]).y()), QJsonDocument(o).toJson(QJsonDocument::Compact).constData());
        }
    }

    // Every step's change flag, rewritten range and tip, the release, and the finished path, as the
    // reference produces them.
    void strokesLikeTheReference() {
        int scenario = 0;
        for (const auto &value : fixtures_["strokes"].toArray()) {
            const auto o = value.toObject();
            FreehandStroke stroke(point(o["start"]), o["angle_step"].toInt(), o["smooth"].toBool());
            int index = 0;
            for (const auto &step_value : o["steps"].toArray()) {
                const auto step = step_value.toObject();
                const auto where = QString("stroke %1 step %2").arg(scenario).arg(index++).toUtf8();
                QVERIFY2(stroke.extend(point(step["pos"]), step["straight"].toBool()) == step["changed"].toBool(), where.constData());
                QVERIFY2(stroke.take_dirty_from() == step["dirty_from"].toInt(), where.constData());
                QVERIFY2(stroke.path.elementCount() == step["count"].toInt(), where.constData());
                const auto last = stroke.path.elementAt(stroke.path.elementCount() - 1);
                QVERIFY2(near(last.x, point(step["last"]).x()) && near(last.y, point(step["last"]).y()), where.constData());
            }
            const auto where = QString("stroke %1 release").arg(scenario).toUtf8();
            QVERIFY2(stroke.finish() == o["finished"].toBool(), where.constData());
            QVERIFY2(stroke.take_dirty_from() == o["finish_dirty_from"].toInt(), where.constData());
            const auto elements = o["elements"].toArray();
            QCOMPARE(stroke.path.elementCount(), int(elements.size()));
            for (int i = 0; i < elements.size(); ++i) {
                const auto e = elements[i].toArray();
                const auto actual = stroke.path.elementAt(i);
                QVERIFY2(near(actual.x, e[0].toDouble()) && near(actual.y, e[1].toDouble()) && int(actual.type) == e[2].toInt(),
                         QString("stroke %1 element %2").arg(scenario).arg(i).toUtf8().constData());
            }
            ++scenario;
        }
        QVERIFY(scenario > 0);
    }

    void drawingItBitByBitLooksExactlyLikeBuildingItInOneGo_data() {
        QTest::addColumn<QString>("kind");
        for (const char *kind : {"solid", "translucent", "highlighter", "dashed"}) QTest::newRow(kind) << QString(kind);
    }
    void drawingItBitByBitLooksExactlyLikeBuildingItInOneGo() {
        QFETCH(QString, kind);
        auto drawn_scene = make_scene(), built_scene = make_scene();
        draw(*drawn_scene, kind);
        built(*built_scene, kind);
        QCOMPARE(differing(render(*drawn_scene), render(*built_scene)), 0);
    }

    void noStalePixelsWhileDrawingAndAfterRelease_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<qreal>("scale");
        QTest::newRow("solid") << QString("solid") << 1.0;
        QTest::newRow("translucent") << QString("translucent") << 1.0;
        QTest::newRow("dashed") << QString("dashed") << 1.0;
        QTest::newRow("highlighter") << QString("highlighter") << 1.0;
        QTest::newRow("zoomed in") << QString("solid") << 2.5;
        QTest::newRow("zoomed in dashed") << QString("dashed") << 2.5;
        QTest::newRow("zoomed out") << QString("solid") << 0.5;
    }
    void noStalePixelsWhileDrawingAndAfterRelease() {
        QFETCH(QString, kind);
        QFETCH(qreal, scale);
        CanvasScene scene(gradient_image(), QRectF(0, 0, W, H), false);
        Screen screen(&scene, scale);
        FreehandStroke stroke(QPointF(40, 60), 45, true);
        auto *item = new StrokeItem(stroke.path, test_pen(kind), kind == "highlighter");
        scene.addItem(item);
        QList<int> stale;
        int step = 0;
        for (const auto &[pos, straight] : gesture()) {
            if (stroke.extend(pos, straight)) item->extend_path(stroke.path, stroke.take_dirty_from());
            if (screen.stale_pixels()) stale.append(step);
            ++step;
        }
        QVERIFY2(stale.isEmpty(), QString("stale after steps %1").arg(QStringList([&] { QStringList s; for (int k : stale) s << QString::number(k); return s; }()).join(',')).toUtf8().constData());
        item->finish_path();
        const StrokeItem fresh(item->path(), item->pen());
        QCOMPARE(item->boundingRect(), fresh.boundingRect());
        QCOMPARE(screen.stale_pixels(), 0);
    }

    void switchingToolsMidStrokeKeepsTheStroke_data() {
        QTest::addColumn<QString>("kind");
        QTest::newRow("pen") << QString("pen");
        QTest::newRow("highlighter") << QString("highlighter");
    }
    void switchingToolsMidStrokeKeepsTheStroke() {
        QFETCH(QString, kind);
        CanvasScene scene(gradient_image(), QRectF(0, 0, W, H), false);
        Screen screen(&scene);
        auto ctx = canvas_context(scene);
        std::unique_ptr<Tool> tool = kind == "pen" ? std::unique_ptr<Tool>(new PenTool) : std::unique_ptr<Tool>(new HighlighterTool);
        const int before = scene.undo_stack->count();
        tool->on_press(QPointF(40, 60), Qt::LeftButton, ctx);
        for (const auto &[pos, straight] : gesture().mid(0, 70)) tool->on_move(pos, ctx);
        tool->on_deactivate(ctx);
        QCOMPARE(count_items<StrokeItem>(scene), 1);
        QCOMPARE(scene.undo_stack->count(), before + 1);
        // A release arriving after the switch is not this tool's and must not touch the stroke.
        tool->on_release(QPointF(300, 200), ctx);
        QCOMPARE(scene.undo_stack->count(), before + 1);
        QCOMPARE(screen.stale_pixels(), 0);
        scene.undo_stack->undo();
        QCOMPARE(count_items<StrokeItem>(scene), 0);
        QCOMPARE(screen.stale_pixels(), 0);
    }

    // Focus stolen while the button was down: the release never arrives. The next press keeps the
    // previous stroke as released.
    void aPressWithoutThePreviousReleaseKeepsBothStrokes_data() { switchingToolsMidStrokeKeepsTheStroke_data(); }
    void aPressWithoutThePreviousReleaseKeepsBothStrokes() {
        QFETCH(QString, kind);
        CanvasScene scene(gradient_image(), QRectF(0, 0, W, H), false);
        Screen screen(&scene);
        auto ctx = canvas_context(scene);
        std::unique_ptr<Tool> tool = kind == "pen" ? std::unique_ptr<Tool>(new PenTool) : std::unique_ptr<Tool>(new HighlighterTool);
        const int before = scene.undo_stack->count();
        tool->on_press(QPointF(40, 60), Qt::LeftButton, ctx);
        for (const auto &[pos, straight] : gesture().mid(0, 40)) tool->on_move(pos, ctx);
        tool->on_press(QPointF(200, 200), Qt::LeftButton, ctx);
        for (int i = 1; i < 30; ++i) tool->on_move(QPointF(200 + i * 4, 200 - i * 2), ctx);
        tool->on_release(QPointF(316, 142), ctx);
        QCOMPARE(count_items<StrokeItem>(scene), 2);
        QCOMPARE(scene.undo_stack->count(), before + 2);
        QCOMPARE(screen.stale_pixels(), 0);
    }
};

LOGIC_SUITE(FreehandTests)
#include "test_freehand.moc"
