#include "canvas/canvas_host.h"
#include "canvas/scene.h"
#include "clipboard/ui/widgets/item_drag.h"
#include "collage/collage_action_bar.h"
#include "collage/collage_annotator.h"
#include "collage/collage_canvas.h"
#include "collage/collage_card.h"
#include "collage/collage_entry.h"
#include "collage/collage_import.h"
#include "collage/collage_list.h"
#include "collage/collage_crop.h"
#include "collage/collage_mode_switch.h"
#include "collage/collage_preview.h"
#include "collage/collage_setting_button.h"
#include "collage/collage_settings_panel.h"
#include "collage/collage_thumb.h"
#include "collage/collage_window.h"
#include "core/background_tasks.h"
#include "core/drag_out.h"
#include "core/i18n.h"
#include "core/platform_utils.h"
#include "core/ui_scale.h"
#include "pin/pin_manager.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "tools/controller.h"
#include "tools/mosaic.h"
#include "ui/base_settings_panel.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/fluent_dialog.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/fluent_lite/titlebar.h"
#include "ui/motion.h"
#include "ui/reorderable_rows.h"
#include "ui/wait_bar.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QGraphicsView>
#include <QGuiApplication>
#include <QLabel>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QColorDialog>
#include <QFileDialog>
#include <QImageReader>
#include <QHelpEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <cmath>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QWheelEvent>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

using namespace jietuba;
using namespace jietuba::collage;

namespace {
QImage solid(int width, int height, QColor color) {
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(color);
    return image;
}

QList<NewImage> two_images() { return {{"red", solid(100, 50, Qt::red)}, {"blue", solid(60, 50, Qt::blue)}}; }

// 画布的鼠标事件由视口收。
QWidget *event_target(QWidget *widget) {
    auto *view = qobject_cast<QGraphicsView *>(widget);
    return view ? view->viewport() : widget;
}

void send_mouse(QWidget *widget, QEvent::Type type, const QPointF &pos, Qt::MouseButton button = Qt::LeftButton, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    const Qt::MouseButtons buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : button;
    QMouseEvent event(type, pos, widget->mapToGlobal(pos), button, buttons, modifiers);
    QApplication::sendEvent(event_target(widget), &event);
}

void click(QWidget *widget, const QPointF &pos, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    send_mouse(widget, QEvent::MouseButtonPress, pos, Qt::LeftButton, modifiers);
    send_mouse(widget, QEvent::MouseButtonRelease, pos, Qt::LeftButton, modifiers);
}

// 自由模式的文档加预览，预览随文档的改动同步，和窗口里一样。默认三张 100×100 的图在 (0,0)、(300,0)、(0,300)。
struct FreeBoard {
    CollageDocument document;
    CollagePreview preview{&document};
    quint64 a = 0, b = 0, c = 0;

    void setup(const QList<QPoint> &positions = {QPoint(0, 0), QPoint(300, 0), QPoint(0, 300)}, const QSize &size = QSize(100, 100)) {
        preview.resize(800, 600);
        preview.show();
        QVERIFY(QTest::qWaitForWindowExposed(&preview));
        const QColor colors[3] = {Qt::red, Qt::green, Qt::blue};
        QList<NewImage> images;
        for (int i = 0; i < positions.size(); ++i) images.append({QString("img%1").arg(i), solid(size.width(), size.height(), colors[i % 3])});
        const QList<quint64> ids = document.add_images(images);
        document.set_mode(Mode::Free);
        QHash<quint64, QRect> rects;
        for (int i = 0; i < ids.size(); ++i) rects.insert(ids[i], QRect(positions[i], size));
        document.set_free_rects(rects);
        QObject::connect(&document, &CollageDocument::changed, &preview, [this] { preview.sync(); });
        preview.sync(true);
        document.clear_history();
        a = ids.value(0);
        b = ids.value(1);
        c = ids.value(2);
    }
    QRect rect_of(quint64 id) const {
        const auto *image = document.state().find(id);
        return QRect(image->pos, image->size);
    }
    // 图在控件里的位置。
    QRectF widget_rect(quint64 id) const { return preview.to_widget(document.layout().rects[document.state().index_of(id)]); }
    QPointF center_of(quint64 id) const { return widget_rect(id).center(); }
};

QList<quint64> ids_of(const CollageDocument &document) {
    QList<quint64> ids;
    for (const auto &image : document.state().images) ids << image.id;
    return ids;
}

// 面板和预览要看到可视状态：显示出来并等窗口出现。
// 屏幕可用区域的大小：窗口的默认和最小尺寸不会超过它。
QSize available_screen() {
    auto *screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    return screen->availableGeometry().size();
}

template <typename Widget> void expose(Widget &widget) {
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));
}
}

class CollageWindowTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;

    struct Recorder {
        QList<QImage> copied;
        QList<QImage> saved;
        QStringList save_names;
        QList<QImage> pinned;
        bool save_result = true;
        bool pin_result = true;
    };

    QPointer<CollageWindow> make_window(Recorder &recorder) {
        auto *window = new CollageWindow;
        window->delivery.copy = [&recorder](const QImage &image) { recorder.copied << image; };
        window->delivery.save = [&recorder](QWidget *, const QImage &image, const QString &name, std::function<void(bool)> done) {
            recorder.saved << image;
            recorder.save_names << name;
            done(recorder.save_result);
        };
        window->delivery.pin = [&recorder](const QImage &image) {
            recorder.pinned << image;
            return recorder.pin_result;
        };
        window->history = {};
        window->show();
        return window;
    }

    // 关窗，问要不要丢掉没保存的拼图就答应。
    static void discard(CollageWindow *window) {
        window->close();
        if (auto *card = window->card()) card->trigger(1);
    }

    void settle() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
    }

    void init() {
        settings_->clear();
        // 多数用例按纵向写；默认是自由，另有用例看它。
        config_->set_collage_mode("vertical");
        // 不去碰剪贴板历史：要测候选条的用例自己给一个来源。
        config_->set_clipboard_enabled(false);
    }

    void cleanup() {
        for (auto *widget : QApplication::topLevelWidgets()) {
            if (auto *window = qobject_cast<CollageWindow *>(widget)) discard(window);
            else widget->close();
        }
        settle();
    }

    // ---- 左栏列表 ----

    void draggingAThumbnailReordersAndAPlainClickDoesNot() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(140, 600);
        list.show();
        document.add_images({{"1", solid(100, 60, Qt::red)}, {"2", solid(100, 60, Qt::green)}, {"3", solid(100, 60, Qt::blue)}});
        list.sync();
        QVERIFY(QTest::qWaitForWindowExposed(&list));
        const auto ids = ids_of(document);
        QSignalSpy dragged(&list, &CollageList::order_dragged);
        auto *first = list.rows()[0];
        const QPointF start = first->thumb_rect().center();
        const auto move_to = [&](double y) {
            QMouseEvent event(QEvent::MouseMove, start, first->mapToGlobal(QPointF(start.x(), y)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            const QPointF local = first->mapFromGlobal(event.globalPosition());
            QMouseEvent placed(QEvent::MouseMove, local, event.globalPosition(), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(first, &placed);
        };
        send_mouse(first, QEvent::MouseButtonPress, start);
        move_to(start.y() + 2);
        send_mouse(first, QEvent::MouseButtonRelease, start);
        QCOMPARE(dragged.size(), 0);
        send_mouse(first, QEvent::MouseButtonPress, start);
        move_to(start.y() + 2 * first->height() + 10);
        send_mouse(first, QEvent::MouseButtonRelease, start);
        QCOMPARE(dragged.size(), 1);
        QCOMPARE(dragged[0][0].value<QList<quint64>>(), QList<quint64>({ids[1], ids[2], ids[0]}));
    }

    // ---- 预览 ----

    void draggingAGapChangesItsSpacingAsOneUndoStep() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(800, 600);
        expose(preview);
        document.add_images({{"a", solid(100, 100, Qt::red)}, {"b", solid(100, 100, Qt::blue)}});
        document.set_per_gap(true);
        document.set_image_gap(1, 20);
        preview.sync(true);
        document.clear_history();
        const QPointF bubble = preview.gap_bubble(0).center();
        send_mouse(&preview, QEvent::MouseMove, bubble, Qt::NoButton);
        QCOMPARE(preview.hovered_gap(), 0);
        send_mouse(&preview, QEvent::MouseButtonPress, bubble);
        send_mouse(&preview, QEvent::MouseMove, bubble + QPointF(0, 6));
        send_mouse(&preview, QEvent::MouseMove, bubble + QPointF(0, 10));
        send_mouse(&preview, QEvent::MouseButtonRelease, bubble + QPointF(0, 10));
        QCOMPARE(document.state().images[1].gap, 30);
        QCOMPARE(document.history_size(), 1);
        QVERIFY(document.undo());
        QCOMPARE(document.state().images[1].gap, 20);
        QVERIFY(!preview.gap_editor()->isVisible());
    }

    // ---- 自由模式：选中框、拖动、缩放、对齐 ----

    void aLayerPickedInTheListIsDraggedFromUnderAnother() {
        FreeBoard board;
        board.setup({QPoint(0, 0), QPoint(50, 50), QPoint(300, 300)});
        auto &preview = board.preview;
        const auto drag = [&](const QPointF &from, const QPointF &by) {
            send_mouse(&preview, QEvent::MouseButtonPress, from);
            send_mouse(&preview, QEvent::MouseMove, from + by, Qt::LeftButton, Qt::ControlModifier);
            send_mouse(&preview, QEvent::MouseButtonRelease, from + by);
        };
        const auto at = [&](int x, int y) { return preview.to_widget(QRect(x, y, 1, 1)).center(); };
        // 左栏选中被盖住的 b：在重叠处拖动，动的是 b。
        preview.set_selection({board.b});
        drag(at(75, 75), QPointF(10, 5));
        QCOMPARE(board.rect_of(board.b), QRect(60, 55, 100, 100));
        QCOMPARE(board.rect_of(board.a), QRect(0, 0, 100, 100));
        QCOMPARE(preview.selection(), QSet<quint64>({board.b}));
        // 原地点一下换成看得见的 a。
        click(&preview, at(80, 80));
        QCOMPARE(preview.selection(), QSet<quint64>({board.a}));
        // 在画布上点中 b 之后，按在 a 上拖的是 a。
        click(&preview, at(130, 130));
        QCOMPARE(preview.selection(), QSet<quint64>({board.b}));
        drag(at(80, 80), QPointF(-10, 0));
        QCOMPARE(board.rect_of(board.b).size(), QSize(100, 100));
        QCOMPARE(preview.selection(), QSet<quint64>({board.a}));
        // 画布上点中之后又在左栏点了同一层，也算左栏指定的。
        click(&preview, preview.to_widget(board.document.layout().rects[1]).bottomRight() - QPointF(25, 25));
        QCOMPARE(preview.selection(), QSet<quint64>({board.b}));
        preview.set_selection({board.b});
        const QRect before = board.rect_of(board.b);
        const QRectF overlap = board.widget_rect(board.a).intersected(board.widget_rect(board.b));
        drag(overlap.center(), QPointF(7, 0));
        QCOMPARE(board.rect_of(board.b), before.translated(7, 0));
    }

    void transparentPixelsLetTheLayerBelowBeHit() {
        FreeBoard board;
        board.setup({QPoint(0, 0), QPoint(0, 0), QPoint(300, 300)});
        // a 盖在 b 上，左半边全透明。
        QImage half(100, 100, QImage::Format_ARGB32);
        half.fill(Qt::transparent);
        for (int y = 0; y < 100; ++y)
            for (int x = 50; x < 100; ++x) half.setPixelColor(x, y, Qt::red);
        QVERIFY(board.document.replace_pixels(board.a, half));
        auto &preview = board.preview;
        const auto at = [&](int x, int y) { return preview.to_widget(QRect(x, y, 1, 1)).center(); };
        click(&preview, at(75, 50));
        QCOMPARE(preview.selection(), QSet<quint64>({board.a}));
        // 选中 a 时从透明处拖，动的还是 a；只点一下换成透出来的 b。
        send_mouse(&preview, QEvent::MouseButtonPress, at(25, 50));
        send_mouse(&preview, QEvent::MouseMove, at(25, 50) + QPointF(10, 0), Qt::LeftButton, Qt::ControlModifier);
        send_mouse(&preview, QEvent::MouseButtonRelease, at(25, 50) + QPointF(10, 0));
        QCOMPARE(board.rect_of(board.a), QRect(10, 0, 100, 100));
        QCOMPARE(board.rect_of(board.b), QRect(0, 0, 100, 100));
        board.document.undo();
        click(&preview, at(25, 50));
        QCOMPARE(preview.selection(), QSet<quint64>({board.b}));
        // 底下没有别的图时，透明处点到的仍是 a。
        QVERIFY(board.document.set_layers_visible({board.b}, false));
        click(&preview, at(25, 50));
        QCOMPARE(preview.selection(), QSet<quint64>({board.a}));
    }

    void draggingAnImageMovesItAsOneUndoStep() {
        FreeBoard board;
        board.setup();
        const QPointF start = board.center_of(board.a);
        send_mouse(&board.preview, QEvent::MouseButtonPress, start);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(5, 5), Qt::LeftButton, Qt::ControlModifier);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(57, 31), Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(board.rect_of(board.a), QRect(57, 31, 100, 100));
        send_mouse(&board.preview, QEvent::MouseButtonRelease, start + QPointF(57, 31));
        QCOMPARE(board.rect_of(board.a), QRect(57, 31, 100, 100));
        QCOMPARE(board.rect_of(board.b), QRect(300, 0, 100, 100));
        QCOMPARE(board.preview.selection(), QSet<quint64>({board.a}));
        QCOMPARE(board.document.history_size(), 1);
        QVERIFY(board.document.undo());
        QCOMPARE(board.rect_of(board.a), QRect(0, 0, 100, 100));
    }

    void aClickWithoutMovingChangesNothing() {
        FreeBoard board;
        board.setup();
        click(&board.preview, board.center_of(board.a));
        send_mouse(&board.preview, QEvent::MouseButtonPress, board.center_of(board.a));
        send_mouse(&board.preview, QEvent::MouseMove, board.center_of(board.a) + QPointF(1, 1));
        send_mouse(&board.preview, QEvent::MouseButtonRelease, board.center_of(board.a));
        QCOMPARE(board.document.history_size(), 0);
        QCOMPARE(board.rect_of(board.a), QRect(0, 0, 100, 100));
    }

    void draggingSnapsToTheEdgesOfOtherImagesAndCtrlTurnsItOff() {
        FreeBoard board;
        board.setup();
        const QPointF start = board.center_of(board.a);
        send_mouse(&board.preview, QEvent::MouseButtonPress, start);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(10, 0));
        // 左边 297 离 b 的左边 300 差 3，吸过去；顶边本来就对齐。
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(297, 0));
        QCOMPARE(board.rect_of(board.a), QRect(300, 0, 100, 100));
        QVERIFY(board.preview.snap_guides().x_guides.contains(300));
        QVERIFY(board.preview.snap_guides().y_guides.contains(0));
        // 按住 Ctrl 不吸。
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(297, 0), Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(board.rect_of(board.a), QRect(297, 0, 100, 100));
        QVERIFY(board.preview.snap_guides().x_guides.isEmpty());
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(297, 0));
        send_mouse(&board.preview, QEvent::MouseButtonRelease, start + QPointF(297, 0));
        QVERIFY(board.preview.snap_guides().x_guides.isEmpty());
        QCOMPARE(board.document.history_size(), 1);
    }

    void escapeCancelsTheDragAndLeavesNoUndoStep() {
        FreeBoard board;
        board.setup();
        const QPointF start = board.center_of(board.a);
        send_mouse(&board.preview, QEvent::MouseButtonPress, start);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(40, 40), Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(board.rect_of(board.a), QRect(40, 40, 100, 100));
        QTest::keyClick(&board.preview, Qt::Key_Escape);
        QCOMPARE(board.rect_of(board.a), QRect(0, 0, 100, 100));
        QCOMPARE(board.document.history_size(), 0);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(80, 80), Qt::LeftButton, Qt::ControlModifier);
        send_mouse(&board.preview, QEvent::MouseButtonRelease, start + QPointF(80, 80));
        QCOMPARE(board.rect_of(board.a), QRect(0, 0, 100, 100));
    }

    void aSelectionOfSeveralMovesAndScalesTogether() {
        FreeBoard board;
        board.setup();
        click(&board.preview, board.center_of(board.a));
        click(&board.preview, board.center_of(board.b), Qt::ControlModifier);
        QCOMPARE(board.preview.selection(), QSet<quint64>({board.a, board.b}));
        const QPointF start = board.center_of(board.a);
        send_mouse(&board.preview, QEvent::MouseButtonPress, start);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(20, 30), Qt::LeftButton, Qt::ControlModifier);
        send_mouse(&board.preview, QEvent::MouseButtonRelease, start + QPointF(20, 30));
        QCOMPARE(board.rect_of(board.a), QRect(20, 30, 100, 100));
        QCOMPARE(board.rect_of(board.b), QRect(320, 30, 100, 100));
        QCOMPARE(board.preview.selection().size(), 2);
        QCOMPARE(board.document.history_size(), 1);
        // 外框是 20..420 × 30..130，右边的中点向右拖 200：比例 1.5，锚点是外框左边和中线 y = 80。
        const QRectF frame = board.preview.selection_frame();
        const QPointF edge(frame.right(), frame.center().y());
        send_mouse(&board.preview, QEvent::MouseButtonPress, edge);
        send_mouse(&board.preview, QEvent::MouseMove, edge + QPointF(200, 0));
        send_mouse(&board.preview, QEvent::MouseButtonRelease, edge + QPointF(200, 0));
        QCOMPARE(board.rect_of(board.a), QRect(20, 5, 150, 150));
        QCOMPARE(board.rect_of(board.b), QRect(470, 5, 150, 150));
    }

    void severalSelectedImagesShowTheAlignBarAndAlignToTheirOuterFrame() {
        FreeBoard board;
        board.setup();
        click(&board.preview, board.center_of(board.a));
        QVERIFY(board.preview.align_bar()->isHidden());
        click(&board.preview, board.center_of(board.b), Qt::ControlModifier);
        QVERIFY(!board.preview.align_bar()->isHidden());
        QVERIFY(board.preview.rect().contains(board.preview.align_bar()->geometry()));
        // 浮条靠右上角。
        QCOMPARE(board.preview.align_bar()->geometry().right() + 1 + dialog_scaled(10), board.preview.width());
        QVERIFY(board.preview.align_button(AlignKind::Left)->isEnabled());
        QVERIFY(!board.preview.distribute_button(true)->isEnabled());
        QVERIFY(!board.preview.distribute_button(false)->isEnabled());
        for (int i = 0; i < 8; ++i) {
            auto *button = i < 6 ? board.preview.align_button(AlignKind(i)) : board.preview.distribute_button(i == 6);
            QVERIFY(!button->icon().isNull());
            QVERIFY(!button->toolTip().isEmpty());
        }
        board.preview.align_button(AlignKind::Right)->click();
        QCOMPARE(board.rect_of(board.a), QRect(300, 0, 100, 100));
        QCOMPARE(board.rect_of(board.b), QRect(300, 0, 100, 100));
        QCOMPARE(board.document.history_size(), 1);
        QVERIFY(board.document.undo());
        board.preview.align_button(AlignKind::VCenter)->click();
        QCOMPARE(board.rect_of(board.a), QRect(0, 0, 100, 100));
        QCOMPARE(board.rect_of(board.b), QRect(300, 0, 100, 100));
        // 切到线性模式后浮条收起。
        board.document.set_mode(Mode::Vertical);
        QVERIFY(board.preview.align_bar()->isHidden());
    }

    void distributingNeedsThreeAndSpacesTheGapsEqually() {
        FreeBoard board;
        board.setup({QPoint(0, 0), QPoint(300, 0), QPoint(100, 300)});
        board.preview.set_selection({board.a, board.b, board.c});
        QVERIFY(!board.preview.align_bar()->isHidden());
        QVERIFY(board.preview.distribute_button(true)->isEnabled());
        board.preview.distribute_button(true)->click();
        // 按左边先后 a、c、b：外框 0..400，三张共 300 宽，两处缝隙各 50。
        QCOMPARE(board.rect_of(board.a), QRect(0, 0, 100, 100));
        QCOMPARE(board.rect_of(board.c), QRect(150, 300, 100, 100));
        QCOMPARE(board.rect_of(board.b), QRect(300, 0, 100, 100));
        board.preview.distribute_button(false)->click();
        // 按上边先后 a、b、c：外框 0..400，共 300 高，缝隙各 50。
        QCOMPARE(board.rect_of(board.a).y(), 0);
        QCOMPARE(board.rect_of(board.b).y(), 150);
        QCOMPARE(board.rect_of(board.c).y(), 300);
    }

    void arrowKeysNudgeTheSelectionAndAHeldKeyIsOneUndoStep() {
        FreeBoard board;
        board.setup();
        QTest::keyClick(&board.preview, Qt::Key_Right);
        QCOMPARE(board.rect_of(board.a), QRect(0, 0, 100, 100));
        click(&board.preview, board.center_of(board.a));
        QTest::keyClick(&board.preview, Qt::Key_Right);
        QCOMPARE(board.rect_of(board.a), QRect(1, 0, 100, 100));
        QTest::keyClick(&board.preview, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(board.rect_of(board.a), QRect(1, 10, 100, 100));
        QCOMPARE(board.document.history_size(), 2);
        QTest::keyPress(&board.preview, Qt::Key_Left);
        QTest::keyPress(&board.preview, Qt::Key_Left);
        QTest::keyPress(&board.preview, Qt::Key_Left);
        QTest::keyRelease(&board.preview, Qt::Key_Left);
        QCOMPARE(board.rect_of(board.a), QRect(-2, 10, 100, 100));
        QCOMPARE(board.document.history_size(), 3);
        QTest::keyClick(&board.preview, Qt::Key_Up);
        QCOMPARE(board.document.history_size(), 4);
        QTest::keyClick(&board.preview, Qt::Key_Up, Qt::ControlModifier);
        QCOMPARE(board.rect_of(board.a), QRect(-2, 9, 100, 100));
    }

    // ---- 设置面板 ----

    void alignmentSpacingAndMarginsReachTheDocument() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.show();
        document.add_images(two_images());
        panel.sync();
        QVERIFY(!panel.unify_spin->isEnabled());
        panel.unify_row(UnifyTarget::Custom)->click();
        QCOMPARE(document.state().layout.unify, UnifyTarget::Custom);
        panel.sync();
        QVERIFY(panel.unify_spin->isEnabled());
        QVERIFY(panel.unify_row(UnifyTarget::Custom)->isChecked());
        QVERIFY(!panel.unify_row(UnifyTarget::Off)->isChecked());
        panel.unify_spin->setValue(50);
        QCOMPARE(document.state().layout.unify_custom, 50);
        panel.align_vertical_switch->setCurrentItem("end");
        QCOMPARE(document.state().layout.align, Align::End);
        panel.gap_spin->setValue(12);
        QCOMPARE(document.state().layout.gap, 12);
        panel.gap_slider->setValue(40);
        QCOMPARE(document.state().layout.gap, 40);
        panel.gap_mode_switch->setCurrentItem("per_gap");
        QVERIFY(document.state().layout.per_gap);
        panel.sync();
        // 逐个调整时统一的间距不起作用，置灰。
        QVERIFY(!panel.gap_slider->isEnabled());
        panel.margin_spin->setValue(8);
        QCOMPARE(document.state().layout.margins, (Margins{8, 8, 8, 8}));
        panel.sync();
        panel.margin_more_button->setChecked(true);
        QVERIFY(panel.margin_top_spin->isVisibleTo(panel.popup_of(panel.canvas_button)));
        panel.margin_left_spin->setValue(3);
        QCOMPARE(document.state().layout.margins, (Margins{8, 8, 3, 8}));
        // 撤销后面板跟着回去。
        document.undo();
        panel.sync();
        QCOMPARE(panel.margin_left_spin->value(), 8);
    }

    void backgroundSwatchesAndFavouriteColours() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.show();
        document.add_images(two_images());
        panel.sync();
        const auto swatches = panel.swatches();
        QVERIFY(swatches.size() >= 4 + CollageSettingsPanel::default_favorite_colors().size());
        QVERIFY(swatches[1]->isChecked());
        swatches[2]->click();
        QCOMPARE(document.state().background.kind, BackgroundKind::White);
        QVERIFY(panel.swatches()[2]->isChecked());
        swatches[0]->click();
        QCOMPARE(document.state().background.kind, BackgroundKind::Transparent);
        // 新增常用色：取色器换成直接给颜色。
        const int before = panel.favorite_colors().size();
        panel.pick_color = [](const QColor &, QWidget *) { return std::optional<QColor>(QColor("#336699")); };
        // 「自定义…」在「更多」弹层里。
        auto *add = panel.color_popup()->custom_button();
        QVERIFY(add);
        add->click();
        QCOMPARE(panel.favorite_colors().size(), before + 1);
        QCOMPARE(panel.favorite_colors().last(), QString("#ff336699"));
        QCOMPARE(document.state().background.kind, BackgroundKind::Custom);
        QCOMPARE(document.state().background.color, QColor("#336699"));
        QCOMPARE(config_->get_collage_favorite_colors().last(), QString("#ff336699"));
        // 取消取色什么都不做。
        panel.pick_color = [](const QColor &, QWidget *) { return std::optional<QColor>(); };
        add->click();
        QCOMPARE(panel.favorite_colors().size(), before + 1);
        // 右键色块：删除。
        auto *swatch = panel.swatches().last();
        QContextMenuEvent event(QContextMenuEvent::Mouse, QPoint(3, 3), swatch->mapToGlobal(QPoint(3, 3)), Qt::NoModifier);
        QApplication::sendEvent(swatch, &event);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        for (auto *action : menu->actions())
            if (action->text() == "Delete color") action->trigger();
        menu->close();
        QCOMPARE(panel.favorite_colors().size(), before);
        // 删除后重建色块：旧的随之销毁，弹层里只剩现有的常用色。
        settle();
        QCOMPARE(panel.color_popup()->swatch_host()->findChildren<CollageSwatch *>().size(), before);
    }

    // ---- 窗口 ----

    void filesAddedToTheWindowAreSelectedAndListed() {
        Recorder recorder;
        auto window = make_window(recorder);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        solid(30, 20, Qt::red).save(dir_.filePath("one.png"));
        solid(10, 40, Qt::blue).save(dir_.filePath("two.png"));
        window->add_files({dir_.filePath("one.png"), dir_.filePath("two.png")});
        // 读文件在后台，界面不等。
        QVERIFY(window->working());
        QTRY_COMPARE(window->document()->image_count(), 2);
        QCOMPARE(window->list()->rows().size(), 2);
        QCOMPARE(window->list()->selection().size(), 2);
        QCOMPARE(window->preview()->selection(), window->list()->selection());
        QVERIFY(window->actions()->copy_button->isEnabled());
        // 一次加图是一条撤销记录：撤销回到空。
        window->document()->undo();
        QCOMPARE(window->document()->image_count(), 0);
        QVERIFY(!window->actions()->copy_button->isEnabled());
    }

    void importProblemsAreToldInASentence() {
        Recorder recorder;
        auto window = make_window(recorder);
        QVERIFY(QFile(dir_.filePath("notes.txt")).open(QIODevice::WriteOnly));
        QVERIFY(QFile(dir_.filePath("README")).open(QIODevice::WriteOnly));
        QFile broken(dir_.filePath("broken.png"));
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("x");
        broken.close();
        window->add_files({dir_.filePath("notes.txt"), dir_.filePath("README"), dir_.filePath("broken.png")});
        QTRY_VERIFY(!window->working());
        QCOMPARE(window->document()->image_count(), 0);
        QCOMPARE(window->last_toast(), QString("2 file(s) are not images (.txt, no extension) and were skipped; 1 image(s) could not be read"));
        QMimeData text;
        text.setText("hello");
        window->add_mime(&text, "x");
        QTRY_COMPARE(window->last_toast(), QString("No images to add"));
    }

    // 撤销、重做、删除跟着应用内快捷键的设置，标不标注都一样；换掉的旧键不再管用。
    void changedKeysWorkInAndOutOfAnnotation() {
        config_->set_inapp_undo("ctrl+shift+u");
        config_->set_inapp_redo("f6");
        config_->set_inapp_delete("ctrl+d");
        Recorder recorder;
        auto window = make_window(recorder);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->add_images(plain_images());
        const auto count = [&] { return window->document()->image_count(); };
        window->list()->set_selection({ids_of(*window->document())[0]});
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(count(), 2);
        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QCOMPARE(count(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(count(), 1);
        QTest::keyClick(window, Qt::Key_U, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(count(), 2);
        QTest::keyClick(window, Qt::Key_F6);
        QCOMPARE(count(), 1);
        QTest::keyClick(window, Qt::Key_U, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(count(), 2);

        annotate(*window);
        draw_box(*window, QRectF(20, 20, 60, 60));
        QCOMPARE(drawings(*window), 1);
        QTest::keyClick(window->preview(), Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(drawings(*window), 1);
        QTest::keyClick(window->preview(), Qt::Key_U, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(drawings(*window), 0);
        window->leave_annotation();
        // 窗口开着时改了键，马上按新的来。
        config_->set_inapp_undo("ctrl+z");
        window->document()->set_gap(5);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(window->document()->state().layout.gap, 0);
        // 确认卡片开着时不收。
        window->close();
        QVERIFY(window->card_open());
        const int before = window->document()->history_size();
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(window->document()->history_size(), before);
    }

    // 经典的「另存为」：落在设置里的保存目录；没写后缀时按选的类型存，已有同名文件先问。
    void theClassicSaveDialogFollowsTheSettings() {
        QTemporaryDir folder;
        config_->set_save_dialog_style("classic");
        config_->set_screenshot_save_path(folder.path());
        CollageWindow window;
        const QImage image = solid(30, 20, Qt::red);
        QString opened_in;
        const auto answer = [&](const QString &name, const QString &filter) {
            QTimer::singleShot(0, &window, [&, name, filter] {
                auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                opened_in = dialog->directory().absolutePath();
                dialog->selectNameFilter(filter);
                dialog->selectFile(folder.filePath(name));
                static_cast<QDialog *>(dialog)->done(QDialog::Accepted);
            });
        };
        std::optional<bool> saved;
        const auto done = [&saved](bool ok) { saved = ok; };
        answer("named", "JPG (*.jpg)");
        window.delivery.save(&window, image, "collage", done);
        QTRY_VERIFY(saved.has_value());
        QVERIFY(*saved);
        QCOMPARE(QDir(opened_in), QDir(folder.path()));
        QCOMPARE(QImageReader(folder.filePath("named.jpg")).format(), QByteArray("jpeg"));
        QVERIFY(!QFile::exists(folder.filePath("named.png")));
        // 再存一次同名的：选「取消」就不覆盖。
        const auto stamp = QFileInfo(folder.filePath("named.jpg")).lastModified();
        saved.reset();
        answer("named", "JPG (*.jpg)");
        QTimer poll;
        connect(&poll, &QTimer::timeout, &window, [&poll] {
            auto *box = qobject_cast<StandardDialog *>(QApplication::activeModalWidget());
            if (!box) return;
            poll.stop();
            box->reject();
        });
        poll.start(20);
        window.delivery.save(&window, solid(60, 20, Qt::blue), "collage", done);
        QTRY_VERIFY(saved.has_value());
        QVERIFY(!*saved);
        QCOMPARE(QFileInfo(folder.filePath("named.jpg")).lastModified(), stamp);
        QCOMPARE(QImage(folder.filePath("named.jpg")).width(), 30);
    }

    // 拼图设了固定位置就不问，直接按截图格式存进去，重名加序号；文件夹写不进去时照旧弹窗。
    void aFixedLocationSavesWithoutAsking() {
        QTemporaryDir folder;
        const QString own = folder.filePath("collages");
        config_->set_screenshot_save_path(folder.filePath("shots"));
        config_->set_screenshot_format("JPG");
        config_->set_save_dialog_style("classic");
        config_->set_collage_save_location("custom");
        config_->set_collage_save_path(own);
        const auto restore = qScopeGuard([this] {
            config_->set_collage_save_location("ask");
            config_->set_collage_save_path(QString());
            config_->set_screenshot_format("PNG");
        });
        CollageWindow window;
        std::optional<bool> saved;
        const auto done = [&saved](bool ok) { saved = ok; };
        for (int times = 0; times < 2; ++times) {
            saved.reset();
            window.delivery.save(&window, solid(30, 20, Qt::red), "collage", done);
            QTRY_VERIFY(saved.has_value());
            QVERIFY(*saved);
            QVERIFY(!QApplication::activeModalWidget());
        }
        QCOMPARE(QDir(own).entryList(QDir::Files), QStringList({"collage.jpg", "collage_1.jpg"}));
        QCOMPARE(QImageReader(QDir(own).filePath("collage.jpg")).format(), QByteArray("jpeg"));
        config_->set_collage_save_path(QDir(own).filePath("collage.jpg"));
        bool asked = false;
        QTimer::singleShot(0, &window, [&asked] {
            auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            asked = dialog;
            if (dialog) dialog->reject();
        });
        saved.reset();
        window.delivery.save(&window, solid(30, 20, Qt::red), "collage", done);
        QTRY_VERIFY(saved.has_value());
        QVERIFY(asked && !*saved);
    }

    void copyingBuildsTheCollageOffTheUiThread() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        QVERIFY(window->busy());
        // 生成中再点输出被忽略。
        QVERIFY(!window->start_output(CollageWindow::Output::Save));
        QTRY_COMPARE(recorder.copied.size(), 1);
        QVERIFY(!window->busy());
        // 纵向、居中：100×50 在上、60×50 居中在下，画布 100 × 100。
        const QImage &image = recorder.copied[0];
        QCOMPARE(image.size(), QSize(100, 100));
        QCOMPARE(image.pixelColor(50, 25), QColor(Qt::red));
        QCOMPARE(image.pixelColor(50, 75), QColor(Qt::blue));
        QCOMPARE(window->last_toast(), QString("Collage copied"));
    }

    // ---- 标注 ----

private:
    // 点「标注」，显示绘制工具。
    void annotate(CollageWindow &window) {
        window.actions()->annotate_button->click();
        QVERIFY(window.annotating());
        QApplication::processEvents();
    }
    // 各标注层里一共有几处标注。
    int drawings(CollageWindow &window) {
        int count = 0;
        for (const auto &layer : window.document()->state().layers) count += int(window.preview()->canvas()->items_in(layer.id).size());
        return count;
    }
    // 在标注画布上从图像坐标 from 拖到 to。
    void draw(CollageWindow &window, const QPointF &from, const QPointF &to) {
        auto *view = window.preview();
        const auto at = [view](const QPointF &point) { return view->mapFromScene(point); };
        QTest::mousePress(view->viewport(), Qt::LeftButton, {}, at(from));
        QTest::mouseMove(view->viewport(), at((from + to) / 2));
        QTest::mouseMove(view->viewport(), at(to));
        QTest::mouseRelease(view->viewport(), Qt::LeftButton, {}, at(to));
    }
    // 选方框工具画一个框。
    void draw_box(CollageWindow &window, const QRectF &box) {
        window.annotator()->toolbar()->select_tool("rect");
        draw(window, box.topLeft(), box.bottomRight());
        QVERIFY(drawings(window) > 0);
    }
    QList<NewImage> plain_images() { return {{"a", solid(400, 200, Qt::white)}, {"b", solid(400, 200, Qt::white)}}; }

private slots:
    // 画布再大，画标注、加图层、挪图、缩放都不会多出一整张画布大小的缓冲（10000 × 10000 要 381 MiB）。
    void editingAHugeCanvasTakesNoBufferOfItsSize() {
#ifdef Q_OS_WIN
        const auto memory = [] {
            PROCESS_MEMORY_COUNTERS_EX counters{};
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof(counters));
            return counters;
        };
#else
        // The peak resident size, in bytes.
        const auto memory = [] {
            rusage usage{};
            getrusage(RUSAGE_SELF, &usage);
            return quint64(usage.ru_maxrss);
        };
#endif
        const auto edit = [&](int edge) {
            Recorder recorder;
            auto window = make_window(recorder);
            window->document()->set_mode(Mode::Free);
            window->add_images({{"base", solid(240, 120, Qt::white)}, {"cover", solid(80, 100, Qt::blue)}});
            const auto ids = ids_of(*window->document());
            QVERIFY(window->document()->set_free_rects({{ids[0], QRect(0, 0, 240, 120)}, {ids[1], QRect(100, 0, 80, 100)}}));
            QVERIFY(window->document()->set_margins({.bottom = edge - 120, .right = edge - 240}));
            QCOMPARE(window->document()->layout().canvas, QSize(edge, edge));
            annotate(*window);
            const auto at = [edge](double x, double y) { return QPointF(x, y) * edge; };
            window->annotator()->toolbar()->select_tool("arrow");
            for (int i = 0; i < 100; ++i) draw(*window, at(0.03 + i % 10 * 0.095, 0.03 + i / 10 * 0.095), at(0.08 + i % 10 * 0.095, 0.07 + i / 10 * 0.095));
            QCOMPARE(drawings(*window), 100);
            window->annotator()->toolbar()->select_tool("mosaic");
            draw(*window, at(0.1, 0.1), at(0.4, 0.3));
            for (int i = 0; i < 10; ++i) QVERIFY(window->preview()->canvas()->add_layer());
            QVERIFY(window->document()->set_free_rects({{ids[1], QRect(120, 10, 80, 100)}}));
            window->preview()->actual_size();
            window->preview()->fit();
            QApplication::processEvents();
            // 超过分享上限的只能保存，标注照样能画。
            QCOMPARE(window->actions()->copy_button->isEnabled(), edge < 5000);
            QVERIFY(window->actions()->save_button->isEnabled());
            discard(window);
            settle();
        };
        // 和小画布比，别的开销（字体、图标、覆盖率插桩）两边都有。
        edit(1000);
        if (QTest::currentTestFailed()) return;
        const auto usual = memory();
        edit(10000);
        if (QTest::currentTestFailed()) return;
        const auto huge = memory();
        constexpr quint64 allowed = 64ull << 20;
#ifdef Q_OS_WIN
        QVERIFY2(huge.PeakPagefileUsage < usual.PeakPagefileUsage + allowed, qPrintable(QString::number((huge.PeakPagefileUsage - usual.PeakPagefileUsage) >> 20)));
#else
        QVERIFY2(huge < usual + allowed, qPrintable(QString::number((huge - usual) >> 20)));
#endif
    }

    // 事情做到一半就关窗口：不崩、不留控件，也不再交付。
    void closingInTheMiddleOfAnythingIsSafe_data() {
        QTest::addColumn<QString>("doing");
        for (const char *name : {"typing", "drawing", "dragging a layer", "after a new branch of history", "erasing", "exporting"}) QTest::newRow(name) << name;
    }

    void closingInTheMiddleOfAnythingIsSafe() {
        QFETCH(QString, doing);
        const auto restore = qScopeGuard([this, mosaic = config_->get_tool_settings("mosaic")->to_dict()] { config_->update_settings("mosaic", mosaic); });
        settle();
        const qsizetype before = QApplication::allWidgets().size();
        for (int round = 0; round < 4; ++round) {
            Recorder recorder;
            auto window = make_window(recorder);
            window->add_images({{"a", solid(1600, 900, Qt::white)}, {"b", solid(1600, 900, Qt::blue)}});
            annotate(*window);
            draw_box(*window, QRectF(100, 100, 600, 500));
            auto *preview = window->preview();
            const auto at = [&](const QPointF &point) { return QPointF(preview->mapFromScene(point)); };
            const quint64 layer = window->document()->state().layers[0].id;
            if (doing == "typing") {
                window->annotator()->toolbar()->select_tool("text");
                QTest::mouseClick(preview->viewport(), Qt::LeftButton, {}, at({300, 1200}).toPoint());
                QTest::keyClicks(preview->viewport(), "half");
                QVERIFY(preview->is_text_editing());
            } else if (doing == "drawing") {
                send_mouse(preview, QEvent::MouseButtonPress, at({300, 1200}));
                send_mouse(preview, QEvent::MouseMove, at({600, 1500}));
            } else if (doing == "dragging a layer") {
                window->leave_annotation();
                send_mouse(preview, QEvent::MouseButtonPress, at({100, 300}));
                send_mouse(preview, QEvent::MouseMove, at({400, 500}));
            } else if (doing == "after a new branch of history") {
                window->remove_layers({layer});
                window->undo();
                window->undo();
                QCOMPARE(drawings(*window), 0);
                draw_box(*window, QRectF(200, 200, 300, 300));
            } else if (doing == "erasing") {
                config_->update_settings("mosaic", {{"style", MosaicTool::STYLE_SMART_ERASE}, {"draw_mode", MosaicTool::MODE_RECT}});
                window->annotator()->toolbar()->select_tool("mosaic");
                draw(*window, QPointF(50, 50), QPointF(1500, 1700));
                QCOMPARE(drawings(*window), 2);
            } else {
                QVERIFY(window->start_output(CollageWindow::Output::Copy));
                QVERIFY(window->busy());
            }
            discard(window);
            settle();
            QVERIFY(!window);
            // 后台的结果这时才回来，也不会找已经没了的窗口。
            QTest::qWait(30);
            QVERIFY(recorder.copied.isEmpty());
        }
        QCOMPARE(QApplication::allWidgets().size(), before);
    }

    void theSelectedDrawingLayerIsTheOneEdited() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        const auto images = ids_of(*window->document());
        auto *canvas = window->preview()->canvas();
        const quint64 lower = canvas->add_layer(), upper = canvas->add_layer();
        const auto enter_from = [&](quint64 layer) {
            click(window->list()->row_of(layer), QPointF(60, 20));
            annotate(*window);
            const auto selection = window->list()->selection();
            const quint64 active = canvas->active_layer();
            window->leave_annotation();
            return selection == QSet<quint64>{active} ? active : 0;
        };
        // 选着标注层就画在那层；选着图片画在第一个标注层，哪怕上面还盖着图。
        QCOMPARE(enter_from(lower), lower);
        QCOMPARE(enter_from(images[0]), upper);
        QVERIFY(window->document()->bring_to_front({images[1]}));
        QCOMPARE(enter_from(images[1]), upper);
        // 第一个藏起来了：用下一个能画的。
        QVERIFY(window->document()->set_layers_visible({upper}, false));
        QCOMPARE(enter_from(images[0]), lower);
        // 直接选了锁定的层：不换到别处，落笔时说明原因。
        QVERIFY(window->document()->set_layers_visible({upper}, true));
        QVERIFY(window->document()->set_layers_locked({lower}, true));
        click(window->list()->row_of(lower), QPointF(60, 20));
        annotate(*window);
        window->annotator()->toolbar()->select_tool("rect");
        draw(*window, QPointF(120, 300), QPointF(160, 340));
        QCOMPARE(drawings(*window), 0);
        QCOMPARE(window->last_toast(), QString("This layer is hidden or locked"));
        // 标注中点左栏另一层就换过去。
        click(window->list()->row_of(upper), QPointF(60, 20));
        draw(*window, QPointF(120, 300), QPointF(160, 340));
        QCOMPARE(canvas->items_in(upper).size(), 1);
        // 点空白处不换层，左栏仍指着正在画的那层。
        emit window->list()->selection_changed({});
        QCOMPARE(canvas->active_layer(), upper);
        QCOMPARE(window->list()->selection(), QSet<quint64>{upper});
    }

    // 标注时拖动左栏只换标注层之间的先后，图片还在原来的位置。
    void draggingDrawingLayersLeavesTheImagesInPlace() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        const auto images = ids_of(*window->document());
        auto *canvas = window->preview()->canvas();
        const quint64 lower = canvas->add_layer(), upper = canvas->add_layer();
        QVERIFY(window->document()->set_order({upper, images[0], lower, images[1]}));
        annotate(*window);
        auto *rows = window->list()->row_list();
        rows->set_rows({window->list()->row_of(lower), window->list()->row_of(upper)});
        emit rows->reordered();
        QList<quint64> order;
        for (const auto &layer : window->document()->state().layers) order << layer.id;
        QCOMPARE(order, (QList<quint64>{lower, images[0], upper, images[1]}));
        QCOMPARE(ids_of(*window->document()), images);
        QCOMPARE(window->list()->rows()[0]->id(), lower);
        window->undo();
        QCOMPARE(window->list()->rows()[0]->id(), upper);
    }

    void rowsHideLockAndRemoveTheirLayer() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 200, 200));
        window->leave_annotation();
        const quint64 layer = window->document()->state().layers[0].id;
        const auto row = [&] { return window->list()->row_of(layer); };
        row()->eye_button()->click();
        QVERIFY(!window->document()->state().layers[0].visible);
        QVERIFY(!row()->layer_visible() && !row()->eye_button()->isHidden());
        // 隐藏的图层不输出。
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(recorder.copied.size(), 1);
        QCOMPARE(recorder.copied[0].pixelColor(100, 200), QColor(Qt::white));
        row()->eye_button()->click();
        QVERIFY(row()->layer_visible());

        QVERIFY(window->document()->set_layers_locked({layer}, true));
        QVERIFY(!row()->lock_button()->isHidden() && row()->remove_button()->isHidden());
        window->list()->set_selection({layer});
        window->remove_selected();
        QCOMPARE(window->document()->state().layers.size(), 3);
        QCOMPARE(window->last_toast(), QString("This layer is hidden or locked"));
        row()->lock_button()->click();
        QVERIFY(!row()->layer_locked());
        row()->remove_button()->click();
        QCOMPARE(window->document()->state().layers.size(), 2);
        QCOMPARE(drawings(*window), 0);
        // 一次撤销把图层和里面的标注都找回来。
        window->undo();
        QCOMPARE(window->document()->state().layers.size(), 3);
        QCOMPARE(drawings(*window), 1);
    }

    void aDrawingLayerMovesAndResizesAsAWhole() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 100, 100));
        window->leave_annotation();
        auto *preview = window->preview();
        auto *canvas = preview->canvas();
        const quint64 layer = window->document()->state().layers[0].id;
        const QRectF before = canvas->layer_bounds(layer);
        const auto at = [&](const QPointF &point) { return QPointF(preview->mapFromScene(point)); };
        const auto drag = [&](const QPointF &from, const QPointF &to) {
            send_mouse(preview, QEvent::MouseButtonPress, from);
            send_mouse(preview, QEvent::MouseMove, (from + to) / 2);
            send_mouse(preview, QEvent::MouseMove, to);
            send_mouse(preview, QEvent::MouseButtonRelease, to);
        };
        // 点框线选中整层；拖它，图片不动。
        click(preview, at(QPointF(100, 130)));
        QCOMPARE(window->list()->selection(), QSet<quint64>{layer});
        const auto rects = window->document()->layout().rects;
        const int steps = window->document()->history_size();
        drag(at(QPointF(100, 130)), at(QPointF(150, 180)));
        QCOMPARE(window->document()->history_size(), steps + 1);
        const QRectF moved = canvas->layer_bounds(layer);
        QVERIFY(QLineF(moved.topLeft(), before.topLeft() + QPointF(50, 50)).length() < 4);
        QCOMPARE(moved.size(), before.size());
        QCOMPARE(window->document()->layout().rects, rects);
        // 框里的空处也能拖。
        drag(at(moved.center()), at(moved.center() + QPointF(-30, 0)));
        QVERIFY(std::abs(canvas->layer_bounds(layer).x() - moved.x() + 30) < 3);
        window->undo();
        // 拖右下角的手柄：左上角不动，等比放大。
        const QRectF frame = preview->selection_frame();
        drag(frame.bottomRight(), frame.bottomRight() + frame.bottomRight() - frame.topLeft());
        const QRectF scaled_up = canvas->layer_bounds(layer);
        QVERIFY2(std::abs(scaled_up.width() / moved.width() - 2) < 0.05, qPrintable(QString::number(scaled_up.width() / moved.width())));
        QVERIFY(QLineF(scaled_up.topLeft(), moved.topLeft()).length() < 3);
        window->undo();
        window->undo();
        QCOMPARE(canvas->layer_bounds(layer), before);
        // 方向键也能挪，松手算一步。
        QTest::keyPress(preview, Qt::Key_Right);
        QTest::keyPress(preview, Qt::Key_Right);
        QTest::keyRelease(preview, Qt::Key_Right);
        QVERIFY(canvas->layer_bounds(layer).x() > before.x());
        window->undo();
        QCOMPARE(canvas->layer_bounds(layer), before);
        // 拖到一半按 Esc 放弃。
        send_mouse(preview, QEvent::MouseButtonPress, at(QPointF(100, 130)));
        send_mouse(preview, QEvent::MouseMove, at(QPointF(200, 230)));
        QTest::keyClick(preview, Qt::Key_Escape);
        send_mouse(preview, QEvent::MouseButtonRelease, at(QPointF(200, 230)));
        QCOMPARE(canvas->layer_bounds(layer), before);
    }

    void aPictureAndADrawingMoveTogetherAsOneStep() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->document()->set_mode(Mode::Free);
        window->add_images({{"a", solid(400, 300, Qt::white)}});
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 100, 100));
        window->leave_annotation();
        auto *preview = window->preview();
        const quint64 layer = window->document()->state().layers[0].id;
        const quint64 image = window->document()->state().images[0].id;
        const QPoint image_at = window->document()->state().images[0].pos;
        const auto on_image = [&] {
            const QRectF bounds = preview->canvas()->layer_bounds(layer);
            const auto &to_canvas = window->document()->layout().scene_to_canvas;
            return to_canvas.mapRect(bounds).topLeft() - QPointF(window->document()->layout().rects[0].topLeft());
        };
        const QPointF offset = on_image();
        QTest::keyClick(preview, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(preview->selection(), (QSet<quint64>{layer, image}));
        const int steps = window->document()->history_size();
        const QPointF from = preview->canvas_rect().center() + QPointF(60, 60);
        send_mouse(preview, QEvent::MouseButtonPress, from);
        send_mouse(preview, QEvent::MouseMove, from + QPointF(20, 10));
        send_mouse(preview, QEvent::MouseMove, from + QPointF(40, 20));
        send_mouse(preview, QEvent::MouseButtonRelease, from + QPointF(40, 20));
        QVERIFY(window->document()->state().images[0].pos != image_at);
        QCOMPARE(window->document()->history_size(), steps + 1);
        QVERIFY(QLineF(on_image(), offset).length() < 0.01);
        window->undo();
        QCOMPARE(window->document()->state().images[0].pos, image_at);
        QVERIFY(QLineF(on_image(), offset).length() < 0.01);
    }

    // 自由画的笔迹和文字也能双击改：笔迹选中，文字直接进入输入。
    void strokesAndTextsAreEditedByADoubleClickToo() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        auto *preview = window->preview();
        window->annotator()->toolbar()->select_tool("pen");
        draw(*window, QPointF(50, 50), QPointF(250, 50));
        window->annotator()->toolbar()->select_tool("text");
        QTest::mouseClick(preview->viewport(), Qt::LeftButton, {}, preview->mapFromScene(QPointF(60, 250)));
        QVERIFY(preview->is_text_editing());
        QTest::keyClicks(preview->viewport(), "hello");
        window->leave_annotation();
        QCOMPARE(drawings(*window), 2);
        QVERIFY(!preview->is_text_editing());

        const auto twice = [&](const QPointF &point) {
            const QPointF at = preview->mapFromScene(point);
            click(preview, at);
            send_mouse(preview, QEvent::MouseButtonDblClick, at);
            send_mouse(preview, QEvent::MouseButtonRelease, at);
        };
        twice(QPointF(150, 50));
        QCOMPARE(window->annotator()->toolbar()->current_tool, std::optional<QString>("pen"));
        QVERIFY(preview->selected_drawing_item());
        window->leave_annotation();
        QVERIFY(!preview->selected_drawing_item());

        const quint64 layer = window->document()->state().layers[0].id;
        QRectF text;
        for (auto *item : preview->canvas()->items_in(layer))
            if (dynamic_cast<QGraphicsTextItem *>(item)) text = item->sceneBoundingRect();
        QVERIFY(!text.isEmpty());
        twice(text.center());
        QCOMPARE(window->annotator()->toolbar()->current_tool, std::optional<QString>("text"));
        QVERIFY(preview->is_text_editing());
        QTest::keyClick(preview->viewport(), Qt::Key_End);
        QTest::keyClicks(preview->viewport(), "!");
        QTest::keyClick(preview, Qt::Key_Escape);
        QVERIFY(!preview->is_text_editing());
        QString content;
        for (auto *item : preview->canvas()->items_in(layer))
            if (auto *found = dynamic_cast<QGraphicsTextItem *>(item)) content = found->toPlainText();
        QCOMPARE(content, QString("hello!"));
    }

    // 图片都删掉后标注还在画布上，可以接着改和输出。
    void onlyAnnotationsLeftIsStillACollage() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 200, 200));
        window->leave_annotation();
        const auto ids = ids_of(*window->document());
        window->remove_layers(QSet<quint64>(ids.begin(), ids.end()));
        QCOMPARE(window->document()->state().layers.size(), 1);
        QVERIFY(window->list()->isVisible() && window->preview()->empty_guide()->isHidden());
        QVERIFY(window->actions()->annotate_button->isEnabled() && window->has_unsaved_work());
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(recorder.copied.size(), 1);
        QCOMPARE(recorder.copied[0].size(), QSize(400, 400));
        window->list()->select_all();
        window->remove_selected();
        QVERIFY(window->list()->isHidden() && !window->preview()->empty_guide()->isHidden());
        QVERIFY(!window->has_unsaved_work());
    }

    // 交付后删掉的图，历史一清就放掉像素：判断改没改过不用留着它。
    void aDeliveredCollageDoesNotHoldRemovedPictures() {
        Recorder recorder;
        auto window = make_window(recorder);
        auto buffer = std::make_shared<std::vector<uchar>>(size_t(400) * 300 * 4, 255);
        const std::weak_ptr<std::vector<uchar>> watched = buffer;
        {
            QImage picture(buffer->data(), 400, 300, QImage::Format_ARGB32_Premultiplied,
                           [](void *data) { delete static_cast<std::shared_ptr<std::vector<uchar>> *>(data); }, new std::shared_ptr<std::vector<uchar>>(buffer));
            buffer.reset();
            window->document()->add_images({{"big", picture}});
        }
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        QTRY_COMPARE(recorder.copied.size(), 1);
        QVERIFY(!window->has_unsaved_work());
        QVERIFY(!watched.expired());
        const auto ids = ids_of(*window->document());
        window->remove_layers(QSet<quint64>(ids.begin(), ids.end()));
        window->document()->clear_history();
        QTRY_VERIFY(watched.expired());
    }

    // 图的总像素到上限后不再加图，提示有几张没进来；已有的不受影响。
    void aFullCollageTurnsNewImagesAway() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        const int before = window->document()->image_count();
        QVERIFY(before > 0);
        // 一像素一位的图：像素数超过上限，内存只有约 65 MB。
        const QImage huge(30000, 18000, QImage::Format_Mono);
        QVERIFY(collage::pixel_count(huge.size()) > collage::MAX_TOTAL_PIXELS);
        window->add_images({{"huge", huge}, {"after", QImage(10, 10, QImage::Format_RGB32)}});
        QCOMPARE(window->document()->image_count(), before);
        QCOMPARE(window->last_toast(), QString("2 image(s) were not added: the collage is full (about 2 GB of images)"));
    }

private:
    // 拖着 mime 进窗口再放下；返回窗口肯不肯收。
    static bool drag_in(CollageWindow &window, QMimeData &mime) {
        QDragEnterEvent enter(QPointF(50, 50), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&window, &enter);
        if (!enter.isAccepted()) return false;
        QDropEvent drop(QPointF(50, 50), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&window, &drop);
        [&] { QTRY_VERIFY(!window.working()); }();
        return true;
    }
    static clipboard::ClipboardItem history_item(qint64 id, const QString &type, const QString &content, const QString &image_id = {}) {
        clipboard::ClipboardItem item;
        item.id = id;
        item.content_type = type;
        item.content = content;
        if (!image_id.isEmpty()) item.image_id = image_id;
        return item;
    }

private slots:
    // 从本程序的钉图、剪贴板拖进来，和从资源管理器拖文件一样。
    void imagesDraggedFromPinsAndTheClipboardAreAdded_data() {
        QTest::addColumn<QString>("what");
        QTest::addColumn<bool>("accepted");
        QTest::addColumn<QList<QSize>>("sizes");
        QTest::newRow("a pinned image") << "pin" << true << QList<QSize>{{21, 11}};
        QTest::newRow("a pinned animation") << "animation" << true << QList<QSize>{{24, 14}};
        QTest::newRow("a card of files") << "card" << true << QList<QSize>{{31, 11}, {32, 12}};
        QTest::newRow("one clipboard image") << "one" << true << QList<QSize>{{41, 11}};
        QTest::newRow("several clipboard images") << "several" << true << QList<QSize>{{43, 13}, {41, 11}, {42, 12}};
        QTest::newRow("copied files") << "files" << true << QList<QSize>{{31, 11}, {32, 12}};
        QTest::newRow("an image, a text and copied files") << "mixed" << true << QList<QSize>{{41, 11}, {31, 11}};
        QTest::newRow("only text") << "text" << false << QList<QSize>{};
    }
    void imagesDraggedFromPinsAndTheClipboardAreAdded() {
        QFETCH(QString, what);
        QFETCH(bool, accepted);
        QFETCH(QList<QSize>, sizes);
        QTemporaryDir dir;
        const QString library = dir.filePath("images");
        QVERIFY(QDir().mkpath(library));
        for (int i = 1; i <= 3; ++i) QVERIFY(solid(40 + i, 10 + i, Qt::red).save(library + QString("/id%1.png").arg(i)));
        for (int i = 1; i <= 2; ++i) QVERIFY(solid(30 + i, 10 + i, Qt::blue).save(dir.filePath(QString("f%1.png").arg(i))));
        const auto image = [](int i) { return history_item(i, "image", {}, QString("id%1").arg(i)); };
        const QString f1 = dir.filePath("f1.png"), f2 = dir.filePath("f2.png");
        DragOutContent content;
        if (what == "pin") {
            content.image = ready_value(solid(21, 11, Qt::green));
            content.made_files = {{"pin.jpg", [](const QString &path) { return solid(21, 11, Qt::green).save(path); }}};
        } else if (what == "animation") {
            content.made_files = {{"moving.gif", [](const QString &path) { return solid(24, 14, Qt::green).save(path, "PNG"); }}};
        } else if (what == "card") {
            content.files = {f1, f2};
        } else {
            QList<clipboard::ClipboardItem> items;
            const auto files = history_item(9, "file", QString::fromUtf8(QJsonDocument(QJsonObject{{"files", QJsonArray{f1, f2}}}).toJson()));
            const auto one_file = history_item(9, "file", QString::fromUtf8(QJsonDocument(QJsonObject{{"files", QJsonArray{f1}}}).toJson()));
            if (what == "one") items = {image(1)};
            else if (what == "several") items = {image(3), image(1), image(2)};
            else if (what == "files") items = {files};
            else if (what == "mixed") items = {image(1), history_item(5, "text", "words"), one_file};
            else items = {history_item(5, "text", "words")};
            content = clipboard::ItemDragMimeData::content(items, library);
        }
        Recorder recorder;
        auto window = make_window(recorder);
        DragOutMimeData mime(content, dir.filePath("drag"));
        QCOMPARE(drag_in(*window, mime), accepted);
        QList<QSize> added;
        for (const auto &entry : window->document()->state().images) added << entry.pixels.size();
        std::sort(added.begin(), added.end(), [&](const QSize &a, const QSize &b) { return sizes.indexOf(a) < sizes.indexOf(b); });
        QCOMPARE(added, sizes);
        if (what == "several") QCOMPARE(window->document()->state().images[0].pixels.size(), sizes[0]);
    }

    // 透明像素原样进来：背景选透明时输出仍透明，自动背景时铺上底色。
    void draggedTransparencyIsKept_data() {
        QTest::addColumn<QString>("what");
        for (const char *what : {"file", "pin", "clipboard"}) QTest::newRow(what) << what;
    }
    void draggedTransparencyIsKept() {
        QFETCH(QString, what);
        QImage sticker(40, 40, QImage::Format_ARGB32);
        sticker.fill(Qt::transparent);
        for (int y = 10; y < 30; ++y)
            for (int x = 10; x < 30; ++x) sticker.setPixelColor(x, y, x < 20 ? QColor(255, 0, 0) : QColor(255, 0, 0, 128));
        QTemporaryDir dir;
        QVERIFY(sticker.save(dir.filePath("id1.png")));
        Recorder recorder;
        auto window = make_window(recorder);
        QMimeData file;
        file.setUrls({QUrl::fromLocalFile(dir.filePath("id1.png"))});
        DragOutContent content;
        content.image = ready_value(sticker.convertToFormat(QImage::Format_ARGB32_Premultiplied));
        DragOutMimeData pin(content, dir.filePath("drag"));
        DragOutMimeData item(clipboard::ItemDragMimeData::content({history_item(1, "image", {}, "id1")}, dir.path()), dir.filePath("drag"));
        QVERIFY(drag_in(*window, what == "file" ? file : what == "pin" ? static_cast<QMimeData &>(pin) : item));
        QCOMPARE(window->document()->image_count(), 1);
        const QImage added = window->document()->state().images[0].pixels;
        QCOMPARE(added.pixelColor(2, 2).alpha(), 0);
        QCOMPARE(added.pixelColor(25, 15).alpha(), 128);
        const auto output = [&](collage::BackgroundKind kind) {
            window->document()->set_background({kind});
            recorder.copied.clear();
            window->start_output(CollageWindow::Output::Copy);
            [&] { QTRY_COMPARE(recorder.copied.size(), 1); }();
            return recorder.copied.value(0);
        };
        const QImage clear = output(collage::BackgroundKind::Transparent);
        QCOMPARE(clear.pixelColor(2, 2).alpha(), 0);
        QCOMPARE(clear.pixelColor(25, 15).alpha(), 128);
        QCOMPARE(clear.pixelColor(15, 15), QColor(255, 0, 0));
        // 四边全透明，取不到颜色：自动背景是白色。
        const QImage filled = output(collage::BackgroundKind::Auto);
        QCOMPARE(filled.pixelColor(2, 2), QColor(Qt::white));
    }

    void annotationsAreInEveryOutput() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 200, 200));
        QVERIFY(window->has_unsaved_work());
        QSignalSpy done(window, &CollageWindow::output_done);
        window->actions()->copy_button->click();
        QTRY_COMPARE(done.size(), 1);
        window->actions()->save_button->click();
        QTRY_COMPARE(done.size(), 2);
        window->actions()->pin_button->click();
        QTRY_COMPARE(done.size(), 3);
        for (const QImage &image : {recorder.copied.value(0), recorder.saved.value(0), recorder.pinned.value(0)}) {
            QCOMPARE(image.size(), QSize(400, 400));
            QVERIFY(image.pixelColor(100, 200) != QColor(Qt::white));
            QCOMPARE(image.pixelColor(20, 20), QColor(Qt::white));
            QCOMPARE(image.pixelColor(200, 200), QColor(Qt::white));
        }
        // 交付之后还在标注，可以接着画；带走了的不再算没保存。
        QVERIFY(window->annotating());
        QVERIFY(!window->has_unsaved_work());
        window->undo();
        QVERIFY(window->has_unsaved_work());
        // 又回到交付时的样子。
        window->redo();
        QVERIFY(!window->has_unsaved_work());
    }

    // 改间距、加图、换背景都不碰标注，也不再问要不要清掉。
    void changingTheCollageKeepsTheAnnotations() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 200, 200));
        window->leave_annotation();
        window->document()->set_gap(30);
        window->document()->set_background({BackgroundKind::Black});
        window->add_images({{"c", solid(400, 100, Qt::white)}});
        window->request_annotate();
        QVERIFY(window->annotating() && !window->card());
        QCOMPARE(drawings(*window), 1);
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(recorder.copied.size(), 1);
        QCOMPARE(recorder.copied[0].size(), QSize(400, 560));
        QVERIFY(recorder.copied[0].pixelColor(100, 150) != QColor(Qt::white));
    }

    void undoAndEscapeActOnTheAnnotationsWhileAnnotating() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        auto *page = window->annotator();
        auto *view = window->preview();
        draw_box(*window, QRectF(100, 100, 200, 200));
        QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(drawings(*window), 0);
        QCOMPARE(window->document()->image_count(), 2);
        QTest::keyClick(view, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(drawings(*window), 1);
        // 工具键和截图里一样；Esc 放下工具，再按不会离开标注。
        QTest::keyClick(view, Qt::Key_A);
        QCOMPARE(page->toolbar()->current_tool, std::optional<QString>("arrow"));
        QTest::keyClick(view, Qt::Key_Escape);
        QVERIFY(!page->toolbar()->current_tool);
        QTest::keyClick(view, Qt::Key_Escape);
        QVERIFY(window->annotating());
        QTest::keyClick(view, Qt::Key_C, Qt::ControlModifier);
        QTRY_COMPARE(recorder.copied.size(), 1);
        QVERIFY(recorder.copied[0].pixelColor(100, 200) != QColor(Qt::white));
        QTest::keyClick(view, Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE(recorder.saved.size(), 1);
        // 收起工具后撤销的还是同一份历史：先是标注，再是加图。
        window->leave_annotation();
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(drawings(*window), 0);
        QCOMPARE(window->document()->image_count(), 2);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(window->document()->image_count(), 0);
    }

    // ---- 复制单张、关闭确认、超大警告 ----

    void aSingleImageCanBeCopiedFromTheMenu() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        const auto ids = ids_of(*window->document());
        window->list()->set_selection({ids[1]});
        window->show_context_menu(ids[1], QPoint(100, 100));
        QMenu *menu = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *candidate = qobject_cast<QMenu *>(widget); candidate && candidate->isVisible()) menu = candidate;
        QVERIFY(menu);
        QAction *copy = nullptr;
        for (auto *action : menu->actions())
            if (action->text() == "Copy this image") copy = action;
        QVERIFY(copy);
        copy->trigger();
        QCOMPARE(recorder.copied.size(), 1);
        QCOMPARE(recorder.copied[0], window->document()->state().images[1].pixels);
        QCOMPARE(window->last_toast(), QString("Image copied"));
        // 同一份：不是整张拼图，也不重新合成。
        QCOMPARE(recorder.copied[0].size(), QSize(60, 50));
        menu->close();
        // 选了两张就没有这一项。
        window->list()->set_selection({ids[0], ids[1]});
        window->show_context_menu(ids[0], QPoint(100, 100));
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *candidate = qobject_cast<QMenu *>(widget); candidate && candidate->isVisible()) {
                for (auto *action : candidate->actions()) QVERIFY(action->text() != "Copy this image");
                candidate->close();
            }
    }

    // ---- 剪贴板历史候选条 ----

    // 三张候选：缩略图 8×6，完整图 80×60 / 160×120 / 40×30（第三张读不出来时给空图）。
    static collage::HistorySource fake_history(QList<qint64> ids, int *calls = nullptr, int *last_limit = nullptr) {
        collage::HistorySource source;
        source.recent = [ids, calls, last_limit](int limit) {
            if (calls) ++*calls;
            if (last_limit) *last_limit = limit;
            QList<collage::HistoryImage> images;
            int minutes = 0;
            for (const qint64 id : ids) images.append({id, solid(8, 6, Qt::green), QDateTime(QDate(2026, 12, 20), QTime(10, 0)).addSecs(-60 * minutes++), "chrome.exe"});
            return images;
        };
        source.full = [](qint64 id) {
            switch (id) {
            case 11: return solid(80, 60, Qt::red);
            case 12: return solid(160, 120, Qt::blue);
            default: return QImage();
            }
        };
        return source;
    }

    void theClipboardHistorySourceIsEmptyWhenThereIsNoHistory() {
        const auto source = collage::clipboard_history_source();
        // 剪贴板功能关着：不打开数据库。
        config_->set_clipboard_enabled(false);
        QVERIFY(!source.ready());
        // 开着但历史里没有图片（测试沙盒里的数据库是空的）。
        config_->set_clipboard_enabled(true);
        QVERIFY(source.recent(12).isEmpty());
        QVERIFY(source.full(999999).isNull());
    }

    void clickingCandidatesInThePlusPopupAddsTheFullImages() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images({{"first", solid(20, 20, Qt::red)}});
        window->history = fake_history({11, 12, 13});
        window->refresh_history();
        auto *popup = window->add_popup();
        QTRY_COMPARE(popup->grid()->item_count(), 3);
        QApplication::processEvents();
        QTest::mouseClick(window->list()->add_tile(), Qt::LeftButton);
        QVERIFY(popup->isVisible());
        // 弹层在「+」右边，不盖住左栏。
        QVERIFY(popup->panel_geometry().left() > window->list()->add_tile()->mapToGlobal(QPoint(0, 0)).x());
        QVERIFY(!popup->grid()->item_button(1)->added());
        popup->grid()->item_button(1)->click();
        QTRY_COMPARE(window->document()->image_count(), 2);
        QCOMPARE(window->document()->state().images[1].pixels.size(), QSize(160, 120));
        QVERIFY(window->document()->state().images[1].name.startsWith("Clipboard"));
        // 加过的打勾，弹层还开着，可以接着点。
        QVERIFY(popup->grid()->item_button(1)->added());
        QVERIFY(!popup->grid()->item_button(0)->added());
        QVERIFY(popup->isVisible());
        popup->grid()->item_button(0)->click();
        QTRY_COMPARE(window->document()->image_count(), 3);
        QCOMPARE(window->document()->state().images[2].pixels.size(), QSize(80, 60));
        // 从拼图里拿掉，勾也去掉；撤销又回来。
        window->document()->remove_layers({ids_of(*window->document())[1]});
        QVERIFY(!popup->grid()->item_button(1)->added());
        window->document()->undo();
        QVERIFY(popup->grid()->item_button(1)->added());
        // 「选择文件…」收起弹层，开文件对话框。
        popup->files_button()->click();
        QVERIFY(!popup->isVisible());
        auto *dialog = window->findChild<QFileDialog *>();
        QVERIFY(dialog);
        dialog->reject();
    }

    // 读历史、解码、读文件和处理大图都不在界面线程做。
    void slowWorkRunsOffTheUiThread() {
        Recorder recorder;
        auto window = make_window(recorder);
        std::atomic<bool> recent_on_ui{false}, full_on_ui{false};
        const auto fake = fake_history({11, 12});
        window->history.recent = [&, fake](int limit) {
            if (QThread::isMainThread()) recent_on_ui = true;
            return fake.recent(limit);
        };
        window->history.full = [&, fake](qint64 id) {
            if (QThread::isMainThread()) full_on_ui = true;
            return fake.full(id);
        };
        window->refresh_history();
        QTRY_COMPARE(window->preview()->guide_grid()->item_count(), 2);
        window->add_from_history(11);
        QTRY_COMPARE(window->document()->image_count(), 1);
        QVERIFY(!recent_on_ui && !full_on_ui);
        // 大图旋转：调用马上返回，结果随后才到；中间再点一次接着上一次转。
        window->add_images({{"large", solid(3000, 1600, Qt::red)}});
        const quint64 id = ids_of(*window->document())[1];
        window->list()->set_selection({id});
        window->document()->clear_history();
        window->transform_selected(Transform::RotateRight);
        QVERIFY(window->working());
        QCOMPARE(window->document()->state().find(id)->pixels.size(), QSize(3000, 1600));
        window->transform_selected(Transform::FlipHorizontal);
        // 处理完才生成，复制出去的是转过之后的样子。
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        QTRY_COMPARE_WITH_TIMEOUT(recorder.copied.size(), 1, 10000);
        QCOMPARE(window->document()->state().find(id)->pixels.size(), QSize(1600, 3000));
        QCOMPARE(window->document()->history_size(), 2);
        QCOMPARE(recorder.copied[0].size(), QSize(1600, 3060));
    }

    // 处理期间图被删了：结果丢掉，不把图变回来。
    void anEditOfARemovedImageIsDropped() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images({{"large", solid(3000, 1600, Qt::red)}, {"small", solid(10, 10, Qt::blue)}});
        const auto ids = ids_of(*window->document());
        window->list()->set_selection({ids[0]});
        window->transform_selected(Transform::RotateRight);
        window->document()->remove_layers({ids[0]});
        QTRY_VERIFY(!window->working());
        QCOMPARE(window->document()->image_count(), 1);
        window->document()->undo();
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(3000, 1600));
    }

    // ---- 旋转、翻转、裁切 ----

    void selectedImagesRotateAndFlipInOneStep() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        const auto ids = ids_of(*window->document());
        window->document()->clear_history();
        window->list()->set_selection({ids[0], ids[1]});
        window->transform_selected(Transform::RotateRight);
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(50, 100));
        QCOMPARE(window->document()->state().images[1].pixels.size(), QSize(50, 60));
        QCOMPARE(window->document()->history_size(), 1);
        // 只转选中的。
        window->list()->set_selection({ids[1]});
        window->transform_selected(Transform::RotateLeft);
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(50, 100));
        QCOMPARE(window->document()->state().images[1].pixels.size(), QSize(60, 50));
        window->transform_selected(Transform::FlipHorizontal);
        QCOMPARE(window->document()->history_size(), 3);
        // 原图不变：还原后回到导入时的样子。
        QCOMPARE(window->document()->state().images[0].original.size(), QSize(100, 50));
        window->document()->undo();
        window->document()->undo();
        window->document()->undo();
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(100, 50));
        // 没选中什么都不做。
        window->list()->set_selection({});
        window->transform_selected(Transform::RotateLeft);
        QVERIFY(!window->document()->can_undo());
    }

    void restoringBringsBackTheImportedPixels() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        const auto ids = ids_of(*window->document());
        window->list()->set_selection({ids[0], ids[1]});
        window->transform_selected(Transform::RotateRight);
        window->document()->clear_history();
        window->restore_selected_pixels();
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(100, 50));
        QCOMPARE(window->document()->state().images[1].pixels.size(), QSize(60, 50));
        QCOMPARE(window->document()->history_size(), 1);
        // 没改过的不动，也不留撤销记录。
        window->document()->clear_history();
        window->restore_selected_pixels();
        QVERIFY(!window->document()->can_undo());
    }

    void cropAsksForTheEdgesThenTrimsTheImage() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        const auto ids = ids_of(*window->document());
        // 不是一张时不开卡片。
        window->list()->set_selection({ids[0], ids[1]});
        window->crop_selected();
        QVERIFY(!window->card());
        window->list()->set_selection({ids[0]});
        window->crop_selected();
        auto *card = window->card();
        QVERIFY(card);
        auto *editor = card->card()->findChild<CollageCropEditor *>();
        QVERIFY(editor);
        QCOMPARE(editor->result_size(), QSize(100, 50));
        editor->spin(Qt::LeftEdge)->setValue(10);
        editor->spin(Qt::TopEdge)->setValue(5);
        editor->spin(Qt::RightEdge)->setValue(20);
        QCOMPARE(editor->trim(), QMargins(10, 5, 20, 0));
        QCOMPARE(editor->result_size(), QSize(70, 45));
        QCOMPARE(editor->result_text(), QString("Result: 70 × 45 px"));
        // 取消：什么都没变。
        card->trigger(0);
        settle();
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(100, 50));
        window->crop_selected();
        window->card()->card()->findChild<CollageCropEditor *>()->set_trim(QMargins(10, 5, 20, 0));
        window->card()->trigger(1);
        settle();
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(70, 45));
        QCOMPARE(window->document()->state().images[0].original.size(), QSize(100, 50));
        // 在裁过的图上再裁。
        window->crop_selected();
        auto *again = window->card()->card()->findChild<CollageCropEditor *>();
        QCOMPARE(again->result_size(), QSize(70, 45));
        again->spin(Qt::BottomEdge)->setValue(5);
        window->card()->trigger(1);
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(70, 40));
        // 什么都没裁：不留撤销记录。
        window->document()->clear_history();
        window->crop_selected();
        window->card()->trigger(1);
        QVERIFY(!window->document()->can_undo());
    }

    void closingAnUnsavedCollageAsksFirst() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->close();
        // 空窗口直接关。
        settle();
        QVERIFY(!window);
        window = make_window(recorder);
        window->add_images(two_images());
        QVERIFY(window->has_unsaved_work());
        window->close();
        settle();
        QVERIFY(window);
        QVERIFY(window->isVisible());
        auto *card = window->card();
        QVERIFY(card);
        // 取消，再关还是问。
        card->trigger(0);
        settle();
        QVERIFY(window->isVisible());
        window->close();
        settle();
        QVERIFY(window->card());
        window->card()->trigger(1);
        settle();
        QVERIFY(!window);
        QCOMPARE(CollageWindow::existing(), nullptr);
    }

    void aCopiedOrSavedCollageClosesWithoutAsking() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QSignalSpy done(window, &CollageWindow::output_done);
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(done.size(), 1);
        QVERIFY(!window->has_unsaved_work());
        // 带走之后又改了，就又有没带走的改动。
        window->document()->set_gap(5);
        QVERIFY(window->has_unsaved_work());
        window->start_output(CollageWindow::Output::Save);
        QTRY_COMPARE(done.size(), 2);
        QVERIFY(!window->has_unsaved_work());
        window->close();
        settle();
        QVERIFY(!window);
    }

    void aCancelledSaveStillCountsAsUnsaved() {
        Recorder recorder;
        recorder.save_result = false;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QSignalSpy done(window, &CollageWindow::output_done);
        window->start_output(CollageWindow::Output::Save);
        QTRY_COMPARE(done.size(), 1);
        QVERIFY(window->has_unsaved_work());
    }

    void aSideBecomingTooLongAsksAndCancelUndoesTheChange() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        window->document()->clear_history();
        window->document()->set_fixed_width(30000);
        QVERIFY(window->document()->layout().oversize());
        auto *card = window->card();
        QVERIFY(card);
        QCOMPARE(card->buttons().size(), 2);
        card->trigger(0);
        settle();
        QCOMPARE(window->document()->state().layout.fixed_width, 0);
        QVERIFY(!window->document()->layout().oversize());
        // 保留：不撤销，再改还在超长的状态里不再问。
        window->document()->set_fixed_width(30000);
        QVERIFY(window->card());
        window->card()->trigger(1);
        settle();
        QCOMPARE(window->document()->state().layout.fixed_width, 30000);
        window->document()->set_gap(3);
        QVERIFY(!window->card());
        // 回到正常再超长又问。
        window->document()->set_fixed_width(0);
        window->document()->set_fixed_width(30000);
        QVERIFY(window->card());
        window->card()->dismiss();
    }

    // 提示开着时又加了图：取消不能把新加的图撤掉。
    void cancellingTheLongCollageWarningLeavesALaterChangeAlone() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        window->document()->set_fixed_width(30000);
        QPointer<CollageCard> card = window->card();
        QVERIFY(card);
        window->document()->add_images({{"late", solid(100, 50, Qt::green)}});
        QCOMPARE(window->document()->image_count(), 3);
        card->trigger(0);
        settle();
        QCOMPARE(window->document()->image_count(), 3);
    }

    void outputsAreRefusedWithAReason() {
        Recorder recorder;
        auto window = make_window(recorder);
        QString reason;
        QVERIFY(!window->output_allowed(CollageWindow::Output::Copy, &reason));
        QCOMPARE(reason, QString("Add images first"));
        QVERIFY(!window->start_output(CollageWindow::Output::Copy));
        QCOMPARE(window->last_toast(), QString("Add images first"));
        window->add_images({{"a", solid(100, 50, Qt::red)}});
        QVERIFY(window->output_allowed(CollageWindow::Output::Copy));
        // 单边 30000 px：只能保存，复制、钉图、标注被拒。
        window->document()->set_fixed_width(30000);
        QVERIFY(window->document()->layout().oversize());
        QVERIFY(window->output_allowed(CollageWindow::Output::Save));
        QVERIFY(!window->output_allowed(CollageWindow::Output::Copy, &reason));
        // 100×50 固定宽 30000：放大 300 倍，30000 × 15000。
        QCOMPARE(reason, QString("This collage is 30000 × 15000 px. Copying and pinning allow at most 29000 px on a side and 60 million pixels; save it as a file instead."));
        QVERIFY(!window->output_allowed(CollageWindow::Output::Pin));
        // 标注不把整张图交出去，不受这个限制。
        QVERIFY(window->actions()->annotate_button->isEnabled());
        QVERIFY(window->panel()->fixed_width_check->isChecked());
    }

    // 默认的钉图：小于 30 的拼图会问一次，选否就没有钉图，窗口留着；选是才钉出来。
    void theRealPinDeliveryReportsWhetherAPinWasMade() {
        config_->set_pin_point_out_repeats(false);
        auto *manager = PinManager::instance();
        manager->close_all();
        QTimer answerer;
        bool accept = false;
        int asked = 0;
        connect(&answerer, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || dialog->windowTitle() != i18n_tr("Pin Too Small", "PinWindow")) return;
            ++asked;
            if (!accept) return dialog->reject();
            auto *box = dialog->findChild<DialogButtonRow *>();
            for (auto *button : box->buttons())
                if (box->buttonRole(button) == QDialogButtonBox::YesRole) button->click();
        });
        answerer.start(5);
        QPointer<CollageWindow> window = new CollageWindow;
        window->history = {};
        window->show();
        window->add_images({{"tiny", solid(20, 10, Qt::red)}});
        QVERIFY(window->output_allowed(CollageWindow::Output::Pin));
        QSignalSpy done(window.data(), &CollageWindow::output_done);
        window->start_output(CollageWindow::Output::Pin);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(asked, 1);
        QVERIFY(manager->get_all_pins().isEmpty());
        QVERIFY(window->isVisible());
        QVERIFY(window->has_unsaved_work());
        accept = true;
        window->start_output(CollageWindow::Output::Pin);
        QTRY_COMPARE(done.size(), 2);
        QCOMPARE(asked, 2);
        QCOMPARE(manager->get_all_pins().size(), 1);
        QCOMPARE(manager->get_all_pins()[0]->orig_size(), QSize(20, 10));
        QVERIFY(!window->has_unsaved_work());
        // 100×50 的拼图不用问。
        window->document()->remove_layers({window->document()->state().images[0].id});
        window->add_images({{"big", solid(100, 50, Qt::blue)}});
        window->start_output(CollageWindow::Output::Pin);
        QTRY_COMPARE(done.size(), 3);
        QCOMPARE(asked, 2);
        QCOMPARE(manager->get_all_pins().size(), 2);
        manager->close_all();
        settle();
    }

    // 合成期间发生的改动不算已交付：生成开始时的版本才是交出去的那份。
    void changesMadeWhileGeneratingStayUnsaved() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        window->add_images({{"green", solid(30, 30, Qt::green)}});
        QTRY_COMPARE(recorder.copied.size(), 1);
        // 交出去的是两张图的版本。
        QCOMPARE(recorder.copied[0].size(), QSize(100, 100));
        QCOMPARE(window->document()->image_count(), 3);
        QVERIFY(window->has_unsaved_work());
        // 再复制一次，没有新改动就带走了。
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        QTRY_COMPARE(recorder.copied.size(), 2);
        QVERIFY(!window->has_unsaved_work());
    }

    // 保存对话框自带事件循环，对话框期间窗口被关掉也不能再碰它。
    void aWindowClosedInsideTheSaveDialogIsNotTouchedAfterwards() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QPointer<CollageWindow> guard = window;
        window->delivery.save = [&recorder, guard](QWidget *, const QImage &image, const QString &, std::function<void(bool)> done) {
            recorder.saved << image;
            delete guard.data();
            done(true);
        };
        window->start_output(CollageWindow::Output::Save);
        QTRY_VERIFY(!guard);
        QCOMPARE(recorder.saved.size(), 1);
    }

    void cancellingWhileGeneratingDeliversNothing() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        window->show_busy_card();
        auto *busy = window->findChild<CollageCard *>();
        QVERIFY(busy);
        QCOMPARE(busy->buttons().size(), 1);
        busy->buttons()[0]->click();
        QVERIFY(!window->busy());
        QTest::qWait(150);
        QVERIFY(recorder.copied.isEmpty());
        // 取消之后可以再来一次。
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        QTRY_COMPARE(recorder.copied.size(), 1);
    }

    void switchingFromFreeToLinearAsksFirst() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        window->request_mode(Mode::Free);
        QCOMPARE(window->document()->state().layout.mode, Mode::Free);
        QVERIFY(!window->card());
        // Esc：留在自由模式。
        window->request_mode(Mode::Vertical);
        QVERIFY(window->card());
        QTest::keyClick(window->card(), Qt::Key_Escape);
        QCOMPARE(window->document()->state().layout.mode, Mode::Free);
        // 确认：切回去，可撤销。
        window->request_mode(Mode::Horizontal);
        QVERIFY(window->card());
        window->card()->buttons()[1]->click();
        QCOMPARE(window->document()->state().layout.mode, Mode::Horizontal);
        window->document()->undo();
        QCOMPARE(window->document()->state().layout.mode, Mode::Free);
    }

    void closingTheWindowWithAnOpenCardIsSafe() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        window->request_mode(Mode::Free);
        window->request_mode(Mode::Vertical);
        QVERIFY(window->card());
        discard(window);
        settle();
        QVERIFY(!window);
        QCOMPARE(CollageWindow::existing(), nullptr);
    }

    void aRejectedChangeTellsWhyAndTheWindowKeepsGoing() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images({{"a", solid(100, 100, Qt::red)}});
        window->panel()->fixed_width_check->setChecked(true);
        window->panel()->fixed_width_spin->setValue(2);
        QVERIFY(!window->last_toast().isEmpty());
        QCOMPARE(window->panel()->fixed_width_spin->value(), 100);
        QCOMPARE(window->document()->state().layout.fixed_width, 100);
    }

    void theWindowRemembersItsSettingsBetweenRuns() {
        Recorder recorder;
        {
            auto window = make_window(recorder);
            window->document()->set_mode(Mode::Horizontal);
            window->document()->set_align(Align::End);
            window->document()->set_gap(12);
            window->document()->set_background({BackgroundKind::Custom, QColor("#11223344")});
            window->document()->set_keep_aspect(false);
            window->resize(1300, 800);
            discard(window);
            settle();
        }
        QCOMPARE(config_->get_collage_mode(), QString("horizontal"));
        QCOMPARE(config_->get_collage_gap(), 12);
        QCOMPARE(config_->get_collage_window_size(), QString("1300,800"));
        auto window = make_window(recorder);
        const auto &state = window->document()->state();
        QCOMPARE(state.layout.mode, Mode::Horizontal);
        QCOMPARE(state.layout.align, Align::End);
        QCOMPARE(state.layout.gap, 12);
        QCOMPARE(state.background.kind, BackgroundKind::Custom);
        QCOMPARE(state.background.color, QColor("#11223344"));
        QVERIFY(!state.keep_aspect);
        // 记下的设置不留撤销记录。
        QVERIFY(!window->document()->can_undo());
    }

    // 读到一半关窗：结果丢弃，排着的不再读，也不崩。
    void closingWhileImagesAreReadStopsReading() {
        for (const bool from_history : {true, false}) {
            Recorder recorder;
            QPointer<CollageWindow> window = make_window(recorder);
            const auto reads = std::make_shared<std::atomic<int>>(0);
            if (from_history) {
                window->history.full = [reads](qint64) {
                    ++*reads;
                    QThread::msleep(30);
                    return QImage(10, 10, QImage::Format_RGB32);
                };
                window->add_history_images({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20});
                window->add_history_images({21, 22});
            } else {
                DragOutContent content;
                for (int i = 0; i < 20; ++i)
                    content.made_files.append({QString("p%1.png").arg(i), [reads](const QString &path) {
                                                   ++*reads;
                                                   QThread::msleep(30);
                                                   return QImage(10, 10, QImage::Format_RGB32).save(path);
                                               }});
                QTemporaryDir dir;
                DragOutMimeData mime(content, dir.path());
                window->add_mime(&mime, "x");
                window->add_files({dir.filePath("later.png")});
            }
            QTRY_VERIFY(reads->load() >= 1);
            discard(window);
            settle();
            QVERIFY(!window);
            const int at_close = reads->load();
            QTRY_VERIFY(!background_tasks::busy());
            settle();
            // 手头这张读完就停。
            QVERIFY2(reads->load() <= at_close + 2, qPrintable(QString::number(reads->load())));
        }
    }

    // 剪贴板里那几条有一条刚被删：其余照加，提示一张读不出来。
    void aHistoryImageDeletedMeanwhileIsSkipped() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->history.full = [](qint64 id) { return id == 2 ? QImage() : QImage(int(id) * 10, 10, QImage::Format_RGB32); };
        window->add_history_images({1, 2, 3});
        QTRY_VERIFY(!window->working());
        QCOMPARE(window->document()->image_count(), 2);
        QCOMPARE(window->document()->state().images[1].pixels.width(), 30);
        QCOMPARE(window->last_toast(), QString("1 image(s) could not be read"));
    }

    // 关之前要接着做的事：没保存时等用户答应，取消就不做，以后自己关窗也不会再做。
    void closingThenRunsOnlyWhenTheUserAgrees() {
        Recorder recorder;
        QPointer<CollageWindow> window = make_window(recorder);
        int done = 0;
        window->add_images(two_images());
        QVERIFY(!window->close_then([&done] { ++done; }));
        QVERIFY(window->card());
        window->card()->trigger(0);
        settle();
        QVERIFY(window && window->isVisible());
        QCOMPARE(done, 0);
        window->close();
        window->card()->trigger(1);
        settle();
        QVERIFY(!window);
        QCOMPARE(done, 0);
        window = make_window(recorder);
        window->add_images(two_images());
        QVERIFY(!window->close_then([&done] { ++done; }));
        window->card()->trigger(1);
        QCOMPARE(done, 1);
        settle();
        QVERIFY(!window);
        // 空窗口当场就关。
        window = make_window(recorder);
        QVERIFY(window->close_then([&done] { ++done; }));
        QCOMPARE(done, 1);
    }

    // 文字宽度要真实字体，离屏平台量不准；在 CMake 里以 collage_window_desktop 用 -platform windows 跑。
    void theWindowFitsEveryLanguageAtEveryWindowScale() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                for (const Mode mode : {Mode::Vertical, Mode::Horizontal, Mode::Free}) {
                    CollageWindow window;
                    window.document()->set_mode(mode);
                    window.document()->add_images(two_images());
                    window.document()->set_per_gap(true);
                    window.document()->set_unify(UnifyTarget::Custom, 80);
                    window.history = fake_history({11, 12, 13, 14, 15, 16, 17, 18, 19, 20});
                    window.show();
                    QVERIFY(QTest::qWaitForWindowExposed(&window));
                    window.resize(window.minimumSize());
                    QApplication::processEvents();
                    const QString where = QString("%1 at %2%, mode %3").arg(code).arg(percent).arg(int(mode));
                    auto *panel = window.panel();
                    // 工具栏一行放得下：每个控件拿到它要的宽度，不超出窗口。
                    for (QWidget *widget : std::initializer_list<QWidget *>{panel->mode_switch, panel->size_button, panel->gap_button, panel->auto_arrange_button, panel->background_button, panel->canvas_button, panel->undo_button, panel->redo_button}) {
                        if (widget->isHidden()) continue;
                        QVERIFY2(panel->rect().contains(widget->geometry()), qPrintable(where + ": a toolbar item leaves the window"));
                        QVERIFY2(widget->width() >= widget->sizeHint().width(), qPrintable(where + ": a toolbar item is squeezed"));
                    }
                    // 弹层里每段文字拿到它需要的宽度，弹层不超出屏幕。
                    for (auto *button : {panel->size_button, panel->gap_button, panel->auto_arrange_button, panel->background_button, panel->canvas_button}) {
                        if (button->isHidden()) continue;
                        if (button == panel->canvas_button) panel->margin_more_button->setChecked(true);
                        panel->toggle_popup(button);
                        QApplication::processEvents();
                        auto *popup = panel->popup_of(button);
                        QVERIFY2(popup->isVisible(), qPrintable(where + ": no popup"));
                        QList<QWidget *> texts;
                        for (auto *label : popup->findChildren<QLabel *>())
                            if (label->isVisibleTo(popup) && !label->text().isEmpty()) texts << label;
                        for (auto *child : popup->findChildren<QAbstractButton *>())
                            if (child->isVisibleTo(popup) && !child->text().isEmpty()) texts << child;
                        for (auto *spin : popup->findChildren<QSpinBox *>())
                            if (spin->isVisibleTo(popup)) texts << spin;
                        for (auto *swatch : popup->findChildren<CollageSwatch *>())
                            QVERIFY2(swatch->fontMetrics().horizontalAdvance(swatch->caption()) <= swatch->width(), qPrintable(QString("%1: %2 is cut").arg(where, swatch->caption())));
                        for (QWidget *text : texts)
                            QVERIFY2(text->width() >= text->sizeHint().width(), qPrintable(QString("%1: %2 is %3 wide, needs %4").arg(where, text->property("text").toString()).arg(text->width()).arg(text->sizeHint().width())));
                        QVERIFY2(window.screen()->availableGeometry().contains(popup->panel_geometry()), qPrintable(where + ": a popup leaves the screen"));
                        panel->close_popups();
                    }
                    // 自由模式多选时的对齐浮条放得进预览，不被挤出。
                    if (mode == Mode::Free) {
                        const auto &images = window.document()->state().images;
                        window.preview()->set_selection({images[0].id, images[1].id});
                        QApplication::processEvents();
                        auto *bar = window.preview()->align_bar();
                        QVERIFY2(!bar->isHidden(), qPrintable(where + ": no align bar"));
                        QVERIFY2(window.preview()->rect().contains(bar->geometry()), qPrintable(where + ": the align bar leaves the preview"));
                        QVERIFY2(bar->width() >= bar->sizeHint().width(), qPrintable(where + ": the align bar is squeezed"));
                        for (auto *label : bar->findChildren<QLabel *>()) QVERIFY2(label->width() >= label->sizeHint().width(), qPrintable(where + ": the align bar text is cut"));
                    }
                    // 「+」弹层：标题和按钮放得下，不超出屏幕。
                    QTRY_COMPARE(window.add_popup()->grid()->item_count(), 10);
                    window.open_add_popup();
                    QApplication::processEvents();
                    auto *add = window.add_popup();
                    QVERIFY2(add->isVisible(), qPrintable(where + ": no add popup"));
                    QVERIFY2(add->files_button()->width() >= add->files_button()->sizeHint().width(), qPrintable(where + ": the file button is cut"));
                    for (auto *label : add->findChildren<QLabel *>()) QVERIFY2(label->width() >= label->sizeHint().width(), qPrintable(where + ": the add popup title is cut"));
                    QVERIFY2(window.screen()->availableGeometry().contains(add->panel_geometry()), qPrintable(where + ": the add popup leaves the screen"));
                    add->hide();
                    // 空状态：标题、按钮和剪贴板图片都在预览内，不被截断。
                    window.document()->undo();
                    while (window.document()->image_count() > 0) window.document()->remove_layers({window.document()->state().images[0].id});
                    QApplication::processEvents();
                    auto *guide = window.preview()->empty_guide();
                    QVERIFY(guide->isVisible());
                    for (auto *label : guide->findChildren<QLabel *>()) {
                        QVERIFY2(label->width() >= label->sizeHint().width(), qPrintable(QString("%1: %2 is cut").arg(where, label->text())));
                        QVERIFY2(guide->rect().contains(label->geometry()), qPrintable(QString("%1: %2 leaves the preview").arg(where, label->text())));
                    }
                    QVERIFY2(guide->rect().contains(window.preview()->guide_grid()->geometry()), qPrintable(where + ": the clipboard images leave the preview"));
                    QVERIFY2(!window.preview()->guide_grid()->geometry().intersects(window.preview()->guide_add_button()->geometry()), qPrintable(where + ": the guide overlaps"));
                    // 窗口在最小宽度下不被撑宽。
                    QVERIFY2(window.width() <= window.minimumWidth(), qPrintable(QString("%1: the window is %2 wide").arg(where).arg(window.width())));
                    window.close();
                }
            }
        }
    }

    // ---- 入口 ----

    void everyEntryAddsToTheSameWindowInTheOrderGiven() {
        QVERIFY(!CollageWindow::existing());
        collage_entry::open_window();
        auto *window = CollageWindow::existing();
        QVERIFY(window && window->isVisible());
        QVERIFY(window->document()->state().images.isEmpty());
        // 空图跳过，其余按给的顺序。
        collage_entry::add_images({solid(30, 20, Qt::red), QImage(), solid(10, 10, Qt::blue)}, collage_entry::Source::Clipboard);
        QCOMPARE(CollageWindow::existing(), window);
        const auto &images = window->document()->state().images;
        QCOMPARE(images.size(), 2);
        QCOMPARE(images[0].pixels.size(), QSize(30, 20));
        QCOMPARE(images[1].pixels.size(), QSize(10, 10));
        QVERIFY(images[0].name.startsWith(i18n_tr("Clipboard", "CollageEntry") + " "));
        // 窗口开着时再来一张，仍是这个窗口。
        collage_entry::add_image(solid(5, 5, Qt::green), collage_entry::Source::Pin);
        QCOMPARE(CollageWindow::existing(), window);
        QCOMPARE(window->document()->state().images.size(), 3);
        // 只有空图时不加东西，窗口照样打开。
        collage_entry::add_images({QImage()}, collage_entry::Source::Screenshot);
        QCOMPARE(window->document()->state().images.size(), 3);
    }

    // 反复开关窗口，窗口和它建的子控件都随关闭销毁，不攒下来。
    void openingAndClosingTheWindowRepeatedlyLeavesNoWidgetsBehind() {
        settle();
        const qsizetype before = QApplication::allWidgets().size();
        for (int i = 0; i < 20; ++i) {
            collage_entry::add_images({solid(40, 30, Qt::red), solid(20, 50, Qt::blue)}, collage_entry::Source::Clipboard);
            auto *window = CollageWindow::existing();
            QVERIFY(window);
            window->document()->set_per_gap(true);
            discard(window);
            settle();
            QVERIFY(!CollageWindow::existing());
        }
        QCOMPARE(QApplication::allWidgets().size(), before);
    }

    void theWindowSizeFollowsTheWindowScaleNotThePanelScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        get_dialog_scale().set_percent(100);
        CollageWindow normal;
        // 默认和最小尺寸按窗口缩放，但不超过屏幕可用区域。
        QCOMPARE(normal.minimumSize(), QSize(CollageWindow::MINIMUM_WIDTH, CollageWindow::MINIMUM_HEIGHT).boundedTo(available_screen()));
        QCOMPARE(normal.panel()->height(), 50);
        get_dialog_scale().set_percent(150);
        CollageWindow large;
        QCOMPARE(large.minimumSize(), QSize(1560, 930).boundedTo(available_screen()));
        QCOMPARE(large.panel()->height(), 75);
        QCOMPARE(large.list()->width(), 210);
        get_ui_scale().set_percent(200);
        CollageWindow panels_scaled;
        QCOMPARE(panels_scaled.minimumSize(), large.minimumSize());
        QCOMPARE(panels_scaled.panel()->height(), large.panel()->height());
    }

    void aWindowHangingOffTheScreenIsMovedBackInside() {
        CollageWindow window;
        window.show();
        auto *screen = window.screen();
        QVERIFY(screen);
        const QRect area = screen->availableGeometry();
        window.move(area.right() - window.width() / 3, area.bottom() - window.height() / 3);
        window.move_into_screen();
        QVERIFY2(area.contains(window.frameGeometry()), qPrintable(QString("frame %1,%2 %3x%4 outside the available area").arg(window.frameGeometry().x()).arg(window.frameGeometry().y()).arg(window.frameGeometry().width()).arg(window.frameGeometry().height())));
        // 已经在区域内的窗口不动。
        const QPoint inside = window.pos();
        window.move_into_screen();
        QCOMPARE(window.pos(), inside);
    }

    // ---- 布局：工具栏、左栏、底栏、背景色块、预览 ----

    static int gray_at(const QImage &image, const QPoint &point) { return qGray(image.pixel(point)); }

    void theNewLayoutFitsEveryLanguageAtEveryWindowScale() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                for (const Mode mode : {Mode::Vertical, Mode::Horizontal, Mode::Free}) {
                    CollageWindow window;
                    window.document()->set_mode(mode);
                    window.document()->add_images(two_images());
                    window.show();
                    QVERIFY(QTest::qWaitForWindowExposed(&window));
                    QApplication::processEvents();
                    const QString where = QString("%1 at %2%, mode %3").arg(code).arg(percent).arg(int(mode));
                    auto *panel = window.panel();
                    auto *bar = window.actions();
                    const auto check_bar = [&](const QString &size) {
                        for (QWidget *button : std::initializer_list<QWidget *>{bar->annotate_button, bar->pin_button, bar->save_button, bar->copy_button, bar->zoom_label})
                            QVERIFY2(button->width() >= button->sizeHint().width() && bar->rect().contains(QRect(button->mapTo(bar, QPoint(0, 0)), button->size())), qPrintable(QString("%1 (%2): %3 is squeezed").arg(where, size, button->property("text").toString())));
                        QVERIFY2(bar->status_label()->text() == bar->status_full(), qPrintable(QString("%1 (%2): the status is cut").arg(where, size)));
                    };
                    // 默认大小被屏幕收窄时，工具栏允许收起。
                    if (window.size() == QSize(dialog_scaled(CollageWindow::DEFAULT_WIDTH), dialog_scaled(CollageWindow::DEFAULT_HEIGHT)))
                        QVERIFY2(panel->compact_level() <= 1, qPrintable(where + ": the settings hide their values at the default size"));
                    check_bar("default");
                    if (QTest::currentTestFailed()) return;
                    window.resize(window.minimumSize());
                    QApplication::processEvents();
                    check_bar("minimum");
                    if (QTest::currentTestFailed()) return;
                    QVERIFY2(window.width() <= window.minimumWidth(), qPrintable(QString("%1: the window is %2 wide").arg(where).arg(window.width())));
                    if (mode == Mode::Vertical) {
                        annotate(window);
                        auto *back = window.annotator()->back_button();
                        QVERIFY2(back->width() >= back->sizeHint().width() && back->height() >= back->sizeHint().height(), qPrintable(where + ": the back button is cut"));
                        QVERIFY2(window.width() <= window.minimumWidth(), qPrintable(where + ": annotating widens the window"));
                    }
                    discard(&window);
                }
            }
        }
    }
};

QTEST_MAIN(CollageWindowTests)
#include "test_collage_window.moc"
