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
#include "caption_check.h"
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

void wheel(QWidget *widget, const QPointF &pos, int delta) {
    QWheelEvent event(pos, widget->mapToGlobal(pos), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(event_target(widget), &event);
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

QToolButton *tool_button_with_tip(QWidget *root, const QString &tip) {
    for (auto *button : root->findChildren<QToolButton *>())
        if (button->toolTip() == tip) return button;
    return nullptr;
}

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

    // ---- 确认卡片 ----

    void aCardRunsTheCancelActionOnEscape() {
        QWidget parent;
        parent.resize(500, 300);
        parent.show();
        QStringList log;
        auto *card = CollageCard::show_in(&parent, "Title", "Message", {{"Cancel", false, [&log] { log << "cancel"; }}, {"OK", true, [&log] { log << "ok"; }}});
        QVERIFY(card->isVisible());
        QCOMPARE(card->buttons().size(), 2);
        QTest::keyClick(card, Qt::Key_Escape);
        QCOMPARE(log, QStringList({"cancel"}));
        QVERIFY(!card->isVisible());
        // 动作只跑一次。
        card->trigger(1);
        QCOMPARE(log.size(), 1);
    }

    void aCardRunsThePrimaryOnEnter() {
        QWidget parent;
        parent.resize(500, 300);
        parent.show();
        QStringList log;
        auto *card = CollageCard::show_in(&parent, "T", "M", {{"Cancel", false, [&log] { log << "cancel"; }}, {"OK", true, [&log] { log << "ok"; }}});
        QTest::keyClick(card, Qt::Key_Return);
        QCOMPARE(log, QStringList({"ok"}));
        QVERIFY(!card->isVisible());
    }

    void aClickOutsideTheCardCancelsAndDismissRunsNothing() {
        QWidget parent;
        parent.resize(600, 400);
        parent.show();
        QStringList log;
        auto *card = CollageCard::show_in(&parent, "T", "M", {{"Cancel", false, [&log] { log << "cancel"; }}, {"OK", true, [&log] { log << "ok"; }}});
        // 卡片盖住整个窗口，卡片本体居中：左上角在卡片外。
        QCOMPARE(card->geometry(), parent.rect());
        QVERIFY(!card->card()->geometry().contains(QPoint(2, 2)));
        click(card, QPointF(2, 2));
        QCOMPARE(log, QStringList({"cancel"}));
        auto *other = CollageCard::show_in(&parent, "T", "M", {{"Cancel", false, [&log] { log << "cancel2"; }}});
        parent.resize(700, 450);
        QCOMPARE(other->geometry(), parent.rect());
        other->dismiss();
        QVERIFY(!other->isVisible());
        QCOMPARE(log, QStringList({"cancel"}));
    }

    // ---- 左栏列表 ----

    void theListHasOneRowPerImageAndNumbersThem() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(236, 500);
        list.show();
        document.add_images({{"a.png", solid(40, 20, Qt::red)}, {"b.png", solid(10, 30, Qt::blue)}});
        list.sync();
        QCOMPARE(list.rows().size(), 2);
        QCOMPARE(list.rows()[0]->name(), QString("a.png"));
        QCOMPARE(list.rows()[1]->name(), QString("b.png"));
        QCOMPARE(list.rows()[0]->number(), 1);
        QCOMPARE(list.rows()[1]->number(), 2);
        // 名字和尺寸在悬停提示里。
        QCOMPARE(list.rows()[0]->toolTip(), QString("a.png\n40 × 20 px"));
        // 纵向布局里各图保持原尺寸。
        QCOMPARE(list.rows()[0]->size_text(), QString("40 × 20 px"));
        document.remove_layers({ids_of(document)[0]});
        list.sync();
        QCOMPARE(list.rows().size(), 1);
        QCOMPARE(list.rows()[0]->number(), 1);
        QCOMPARE(list.rows()[0]->name(), QString("b.png"));
    }

    void theAddTileIsOnlyAnOutlineAndLeavesItsInsideUnpainted() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(236, 500);
        list.show();
        auto *tile = list.add_tile();
        QVERIFY(tile);
        QVERIFY(!tile->underMouse());
        const QImage image = list.grab().toImage();
        const qreal dpr = image.devicePixelRatio();
        const QRect box = tile->geometry();
        // 未悬停时框内不填色：框内一点的颜色要和框外紧挨着的底色相同，不能是默认画刷的黑色。
        const QPoint inside(qRound((box.left() + box.width() / 4) * dpr), qRound((box.top() + box.height() / 6) * dpr));
        const QPoint beside(inside.x(), qRound((box.top() + box.height() + 3) * dpr));
        QVERIFY(image.rect().contains(inside) && image.rect().contains(beside));
        QCOMPARE(image.pixel(inside), image.pixel(beside));
    }

    void clickCtrlAndShiftSelectLikeAFileList() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(236, 500);
        list.show();
        document.add_images({{"1", solid(10, 10, Qt::red)}, {"2", solid(10, 10, Qt::green)}, {"3", solid(10, 10, Qt::blue)}, {"4", solid(10, 10, Qt::white)}});
        list.sync();
        const auto ids = ids_of(document);
        QSignalSpy changes(&list, &CollageList::selection_changed);
        const auto row_click = [&](int index, Qt::KeyboardModifiers modifiers = Qt::NoModifier) { click(list.rows()[index], QPointF(70, 20), modifiers); };
        row_click(1);
        QCOMPARE(list.selection(), QSet<quint64>({ids[1]}));
        row_click(3, Qt::ShiftModifier);
        QCOMPARE(list.selection(), QSet<quint64>({ids[1], ids[2], ids[3]}));
        row_click(2, Qt::ControlModifier);
        QCOMPARE(list.selection(), QSet<quint64>({ids[1], ids[3]}));
        row_click(0);
        QCOMPARE(list.selection(), QSet<quint64>({ids[0]}));
        QCOMPARE(changes.size(), 4);
        list.select_all();
        QCOMPARE(list.selection().size(), 4);
        // 已经全选时再全选不发信号。
        list.select_all();
        QCOMPARE(changes.size(), 5);
    }

    void theRemoveButtonRemovesTheWholeSelectionWhenTheRowIsSelected() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(236, 500);
        list.show();
        document.add_images({{"1", solid(10, 10, Qt::red)}, {"2", solid(10, 10, Qt::green)}, {"3", solid(10, 10, Qt::blue)}});
        list.sync();
        const auto ids = ids_of(document);
        QSignalSpy removed(&list, &CollageList::remove_requested);
        list.set_selection({ids[0], ids[1]});
        list.rows()[0]->remove_button()->click();
        QCOMPARE(removed.size(), 1);
        QCOMPARE(removed[0][0].value<QSet<quint64>>(), QSet<quint64>({ids[0], ids[1]}));
        list.rows()[2]->remove_button()->click();
        QCOMPARE(removed[1][0].value<QSet<quint64>>(), QSet<quint64>({ids[2]}));
    }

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

    // 「+」跟在最后一张后面；图多到放不下时固定在底部，只有图片区滚动。
    void theAddTileFollowsTheLastImageUntilTheListFillsUp() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(140, 500);
        expose(list);
        document.add_images(two_images());
        list.sync();
        QApplication::processEvents();
        QVERIFY(!list.add_tile_pinned());
        const auto bottom_of = [&](QWidget *widget) { return widget->mapTo(&list, QPoint(0, widget->height())).y(); };
        const auto top_of = [&](QWidget *widget) { return widget->mapTo(&list, QPoint(0, 0)).y(); };
        QVERIFY(top_of(list.add_tile()) >= bottom_of(list.rows()[1]));
        QVERIFY(top_of(list.add_tile()) < bottom_of(list.rows()[1]) + 30);
        QList<NewImage> many;
        for (int i = 0; i < 20; ++i) many.append({QString::number(i), solid(100, 60, Qt::red)});
        document.add_images(many);
        list.sync();
        QApplication::processEvents();
        QVERIFY(list.add_tile_pinned());
        QVERIFY(bottom_of(list.add_tile()) <= list.height());
        QVERIFY(bottom_of(list.add_tile()) > list.height() - 30);
        QVERIFY(list.row_list()->verticalScrollBar()->maximum() > 0);
        QCOMPARE(list.findChildren<QScrollArea *>().size(), 1);
        QSignalSpy add(&list, &CollageList::add_requested);
        QTest::mouseClick(list.add_tile(), Qt::LeftButton);
        QCOMPARE(add.size(), 1);
    }

    // 左栏里没有常驻的说明文字：操作说明和加图的办法在悬停提示里。
    void theListKeepsItsInstructionsInTooltips() {
        CollageDocument document;
        CollageList list(&document);
        document.add_images(two_images());
        list.sync();
        for (auto *label : list.findChildren<QLabel *>()) QVERIFY(label->text().isEmpty());
        QCOMPARE(list.toolTip(), QString("Ctrl multi-select · Shift range-select · Drag to reorder"));
        QCOMPARE(list.add_tile()->toolTip(), QString("Drop, paste or add images"));
        document.set_mode(Mode::Free);
        list.sync();
        QVERIFY(list.toolTip().endsWith("\nHigher in the list means a higher layer"));
    }

    void clickingBlankSpaceInTheListClearsTheSelection() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(140, 500);
        expose(list);
        document.add_images(two_images());
        list.sync();
        list.select_all();
        QCOMPARE(list.selection().size(), 2);
        click(&list, QPointF(70, 480));
        QVERIFY(list.selection().isEmpty());
    }

    // 长图和宽图裁掉一部分，缩略图不会窄成一条线。
    void thumbnailsOfVeryLongImagesStayRecognisable() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(140, 500);
        expose(list);
        document.add_images({{"tall", solid(50, 5000, Qt::red)}, {"wide", solid(5000, 50, Qt::blue)}, {"normal", solid(192, 108, Qt::green)}});
        list.sync();
        QVERIFY(list.rows()[0]->thumb_rect().width() >= 36);
        QVERIFY(list.rows()[1]->thumb_rect().height() >= 30);
        QCOMPARE(list.rows()[2]->thumb_rect().size(), QSize(96, 54));
        QCOMPARE(list.rows()[0]->grab().toImage().pixelColor(list.rows()[0]->thumb_rect().center()), QColor(Qt::red));
    }

    void draggingAGripReportsTheNewOrder() {
        CollageDocument document;
        CollageList list(&document);
        list.resize(236, 500);
        list.show();
        document.add_images({{"1", solid(10, 10, Qt::red)}, {"2", solid(10, 10, Qt::green)}, {"3", solid(10, 10, Qt::blue)}});
        list.sync();
        const auto ids = ids_of(document);
        QSignalSpy dragged(&list, &CollageList::order_dragged);
        auto *first = list.rows()[0];
        emit first->grip->pressed();
        emit first->grip->dragged(list.rows()[2]->mapToGlobal(QPoint(10, 60)).y());
        emit first->grip->released();
        QCOMPARE(dragged.size(), 1);
        QCOMPARE(dragged[0][0].value<QList<quint64>>(), QList<quint64>({ids[1], ids[2], ids[0]}));
        QVERIFY(document.set_order(dragged[0][0].value<QList<quint64>>()));
        QCOMPARE(ids_of(document), QList<quint64>({ids[1], ids[2], ids[0]}));
        // 按下又放开、顺序没变：不报。
        emit first->grip->pressed();
        emit first->grip->released();
        QCOMPARE(dragged.size(), 1);
    }

    // ---- 预览 ----

    void theGuideShowsOnlyWhileThereAreNoImages() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(800, 600);
        preview.show();
        QVERIFY(preview.empty_guide()->isVisibleTo(&preview));
        QVERIFY(preview.status_text().isEmpty());
        document.add_images({{"a", solid(400, 200, Qt::red)}});
        preview.sync(true);
        QVERIFY(!preview.empty_guide()->isVisibleTo(&preview));
        // 测试里没有装翻译，读到的是原文，%n 换成数量。
        QCOMPARE(preview.status_text(), QString("1 image(s) · 400 × 200 px"));
    }

    void aSmallCollageIsCentredAtActualSizeAndALargeOneFits() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(800, 600);
        expose(preview);
        document.add_images({{"a", solid(400, 200, Qt::red)}});
        preview.sync(true);
        // 可视区去掉四周留白后是 32..768 × 40..560，中心 (400, 300)。
        QCOMPARE(preview.zoom(), 1.0);
        QVERIFY(preview.fit_mode());
        QCOMPARE(preview.canvas_rect(), QRectF(200, 200, 400, 200));
        document.add_images({{"b", solid(2000, 1000, Qt::blue)}});
        preview.sync(true);
        // 画布 2000×1200：宽 736/2000 = 0.368 比高 520/1200 = 0.43 小。
        QCOMPARE(preview.zoom(), 0.368);
    }

    // 大图缩得很小时才用中间图：目标超过中间图（会从小图放大发糊）就改从原图缩。
    void theProxyIsOnlyUsedWhenTheTargetIsNoLargerThanIt() {
        // 边不超过 2048 的图没有中间图。
        QVERIFY(!CollagePreview::uses_proxy(QSize(2048, 2048), QSize(10, 10)));
        QVERIFY(!CollagePreview::uses_proxy(QSize(2048, 1000), QSize(100, 100)));
        // 3840 × 2160 的中间图是 2048 × 1152。
        const QSize source(3840, 2160);
        QVERIFY(CollagePreview::uses_proxy(source, QSize(1920, 1080)));
        QVERIFY(CollagePreview::uses_proxy(source, QSize(2048, 1152)));
        QVERIFY(!CollagePreview::uses_proxy(source, QSize(2049, 1152)));
        QVERIFY(!CollagePreview::uses_proxy(source, QSize(2048, 1153)));
        QVERIFY(!CollagePreview::uses_proxy(source, QSize(2560, 1440)));
        // 竖的 2160 × 3840 是 1152 × 2048。
        QVERIFY(CollagePreview::uses_proxy(QSize(2160, 3840), QSize(1152, 2048)));
        QVERIFY(!CollagePreview::uses_proxy(QSize(2160, 3840), QSize(1153, 2048)));
        // 正方形 4096 的中间图是 2048 × 2048。
        QVERIFY(CollagePreview::uses_proxy(QSize(4096, 4096), QSize(2048, 2048)));
        QVERIFY(!CollagePreview::uses_proxy(QSize(4096, 4096), QSize(2049, 100)));
    }

    void theWheelZoomsAroundThePointerAndStaysWithinLimits() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(800, 600);
        expose(preview);
        // 画布刚好占满可视区（736 × 520 的两倍）：放大后两边都超出，指针下的画布点保持不动。
        document.add_images({{"a", solid(1472, 1040, Qt::red)}});
        preview.sync(true);
        const QPointF anchor(300, 250);
        const QPointF before = preview.to_canvas(anchor);
        const double fitted = preview.zoom();
        wheel(&preview, anchor, 120);
        QVERIFY(preview.zoom() > fitted);
        QVERIFY(!preview.fit_mode());
        QVERIFY(qAbs(preview.to_canvas(anchor).x() - before.x()) < 0.5);
        QVERIFY(qAbs(preview.to_canvas(anchor).y() - before.y()) < 0.5);
        preview.set_zoom(1000, anchor);
        QCOMPARE(preview.zoom(), CollagePreview::MAX_ZOOM);
        preview.set_zoom(0.0001, anchor);
        QCOMPARE(preview.zoom(), CollagePreview::MIN_ZOOM);
        preview.fit();
        QVERIFY(preview.fit_mode());
        QCOMPARE(preview.zoom(), fitted);
        preview.zoom_in();
        QVERIFY(preview.zoom() > fitted);
        preview.zoom_out();
        QCOMPARE(preview.zoom(), fitted);
        preview.actual_size();
        QCOMPARE(preview.zoom(), 1.0);
    }

    void clickingImagesSelectsThemAndBlankSpaceClears() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(800, 600);
        expose(preview);
        document.add_images(two_images());
        preview.sync(true);
        const auto ids = ids_of(document);
        QSignalSpy changes(&preview, &CollagePreview::selection_changed);
        const QRectF first = preview.to_widget(document.layout().rects[0]);
        const QRectF second = preview.to_widget(document.layout().rects[1]);
        click(&preview, first.center());
        QCOMPARE(preview.selection(), QSet<quint64>({ids[0]}));
        click(&preview, second.center(), Qt::ControlModifier);
        QCOMPARE(preview.selection(), QSet<quint64>({ids[0], ids[1]}));
        click(&preview, first.center(), Qt::ControlModifier);
        QCOMPARE(preview.selection(), QSet<quint64>({ids[1]}));
        click(&preview, QPointF(5, 5));
        QVERIFY(preview.selection().isEmpty());
        QCOMPARE(changes.size(), 4);
        // 右键空白处不选中任何图，右键图时选中它。
        QSignalSpy menus(&preview, &CollagePreview::context_requested);
        QContextMenuEvent blank(QContextMenuEvent::Mouse, QPoint(5, 5), preview.mapToGlobal(QPoint(5, 5)));
        QApplication::sendEvent(preview.viewport(), &blank);
        QCOMPARE(menus.last()[0].toULongLong(), quint64(0));
        QContextMenuEvent on_image(QContextMenuEvent::Mouse, first.center().toPoint(), preview.mapToGlobal(first.center().toPoint()));
        QApplication::sendEvent(preview.viewport(), &on_image);
        QCOMPARE(menus.last()[0].toULongLong(), ids[0]);
        QCOMPARE(preview.selection(), QSet<quint64>({ids[0]}));
    }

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

    void clickingAGapValueEditsItInPlace() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(800, 600);
        expose(preview);
        document.add_images({{"a", solid(100, 100, Qt::red)}, {"b", solid(100, 100, Qt::blue)}});
        document.set_per_gap(true);
        document.set_image_gap(1, 20);
        preview.sync(true);
        click(&preview, preview.gap_bubble(0).center());
        QVERIFY(preview.gap_editor()->isVisible());
        QCOMPARE(preview.gap_editor()->text(), QString("20"));
        preview.gap_editor()->setText("35");
        QTest::keyClick(preview.gap_editor(), Qt::Key_Return);
        QCOMPARE(document.state().images[1].gap, 35);
        QVERIFY(!preview.gap_editor()->isVisible());
        // Esc 放弃输入。
        click(&preview, preview.gap_bubble(0).center());
        preview.gap_editor()->setText("99");
        QTest::keyClick(preview.gap_editor(), Qt::Key_Escape);
        QCOMPARE(document.state().images[1].gap, 35);
        QVERIFY(!preview.gap_editor()->isVisible());
    }

    void gapsAreOnlyEditableWhenSpacingIsPerGapInALinearMode() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(800, 600);
        expose(preview);
        document.add_images({{"a", solid(100, 100, Qt::red)}, {"b", solid(100, 100, Qt::blue)}});
        document.set_gap(20);
        preview.sync(true);
        send_mouse(&preview, QEvent::MouseMove, preview.gap_bubble(0).center(), Qt::NoButton);
        QCOMPARE(preview.hovered_gap(), -1);
        QVERIFY(preview.hint_text().isEmpty());
        document.set_per_gap(true);
        preview.sync();
        send_mouse(&preview, QEvent::MouseMove, preview.gap_bubble(0).center(), Qt::NoButton);
        QCOMPARE(preview.hovered_gap(), 0);
        QVERIFY(!preview.hint_text().isEmpty());
    }

    // ---- 自由模式：选中框、拖动、缩放、对齐 ----

    void aFreeImageShowsItsFrameWhenClicked() {
        FreeBoard board;
        board.setup();
        QVERIFY(board.preview.selection_frame().isNull());
        const QString idle_hint = board.preview.hint_text();
        click(&board.preview, board.center_of(board.b));
        QCOMPARE(board.preview.selection(), QSet<quint64>({board.b}));
        QCOMPARE(board.preview.selection_frame(), board.widget_rect(board.b));
        QVERIFY(board.preview.hint_text() != idle_hint);
        QVERIFY(board.preview.align_bar()->isHidden());
        // 点空白处取消选中。
        click(&board.preview, QPointF(780, 580));
        QVERIFY(board.preview.selection().isEmpty());
        QVERIFY(board.preview.selection_frame().isNull());
    }

    void theTopmostOverlappingImageIsTheOneHit() {
        FreeBoard board;
        board.setup({QPoint(0, 0), QPoint(50, 50), QPoint(300, 300)});
        click(&board.preview, board.preview.to_widget(QRect(60, 60, 30, 30)).center());
        QCOMPARE(board.preview.selection(), QSet<quint64>({board.a}));
    }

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

    void farFromEverythingNothingSnaps() {
        FreeBoard board;
        board.setup();
        const QPointF start = board.center_of(board.a);
        send_mouse(&board.preview, QEvent::MouseButtonPress, start);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(150, 150));
        send_mouse(&board.preview, QEvent::MouseButtonRelease, start + QPointF(150, 150));
        QCOMPARE(board.rect_of(board.a), QRect(150, 150, 100, 100));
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

    void theCanvasStaysStillUnderTheMouseWhileADragGrowsIt() {
        FreeBoard board;
        board.setup({QPoint(0, 0), QPoint(1200, 0)}, QSize(1000, 800));
        const double zoom = board.preview.zoom();
        QVERIFY(zoom < 1.0);
        const QPointF start = board.center_of(board.a);
        send_mouse(&board.preview, QEvent::MouseButtonPress, start);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(-100, 0), Qt::LeftButton, Qt::ControlModifier);
        send_mouse(&board.preview, QEvent::MouseMove, start + QPointF(-300, 0), Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(board.preview.zoom(), zoom);
        QVERIFY(qAbs(board.rect_of(board.a).x() - qRound(-300 / zoom)) <= 1);
        QVERIFY((board.center_of(board.a) - (start + QPointF(-300, 0))).manhattanLength() < 3);
        send_mouse(&board.preview, QEvent::MouseButtonRelease, start + QPointF(-300, 0));
        // 松手后重新适应窗口。
        QVERIFY(board.preview.zoom() < zoom);
    }

    void draggingACornerScalesTheImageProportionally() {
        FreeBoard board;
        board.setup();
        click(&board.preview, board.center_of(board.b));
        const QPointF corner = board.widget_rect(board.b).bottomRight();
        send_mouse(&board.preview, QEvent::MouseButtonPress, corner);
        send_mouse(&board.preview, QEvent::MouseMove, corner + QPointF(5, 0));
        send_mouse(&board.preview, QEvent::MouseMove, corner + QPointF(50, 10));
        send_mouse(&board.preview, QEvent::MouseButtonRelease, corner + QPointF(50, 10));
        // 比例 1 + (50 × 100 + 10 × 100) / (100² + 100²) = 1.3，左上角不动。
        QCOMPARE(board.rect_of(board.b), QRect(300, 0, 130, 130));
        QCOMPARE(board.document.history_size(), 1);
    }

    void theOppositeCornerStaysWhenDraggingTheTopLeft() {
        FreeBoard board;
        board.setup();
        click(&board.preview, board.center_of(board.b));
        const QPointF corner = board.widget_rect(board.b).topLeft();
        send_mouse(&board.preview, QEvent::MouseButtonPress, corner);
        send_mouse(&board.preview, QEvent::MouseMove, corner + QPointF(-50, -10));
        send_mouse(&board.preview, QEvent::MouseButtonRelease, corner + QPointF(-50, -10));
        QCOMPARE(board.rect_of(board.b), QRect(270, -30, 130, 130));
    }

    void draggingAnEdgeScalesAboutTheMiddleOfTheOtherAxis() {
        FreeBoard board;
        board.setup();
        click(&board.preview, board.center_of(board.b));
        const QRectF frame = board.widget_rect(board.b);
        const QPointF edge(frame.right(), frame.center().y());
        send_mouse(&board.preview, QEvent::MouseMove, edge, Qt::NoButton);
        QCOMPARE(board.preview.cursor().shape(), Qt::SizeHorCursor);
        send_mouse(&board.preview, QEvent::MouseButtonPress, edge);
        send_mouse(&board.preview, QEvent::MouseMove, edge + QPointF(50, 40));
        send_mouse(&board.preview, QEvent::MouseButtonRelease, edge + QPointF(50, 40));
        // 比例 1.5，左边不动，上下围着中线 y = 50 展开。
        QCOMPARE(board.rect_of(board.b), QRect(300, -25, 150, 150));
    }

    void cursorsFollowTheHandleUnderTheMouse() {
        FreeBoard board;
        board.setup();
        click(&board.preview, board.center_of(board.b));
        const QRectF frame = board.widget_rect(board.b);
        send_mouse(&board.preview, QEvent::MouseMove, frame.topLeft(), Qt::NoButton);
        QCOMPARE(board.preview.cursor().shape(), Qt::SizeFDiagCursor);
        send_mouse(&board.preview, QEvent::MouseMove, frame.topRight(), Qt::NoButton);
        QCOMPARE(board.preview.cursor().shape(), Qt::SizeBDiagCursor);
        send_mouse(&board.preview, QEvent::MouseMove, QPointF(frame.center().x(), frame.bottom()), Qt::NoButton);
        QCOMPARE(board.preview.cursor().shape(), Qt::SizeVerCursor);
        send_mouse(&board.preview, QEvent::MouseMove, frame.center(), Qt::NoButton);
        QCOMPARE(board.preview.cursor().shape(), Qt::ArrowCursor);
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

    void ctrlClickAddsAndRemovesFromTheSelectionAndAPlainClickKeepsOne() {
        FreeBoard board;
        board.setup();
        click(&board.preview, board.center_of(board.a));
        click(&board.preview, board.center_of(board.b), Qt::ControlModifier);
        QCOMPARE(board.preview.selection(), QSet<quint64>({board.a, board.b}));
        click(&board.preview, board.center_of(board.a), Qt::ControlModifier);
        QCOMPARE(board.preview.selection(), QSet<quint64>({board.b}));
        click(&board.preview, board.center_of(board.a), Qt::ControlModifier);
        QCOMPARE(board.preview.selection().size(), 2);
        // 不拖动的普通点击落在选中的一张上，只留这一张。
        click(&board.preview, board.center_of(board.b));
        QCOMPARE(board.preview.selection(), QSet<quint64>({board.b}));
        QCOMPARE(board.document.history_size(), 0);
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

    void aLinearModeHasNoHandlesAndDraggingMovesNothing() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(800, 600);
        expose(preview);
        document.add_images({{"a", solid(100, 100, Qt::red)}, {"b", solid(100, 100, Qt::blue)}});
        preview.sync(true);
        document.clear_history();
        const QPointF start = preview.to_widget(document.layout().rects[0]).center();
        send_mouse(&preview, QEvent::MouseButtonPress, start);
        send_mouse(&preview, QEvent::MouseMove, start + QPointF(40, 40));
        send_mouse(&preview, QEvent::MouseButtonRelease, start + QPointF(40, 40));
        QCOMPARE(document.history_size(), 0);
        QVERIFY(preview.align_bar()->isHidden());
        QVERIFY(!preview.align_selection(AlignKind::Left));
        QVERIFY(!preview.nudge_selection(QPoint(1, 1)));
    }

    // ---- 设置面板 ----

    void panelControlsWriteIntoTheDocumentAndFollowIt() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.show();
        document.add_images(two_images());
        panel.sync();
        panel.set_enabled_for_content(true);
        QVERIFY(panel.align_vertical_switch->isVisibleTo(panel.popup_of(panel.size_button)));
        QVERIFY(!panel.align_horizontal_switch->isVisibleTo(panel.popup_of(panel.size_button)));
        QVERIFY(!panel.auto_arrange_button->isVisibleTo(&panel));
        // 模式按钮只发请求，窗口决定要不要先确认。
        QSignalSpy requests(&panel, &CollageSettingsPanel::mode_requested);
        QTest::mouseClick(panel.mode_switch, Qt::LeftButton, {}, panel.mode_switch->item_rect(Mode::Horizontal).center());
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests[0][0].value<Mode>(), Mode::Horizontal);
        QCOMPARE(document.state().layout.mode, Mode::Vertical);
        document.set_mode(Mode::Horizontal);
        panel.sync();
        QVERIFY(!panel.align_vertical_switch->isVisibleTo(panel.popup_of(panel.size_button)));
        QVERIFY(panel.align_horizontal_switch->isVisibleTo(panel.popup_of(panel.size_button)));
        document.set_mode(Mode::Free);
        panel.sync();
        QVERIFY(panel.auto_arrange_button->isVisibleTo(&panel));
        QVERIFY(!panel.gap_button->isVisibleTo(&panel));
        QVERIFY(!panel.size_button->isVisibleTo(&panel));
        QVERIFY(panel.background_button->isVisibleTo(&panel) && panel.canvas_button->isVisibleTo(&panel));
    }

    void everyUnitLabelNextToANumberBoxHasRoom() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.resize(1000, panel.height());
        panel.show();
        document.add_images(two_images());
        panel.sync();
        const std::pair<CollageSettingButton *, int> popups[] = {{panel.size_button, 1}, {panel.gap_button, 1}, {panel.canvas_button, 3}, {panel.auto_arrange_button, 1}};
        for (const auto &[button, expected] : popups) {
            document.set_mode(button == panel.auto_arrange_button ? Mode::Free : Mode::Vertical);
            panel.toggle_popup(button);
            auto *popup = panel.popup_of(button);
            QVERIFY(popup->isVisible());
            int seen = 0;
            for (auto *label : popup->findChildren<CaptionLabel *>()) {
                if (label->text() != "px" || !label->isVisibleTo(popup)) continue;
                ++seen;
                QVERIFY2(label->width() > 0, "a unit label was squeezed to nothing");
            }
            QCOMPARE(seen, expected);
            panel.toggle_popup(button);
            QVERIFY(!popup->isVisible());
        }
    }

    void fixedSizeControlsFillInTheCurrentSizeAndApplyOnCheck() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.show();
        document.add_images(two_images());
        panel.sync();
        // 纵向：画布 100 × 100；没勾的输入框显示当前尺寸、不可改。
        QCOMPARE(panel.fixed_width_spin->value(), 100);
        QCOMPARE(panel.fixed_height_spin->value(), 100);
        QVERIFY(!panel.fixed_width_spin->isEnabled());
        panel.fixed_width_check->setChecked(true);
        QCOMPARE(document.state().layout.fixed_width, 100);
        panel.sync();
        QVERIFY(panel.fixed_width_spin->isEnabled());
        panel.fixed_width_spin->setValue(200);
        QCOMPARE(document.state().layout.fixed_width, 200);
        // 整体放大一倍：高度跟着变成 200。
        QCOMPARE(document.layout().canvas, QSize(200, 200));
        QVERIFY(!panel.lock_button->isVisibleTo(panel.popup_of(panel.canvas_button)));
        panel.fixed_height_check->setChecked(true);
        panel.sync();
        QVERIFY(panel.lock_button->isVisibleTo(panel.popup_of(panel.canvas_button)));
        panel.lock_button->setChecked(false);
        QVERIFY(!document.state().keep_aspect);
        panel.fixed_width_check->setChecked(false);
        QCOMPARE(document.state().layout.fixed_width, 0);
    }

    void aRejectedFixedSizeIsTakenBackFromTheInputBox() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.show();
        document.add_images({{"a", solid(100, 100, Qt::red)}});
        panel.sync();
        QSignalSpy rejected(&document, &CollageDocument::rejected);
        panel.fixed_width_check->setChecked(true);
        panel.fixed_width_spin->setValue(2);
        QCOMPARE(rejected.size(), 1);
        QCOMPARE(document.state().layout.fixed_width, 100);
    }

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

    // 每项设置的当前值写在按钮上，不用打开弹层就看得到。
    void settingButtonsShowTheCurrentValue() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.resize(1200, panel.height());
        panel.show();
        document.add_images(two_images());
        connect(&document, &CollageDocument::changed, &panel, [&] { panel.sync(); });
        panel.sync();
        QCOMPARE(panel.size_button->name(), QString("Image width"));
        QCOMPARE(panel.size_button->value(), QString("Original"));
        QCOMPARE(panel.gap_button->value(), QString("0"));
        QCOMPARE(panel.canvas_button->value(), QString("Auto"));
        panel.unify_row(UnifyTarget::Largest)->click();
        QCOMPARE(panel.size_button->value(), QString("Widest image"));
        // 再点已选中的一项：勾还在。
        panel.unify_row(UnifyTarget::Largest)->click();
        QVERIFY(panel.unify_row(UnifyTarget::Largest)->isChecked());
        document.set_unify(UnifyTarget::Custom, 640);
        QCOMPARE(panel.size_button->value(), QString("640 px"));
        document.set_gap(24);
        QCOMPARE(panel.gap_button->value(), QString("24"));
        document.set_per_gap(true);
        QCOMPARE(panel.gap_button->value(), QString("Per gap"));
        document.set_fixed_width(800);
        QCOMPARE(panel.canvas_button->value(), QString("800 × Auto"));
        document.set_keep_aspect(false);
        document.set_fixed_height(600);
        QCOMPARE(panel.canvas_button->value(), QString("800 × 600"));
        document.set_mode(Mode::Horizontal);
        QCOMPARE(panel.size_button->name(), QString("Image height"));
        QCOMPARE(panel.unify_row(UnifyTarget::Largest)->text(), QString("Tallest image"));
    }

    // 一次只开一个弹层，开在自己的按钮下面；没有图时打不开。
    void settingPopupsOpenBelowTheirButtonOneAtATime() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.resize(1200, panel.height());
        expose(panel);
        document.add_images(two_images());
        panel.sync();
        for (auto *button : {panel.size_button, panel.gap_button, panel.background_button, panel.canvas_button}) {
            QTest::mouseClick(button, Qt::LeftButton);
            auto *popup = panel.popup_of(button);
            QVERIFY(popup->isVisible());
            int open = 0;
            for (auto *other : {panel.size_button, panel.gap_button, panel.background_button, panel.canvas_button}) open += panel.popup_of(other)->isVisible();
            QCOMPARE(open, 1);
            QVERIFY(popup->panel_geometry().top() > button->mapToGlobal(QPoint(0, button->height() - 1)).y());
        }
        panel.set_enabled_for_content(false);
        for (auto *button : {panel.size_button, panel.gap_button, panel.background_button, panel.canvas_button}) {
            QVERIFY(!panel.popup_of(button)->isVisible());
            panel.toggle_popup(button);
            QVERIFY(!panel.popup_of(button)->isVisible());
        }
    }

    // 自动排列：点名字直接排，点箭头只展开间距。
    void autoArrangeRunsFromItsNameAndOpensFromItsArrow() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.resize(1200, panel.height());
        expose(panel);
        document.add_images(two_images());
        document.set_mode(Mode::Free);
        document.set_free_rects({{ids_of(document)[1], QRect(500, 700, 60, 50)}});
        panel.sync();
        QApplication::processEvents();
        document.clear_history();
        auto *button = panel.auto_arrange_button;
        QTest::mouseClick(button, Qt::LeftButton, {}, button->arrow_rect().center());
        QVERIFY(panel.popup_of(button)->isVisible());
        QVERIFY(!document.can_undo());
        QCOMPARE(panel.arrange_gap_spin->value(), 200);
        panel.close_popups();
        panel.arrange_gap_spin->setValue(10);
        QTest::mouseClick(button, Qt::LeftButton, {}, QPoint(20, button->height() / 2));
        QVERIFY(document.can_undo());
        QCOMPARE(document.state().images[1].pos.x() - (document.state().images[0].pos.x() + 100), 10);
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

    // 色块的内缩跟窗口缩放：200% 时色块 56 px，填色从 6 px 起，不是写死的 3 px。
    void swatchInsetsFollowTheWindowScale() {
        get_dialog_scale().set_percent(200);
        auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        Background background;
        background.kind = BackgroundKind::Custom;
        background.color = Qt::red;
        CollageSwatch swatch(background, "red", nullptr);
        QCOMPARE(swatch.size(), QSize(56, 56));
        const QImage shot = swatch.grab().toImage();
        QCOMPARE(shot.pixelColor(28, 28), QColor(Qt::red));
        QCOMPARE(shot.pixelColor(8, 28), QColor(Qt::red));
        QVERIFY(shot.pixelColor(4, 28) != QColor(Qt::red));
        get_dialog_scale().set_percent(100);
        CollageSwatch small_swatch(background, "red", nullptr);
        QCOMPARE(small_swatch.size(), QSize(28, 28));
        const QImage small_shot = small_swatch.grab().toImage();
        QCOMPARE(small_shot.pixelColor(5, 14), QColor(Qt::red));
        QVERIFY(small_shot.pixelColor(1, 14) != QColor(Qt::red));
    }

    // 再点一次已选中的色块：仍然是选中的，不是被点掉。
    void clickingTheSelectedSwatchAgainKeepsItChecked() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.show();
        document.add_images(two_images());
        panel.sync();
        panel.swatches()[2]->click();
        QVERIFY(panel.swatches()[2]->isChecked());
        panel.swatches()[2]->click();
        QVERIFY(panel.swatches()[2]->isChecked());
        QCOMPARE(document.state().background.kind, BackgroundKind::White);
        int checked = 0;
        for (auto *swatch : panel.swatches()) checked += swatch->isChecked();
        QCOMPARE(checked, 1);
    }

    void allFavouriteColoursCanBeDeletedAndStayDeleted() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.set_favorite_colors({});
        QVERIFY(panel.favorite_colors().isEmpty());
        QCOMPARE(panel.swatches().size(), 4);
        panel.set_favorite_colors({"#ffaabbcc"});
        QCOMPARE(panel.favorite_colors(), QStringList({"#ffaabbcc"}));
    }

    void outputButtonsAreDisabledWithoutImages() {
        Recorder recorder;
        auto window = make_window(recorder);
        auto *bar = window->actions();
        for (QAbstractButton *button : std::initializer_list<QAbstractButton *>{bar->copy_button, bar->save_button, bar->annotate_button, bar->pin_button}) QVERIFY(!button->isEnabled());
        QVERIFY(!window->panel()->canvas_button->isEnabled());
        QVERIFY(!window->panel()->fixed_width_check->isEnabled());
        window->add_images(two_images());
        for (QAbstractButton *button : std::initializer_list<QAbstractButton *>{bar->copy_button, bar->save_button, bar->annotate_button, bar->pin_button}) QVERIFY(button->isEnabled());
        QVERIFY(window->panel()->canvas_button->isEnabled());
    }

    void theBarsReportEveryButton() {
        CollageActionBar bar;
        QSignalSpy copy(&bar, &CollageActionBar::copy_requested);
        QSignalSpy save(&bar, &CollageActionBar::save_requested);
        QSignalSpy edit(&bar, &CollageActionBar::annotate_requested);
        QSignalSpy pin(&bar, &CollageActionBar::pin_requested);
        bar.copy_button->click();
        bar.save_button->click();
        bar.annotate_button->click();
        bar.pin_button->click();
        QCOMPARE(QList<qsizetype>({copy.size(), save.size(), edit.size(), pin.size()}), QList<qsizetype>({1, 1, 1, 1}));
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        QSignalSpy undo(&panel, &CollageSettingsPanel::undo_requested);
        QSignalSpy redo(&panel, &CollageSettingsPanel::redo_requested);
        panel.undo_button->setEnabled(true);
        panel.redo_button->setEnabled(true);
        panel.undo_button->click();
        panel.redo_button->click();
        QCOMPARE(undo.size() + redo.size(), 2);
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

    void droppingFilesAndPasteAddImages() {
        Recorder recorder;
        auto window = make_window(recorder);
        solid(30, 20, Qt::red).save(dir_.filePath("dropped.png"));
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(dir_.filePath("dropped.png"))});
        QDragEnterEvent enter(QPointF(50, 50), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(window, &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(QPointF(50, 50), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(window, &drop);
        QTRY_COMPARE(window->document()->image_count(), 1);
        QCOMPARE(window->document()->state().images[0].name, QString("dropped.png"));
        QMimeData text;
        text.setText("no images");
        QDragEnterEvent refused(QPointF(50, 50), Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(window, &refused);
        QVERIFY(!refused.isAccepted());
        // 粘贴读剪贴板里的图；这里的剪贴板没有图，只提示。
        window->add_mime(nullptr, "Clipboard");
        QTRY_VERIFY(!window->working());
        QCOMPARE(window->document()->image_count(), 1);
        QCOMPARE(window->last_toast(), QString("No images to add"));
    }

    void keyboardShortcutsEditTheCollage() {
        Recorder recorder;
        auto window = make_window(recorder);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->add_images(two_images());
        const auto ids = ids_of(*window->document());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(window->list()->selection().size(), 2);
        window->list()->set_selection({ids[0]});
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(window->document()->image_count(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(window->document()->image_count(), 2);
        QTest::keyClick(window, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(window->document()->image_count(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(window->document()->image_count(), 2);
        QTest::keyClick(window, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(window->document()->image_count(), 1);
        // 删除键只作用于选中的图，没选中就什么也不做。
        window->list()->set_selection({});
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(window->document()->image_count(), 1);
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

    // 会打开保存窗口时按钮带省略号，设置改过后回到拼图窗口就跟着变。
    void theSaveButtonTellsWhetherItAsks() {
        const auto restore = qScopeGuard([this] { config_->set_collage_save_location("ask"); });
        const auto text = [](const char *source) { return i18n_tr(source, "CollageSettingsPanel"); };
        CollageWindow window;
        auto *button = window.actions()->save_button;
        QCOMPARE(button->text(), text("Save..."));
        for (const char *location : {"screenshot", "ask", "custom"}) {
            config_->set_collage_save_location(location);
            QEvent activated(QEvent::ActivationChange);
            QCoreApplication::sendEvent(&window, &activated);
            QCOMPARE(button->text(), text(qstrcmp(location, "ask") == 0 ? "Save..." : "Save"));
        }
        config_->set_collage_save_location("screenshot");
        CollageWindow direct;
        QCOMPARE(direct.actions()->save_button->text(), text("Save"));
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

    // 自定义背景色按设置用程序自己的或系统的取色器，开在背景按钮下面。
    void theCustomColourFollowsThePickerSetting() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        for (const bool system : {false, true}) {
            config_->set_color_picker_style(system ? "system" : "modern");
            bool is_system = !system;
            QTimer::singleShot(100, window, [&] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                is_system = qobject_cast<QColorDialog *>(dialog) != nullptr;
                dialog->reject();
            });
            window->panel()->color_popup()->custom_button()->click();
            QCOMPARE(is_system, system);
        }
        QWidget *under = nullptr;
        window->panel()->pick_color = [&under](const QColor &, QWidget *anchor) {
            under = anchor;
            return std::optional<QColor>();
        };
        window->panel()->color_popup()->custom_button()->click();
        QCOMPARE(under, window->panel()->background_button);
    }

    // 换排版时浮起的那块滑过去；弹层和菜单一样淡入。
    void switchingTheModeSlidesAndPopupsFade() {
        CollageModeSwitch modes;
        modes.resize(modes.sizeHint());
        expose(modes);
        const auto shown = [&] { return modes.grab().toImage(); };
        modes.set_mode(Mode::Vertical);
        QTest::qWait(300);
        const QImage first = shown();
        modes.set_mode(Mode::Free);
        QTest::qWait(60);
        const QImage half = shown();
        QTest::qWait(300);
        const QImage last = shown();
        QVERIFY(half != first && half != last && first != last);
        CollageAddPopup popup;
        QVERIFY(popup.property(motion::POPUP_FADE_PROPERTY).toBool());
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

    void saveAndPinGoToTheirDestinations() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QSignalSpy done(window, &CollageWindow::output_done);
        window->start_output(CollageWindow::Output::Save);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(recorder.saved.size(), 1);
        QVERIFY(recorder.save_names[0].startsWith("collage_"));
        QCOMPARE(window->last_toast(), QString("Collage saved"));
        window->start_output(CollageWindow::Output::Pin);
        QTRY_COMPARE(done.size(), 2);
        QCOMPARE(recorder.pinned.size(), 1);
        // 保存被取消：不提示、不关窗口。
        recorder.save_result = false;
        window->start_output(CollageWindow::Output::Pin);
        QTRY_COMPARE(done.size(), 3);
        QCOMPARE(window->last_toast(), QString("Pinned to the screen"));
        window->start_output(CollageWindow::Output::Save);
        QTRY_COMPARE(done.size(), 4);
        QCOMPARE(recorder.saved.size(), 2);
        QCOMPARE(window->last_toast(), QString("Pinned to the screen"));
        QVERIFY(window->isVisible());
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

    void annotatingAddsTheToolsAroundTheSameCanvas() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        const QSize size = window->size();
        auto *preview = window->preview();
        annotate(*window);
        QVERIFY(!window->card() && recorder.pinned.isEmpty());
        auto *tools = window->annotator();
        QVERIFY(tools->toolbar()->isVisible() && tools->top_bar()->isVisible() && tools->column()->isVisible());
        // 只有顶部设置让位给工具的设置，左栏和画布都在。
        QVERIFY(window->panel()->isHidden() && window->list()->isVisible() && preview->isVisible());
        QVERIFY(window->actions()->annotate_button->isHidden());
        QCOMPARE(window->size(), size);
        QVERIFY(window->list()->geometry().right() < tools->toolbar()->x());
        QVERIFY(tools->toolbar()->geometry().right() < preview->x());
        QCOMPARE(canvas_host_of(preview), static_cast<CanvasHost *>(window.data()));
        QCOMPARE(window->canvas_toolbar(), static_cast<Toolbar *>(tools->toolbar()));
        tools->back_button()->click();
        QVERIFY(!window->annotating() && !window->canvas_toolbar());
        QVERIFY(window->panel()->isVisible() && tools->top_bar()->isHidden() && tools->column()->isHidden() && tools->toolbar()->isHidden());
        QVERIFY(window->actions()->annotate_button->isVisible());
        // 什么都没画就没有图层。
        QCOMPARE(window->document()->state().layers.size(), 2);
    }

    void aDrawingGetsItsOwnRowInTheList() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 200, 200));
        const auto &layers = window->document()->state().layers;
        QCOMPARE(layers.size(), 3);
        // 在最上面，名字带编号，序号仍只数图片。
        QCOMPARE(layers[0].kind, LayerKind::Vector);
        QCOMPARE(layers[0].name, QString("Annotations 1"));
        const auto rows = window->list()->rows();
        QCOMPARE(rows.size(), 1);
        QVERIFY(!rows[0]->is_image() && rows[0]->selected());
        QCOMPARE(rows[0]->toolTip(), QString("Annotations 1"));
        QTRY_VERIFY(rows[0]->has_drawing());
        // 同一层接着画，不会一笔一层。
        draw(*window, QPointF(20, 20), QPointF(60, 60));
        QCOMPARE(window->document()->state().layers.size(), 3);
        QCOMPARE(drawings(*window), 2);
        // 撤到底，图层跟着第一笔一起没了。
        window->undo();
        window->undo();
        QVERIFY(window->list()->rows().isEmpty());
        QCOMPARE(drawings(*window), 0);
    }

    // 标注时左栏只列标注层，「+」在正在画的那层上面新建一层；收起工具后图层都回来。
    void theListShowsOnlyDrawingLayersWhileAnnotating() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        auto *list = window->list();
        const QString add_images = list->add_tile()->toolTip();
        // 图刚加进来就标注：移走的图片行不会自己弹成窗口。
        window->request_annotate();
        settle();
        for (auto *widget : QApplication::topLevelWidgets()) QVERIFY(!qobject_cast<CollageListRow *>(widget) || !widget->isVisible());
        QVERIFY(list->isVisible() && list->rows().isEmpty());
        QVERIFY(list->add_tile()->isVisible());
        QCOMPARE(list->add_tile()->toolTip(), QString("New annotation layer"));
        click(list->add_tile(), QPointF(10, 10));
        QVERIFY(!window->add_popup()->isVisible());
        QCOMPARE(list->rows().size(), 1);
        const quint64 lower = list->rows()[0]->id();
        draw_box(*window, QRectF(100, 100, 100, 100));
        click(list->add_tile(), QPointF(10, 10));
        QCOMPARE(list->rows().size(), 2);
        const quint64 upper = list->rows()[0]->id();
        QVERIFY(upper != lower);
        QCOMPARE(list->selection(), QSet<quint64>{upper});
        draw(*window, QPointF(20, 20), QPointF(60, 60));
        QCOMPARE(window->preview()->canvas()->items_in(upper).size(), 1);
        QCOMPARE(window->preview()->canvas()->items_in(lower).size(), 1);
        // 全选只选看得见的。
        list->select_all();
        QCOMPARE(list->selection(), (QSet<quint64>{upper, lower}));

        window->leave_annotation();
        QCOMPARE(list->rows().size(), 4);
        QCOMPARE(list->add_tile()->toolTip(), add_images);
        QCOMPARE(list->rows()[2]->number(), 1);
        // 新建图层也是一步。
        for (int i = 0; i < 4; ++i) window->undo();
        QCOMPARE(window->document()->state().layers.size(), 2);
        QCOMPARE(window->document()->image_count(), 2);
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

    void aDoubleClickOpensTheToolOfThatAnnotation() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 100, 100));
        window->leave_annotation();
        auto *preview = window->preview();
        const QPointF line = preview->mapFromScene(QPointF(100, 130));
        click(preview, line);
        send_mouse(preview, QEvent::MouseButtonDblClick, line);
        send_mouse(preview, QEvent::MouseButtonRelease, line);
        QVERIFY(window->annotating());
        QCOMPARE(window->annotator()->toolbar()->current_tool, std::optional<QString>("rect"));
        QVERIFY(preview->selected_drawing_item());
        // 删的是这处标注，不是整层。
        QTest::keyClick(preview, Qt::Key_Delete);
        QCOMPARE(drawings(*window), 0);
        QCOMPARE(window->document()->state().layers.size(), 3);
        // 选着工具、没选中标注：删除键不连图层一起删。
        QTest::keyClick(preview, Qt::Key_Delete);
        QCOMPARE(window->document()->state().layers.size(), 3);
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

    // 自由排版里把抠好的透明图叠到照片上：后加的在上面，透明处露出照片，不垫背景色。
    void aCutOutLaidOverAPhotoShowsThePhotoThroughIt() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->document()->set_mode(Mode::Free);
        window->add_images({{"photo", solid(100, 100, Qt::blue)}});
        QImage cut_out(40, 40, QImage::Format_ARGB32);
        cut_out.fill(Qt::transparent);
        for (int y = 10; y < 30; ++y)
            for (int x = 10; x < 30; ++x) cut_out.setPixelColor(x, y, Qt::red);
        DragOutContent content;
        content.image = ready_value(cut_out);
        QTemporaryDir dir;
        DragOutMimeData mime(content, dir.path());
        QVERIFY(drag_in(*window, mime));
        const auto &images = window->document()->state().images;
        QCOMPARE(images.size(), 2);
        const auto sticker = std::find_if(images.begin(), images.end(), [](const auto &image) { return image.pixels.width() == 40; });
        const quint64 id = sticker->id;
        QVERIFY(window->document()->set_free_rects({{id, QRect(30, 30, 40, 40)}}));
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(recorder.copied.size(), 1);
        const QImage result = recorder.copied[0];
        QCOMPARE(result.size(), QSize(100, 100));
        QCOMPARE(result.pixelColor(50, 50), QColor(Qt::red));
        // 抠像图里透明的地方：露出照片。
        QCOMPARE(result.pixelColor(33, 33), QColor(Qt::blue));
    }

    // 大图放掉之后，把空出来的内存还给系统。
    void closingTheWindowTrimsTheWorkingSet() {
        std::atomic<int> trims{0};
        set_trim_for_test([&trims] { ++trims; });
        const auto restore = qScopeGuard([] { set_trim_for_test({}); });
        // 前面的测试排着的那次先跑完。
        QTest::qWait(1700);
        trims = 0;
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        QTest::qWait(1700);
        QCOMPARE(trims.load(), 0);
        discard(window);
        QTRY_COMPARE_WITH_TIMEOUT(trims.load(), 1, 4000);
    }

    void annotationCursorSurvivesPanningAndReentry() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        auto *page = window->annotator();
        auto *view = window->preview();
        auto *viewport = view->viewport();
        const QPoint pos = viewport->rect().center();
        const auto reenter = [&] {
            QEvent leave(QEvent::Leave);
            QApplication::sendEvent(view, &leave);
            QEnterEvent enter(pos, view->mapTo(window.data(), pos), view->mapToGlobal(pos));
            QApplication::sendEvent(view, &enter);
        };
        const auto pan = [&](Qt::MouseButton button) {
            QTest::mousePress(viewport, button, {}, pos);
            const QPoint to = pos + QPoint(20, 10);
            QTest::mouseMove(viewport, to);
            QCOMPARE(viewport->cursor().shape(), Qt::ClosedHandCursor);
            QTest::mouseRelease(viewport, button, {}, to);
        };

        reenter();
        QCOMPARE(viewport->cursor().shape(), Qt::ArrowCursor);
        pan(Qt::LeftButton);
        QCOMPARE(viewport->cursor().shape(), Qt::ArrowCursor);
        reenter();
        QCOMPARE(viewport->cursor().shape(), Qt::ArrowCursor);

        page->toolbar()->select_tool("rect");
        pan(Qt::MiddleButton);
        QCOMPARE(viewport->cursor().shape(), Qt::CrossCursor);
        reenter();
        QCOMPARE(viewport->cursor().shape(), Qt::CrossCursor);
        page->toolbar()->select_tool("cursor");
        QCOMPARE(viewport->cursor().shape(), Qt::ArrowCursor);
        reenter();
        QCOMPARE(viewport->cursor().shape(), Qt::ArrowCursor);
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

    // 分块画出来的结果和整张一次画的一样，块的接缝上没有断口。
    void aLargeExportEqualsTheSceneRenderedAtOnce() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images({{"a", solid(2600, 1500, QColor(230, 240, 250))}});
        annotate(*window);
        auto *page = window->annotator();
        draw_box(*window, QRectF(200, 200, 2200, 1100));
        page->toolbar()->select_tool("highlighter");
        draw(*window, QPointF(300, 1024), QPointF(2300, 1024));
        page->toolbar()->select_tool("cursor");
        window->preview()->finish_editing();
        QImage expected(2600, 1500, QImage::Format_RGB32);
        expected.fill(QColor(230, 240, 250));
        {
            QPainter painter(&expected);
            painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
            window->preview()->canvas()->scene()->render(&painter, expected.rect(), expected.rect());
        }
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(recorder.copied.size(), 1);
        const QImage made = recorder.copied[0].convertToFormat(QImage::Format_RGB32);
        QCOMPARE(made.size(), expected.size());
        // 抗锯齿的边在两种画法里可能差一两个色阶，断口会差几十。
        int most = 0;
        for (int y = 0; y < made.height(); ++y) {
            const auto *a = made.constScanLine(y), *b = expected.constScanLine(y);
            for (int x = 0; x < made.width() * 4; ++x) if (x % 4 != 3) most = std::max(most, std::abs(a[x] - b[x]));
        }
        QVERIFY2(most <= 2, qPrintable(QString::number(most)));
        QVERIFY(expected.pixelColor(1024, 1024) != QColor(230, 240, 250));
    }

    // 透明背景的拼图标注后空白处仍是透明的。
    void aTransparentCollageStaysTransparent() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images({{"a", solid(300, 100, Qt::red)}, {"b", solid(100, 100, Qt::blue)}});
        window->document()->set_background({BackgroundKind::Transparent});
        annotate(*window);
        draw_box(*window, QRectF(20, 20, 60, 60));
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(recorder.copied.size(), 1);
        QCOMPARE(recorder.copied[0].pixelColor(10, 150).alpha(), 0);
        QCOMPARE(recorder.copied[0].pixelColor(150, 150), QColor(Qt::blue));
    }

    // 收起工具后标注还在画布上，输出也带着。
    void annotationsStayOnTheCollageAfterTheToolsClose() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 200, 200));
        window->leave_annotation();
        QCOMPARE(drawings(*window), 1);
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(recorder.copied.size(), 1);
        QVERIFY(recorder.copied[0].pixelColor(100, 200) != QColor(Qt::white));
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

    // 画着的时候从截图或钉图加图：图直接出现在画布上，工具还开着。
    void anImageFromOutsideJoinsTheCanvasWhileAnnotating() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 200, 200));
        window->add_images({{"c", solid(50, 50, Qt::green)}});
        QVERIFY(window->annotating());
        QCOMPARE(window->document()->image_count(), 3);
        QCOMPARE(window->list()->rows().size(), 1);
        QCOMPARE(window->list()->selection(), QSet<quint64>{window->list()->rows()[0]->id()});
        QCOMPARE(drawings(*window), 1);
        window->leave_annotation();
        QCOMPARE(window->list()->rows().size(), 4);
    }

    void theZoomButtonsAndWheelMoveTheAnnotationCanvas() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images({{"a", solid(3000, 2400, Qt::white)}});
        annotate(*window);
        auto *view = window->preview();
        auto *bar = window->actions();
        const auto shown = [view] { return QString("%1%").arg(int(std::lround(view->zoom() * 100))); };
        const double fitted = view->zoom();
        QVERIFY(view->fit_mode() && fitted < 1.0);
        QCOMPARE(bar->zoom_label->text(), shown());
        // 工具栏在画布外的左栏里，适应窗口时整张图都露着。
        QVERIFY(view->x() > window->annotator()->toolbar()->geometry().right());
        QVERIFY(QRectF(view->viewport()->rect()).contains(view->canvas_rect()));
        bar->zoom_in_button->click();
        QCOMPARE(view->zoom(), fitted * 1.25);
        QCOMPARE(bar->zoom_label->text(), shown());
        bar->zoom_label->click();
        QCOMPARE(view->zoom(), 1.0);
        // 滚轮缩放时指针下的点不动；拖空白处平移。
        const QPoint at = view->viewport()->rect().center() + QPoint(80, 40);
        const QPointF under = view->mapToScene(at);
        wheel(view->viewport(), at, -120);
        QVERIFY(view->zoom() < 1.0);
        QVERIFY(QLineF(view->mapToScene(at), under).length() < 3);
        const QRectF before = view->canvas_rect();
        QTest::mousePress(view->viewport(), Qt::LeftButton, {}, at);
        QTest::mouseMove(view->viewport(), at + QPoint(-60, -30));
        QTest::mouseRelease(view->viewport(), Qt::LeftButton, {}, at + QPoint(-60, -30));
        QCOMPARE(view->canvas_rect().toRect().topLeft(), before.toRect().topLeft() + QPoint(-60, -30));
        // 选了工具：左键画，中键平移，滚轮调粗细。
        window->annotator()->toolbar()->select_tool("pen");
        const double zoom = view->zoom();
        const double width = view->canvas()->scene()->tool_controller->ctx.stroke_width;
        wheel(view->viewport(), at, 120);
        QCOMPARE(view->zoom(), zoom);
        QCOMPARE(view->canvas()->scene()->tool_controller->ctx.stroke_width, width + 1);
        QTest::mousePress(view->viewport(), Qt::MiddleButton, {}, at);
        QTest::mouseMove(view->viewport(), at + QPoint(20, 10));
        QTest::mouseRelease(view->viewport(), Qt::MiddleButton, {}, at + QPoint(20, 10));
        QCOMPARE(view->canvas_rect().toRect().topLeft(), before.toRect().topLeft() + QPoint(-40, -20));
        QCOMPARE(drawings(*window), 0);
        bar->fit_button->click();
        QCOMPARE(view->zoom(), fitted);
        QVERIFY(view->fit_mode());
    }

    // 在图外点文字或序号工具不会放下看不见的标注。
    void placingATextOutsideTheImageDoesNothing() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        auto *page = window->annotator();
        auto *view = window->preview();
        const int steps = window->document()->history_size();
        const QPoint outside = view->canvas_rect().toRect().topLeft() - QPoint(12, 12);
        for (const char *tool : {"number", "text"}) {
            page->toolbar()->select_tool(tool);
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, outside);
            QCOMPARE(window->document()->history_size(), steps);
            QVERIFY(!view->is_text_editing());
        }
        page->toolbar()->select_tool("number");
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->canvas_rect().center().toPoint());
        QCOMPARE(window->document()->history_size(), steps + 1);
    }

    // 马赛克取的是底下拼图的颜色。
    void aMosaicTakesTheColoursOfTheCollage() {
        Recorder recorder;
        auto window = make_window(recorder);
        QImage stripes(2400, 2000, QImage::Format_RGB32);
        for (int y = 0; y < stripes.height(); ++y) {
            auto *line = reinterpret_cast<QRgb *>(stripes.scanLine(y));
            for (int x = 0; x < stripes.width(); ++x) line[x] = x % 2 ? qRgb(255, 255, 255) : qRgb(0, 0, 0);
        }
        window->add_images({{"a", stripes}});
        annotate(*window);
        auto *page = window->annotator();
        config_->update_settings("mosaic", {{"draw_mode", "rect"}, {"style", "pixelate"}});
        page->toolbar()->select_tool("mosaic");
        draw(*window, QPointF(400, 400), QPointF(1600, 1200));
        window->start_output(CollageWindow::Output::Copy);
        QTRY_COMPARE(recorder.copied.size(), 1);
        const int grey = recorder.copied[0].pixelColor(1000, 800).red();
        QVERIFY2(grey > 100 && grey < 155, qPrintable(QString::number(grey)));
        QCOMPARE(recorder.copied[0].pixelColor(200, 200).red(), 0);
    }

    void aCanceledAnnotatedOutputDeliversNothing() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images({{"a", solid(3000, 2000, Qt::white)}});
        annotate(*window);
        draw_box(*window, QRectF(100, 100, 2000, 1500));
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        QVERIFY(window->busy());
        // 生成中不接受新的输出。
        QVERIFY(!window->start_output(CollageWindow::Output::Save));
        window->cancel_output();
        QTest::qWait(300);
        QVERIFY(recorder.copied.isEmpty());
        QVERIFY(!window->busy());
        // 生成的是开始时的样子，期间撤销不影响它，也仍算有改动。
        window->start_output(CollageWindow::Output::Copy);
        window->undo();
        QCOMPARE(drawings(*window), 0);
        QTRY_COMPARE(recorder.copied.size(), 1);
        QVERIFY(recorder.copied[0].pixelColor(100, 800) != QColor(Qt::white));
        QVERIFY(window->has_unsaved_work());
    }

    // 工具栏跟面板缩放、窗口跟窗口缩放；最小的窗口、最大的工具栏也不伸出页面，设置面板留在顶部条里，不压画布和工具栏。
    void theAnnotationToolbarStaysInsideTheWindow() {
        const auto restore = qScopeGuard([] {
            get_ui_scale().set_percent(100);
            get_dialog_scale().set_percent(100);
        });
        for (const auto &[ui, dialog] : {std::pair{100, 100}, std::pair{200, 80}, std::pair{200, 100}, std::pair{80, 150}}) {
            get_ui_scale().set_percent(ui);
            get_dialog_scale().set_percent(dialog);
            // 所有工具都摆在外面，最长。
            QJsonArray layout;
            for (const auto &key : toolbar_layout::COLLAGE.order) layout.append(QJsonArray{key, "show"});
            toolbar_layout::save_layout(*config_, layout, toolbar_layout::COLLAGE);
            Recorder recorder;
            auto window = make_window(recorder);
            window->resize(window->minimumSize());
            window->add_images(plain_images());
            annotate(*window);
            auto *page = window->annotator();
            auto *toolbar = page->toolbar();
            QCOMPARE(toolbar->width(), scaled(Toolbar::BASE_BTN_HEIGHT));
            const QString where = QString("ui %1%, dialog %2%").arg(ui).arg(dialog);
            QVERIFY2(page->column()->geometry().contains(toolbar->geometry()), qPrintable(where + QString(": %1 of %2").arg(toolbar->height()).arg(page->column()->height())));
            QVERIFY(page->undo_button()->isVisible() && page->redo_button()->isVisible());
            QVERIFY(toolbar->geometry().right() < window->preview()->x());
            for (const char *tool : {"pen", "highlighter", "rect", "arrow", "number", "text", "mosaic", "spotlight", "watermark"}) {
                toolbar->select_tool(tool);
                auto *panel = toolbar->ensure_panel_for_tool(tool);
                QVERIFY2(panel->isVisible(), qPrintable(where + tool));
                // 面板变宽时顶部条可能加高，画布和工具栏随后让开。
                QTRY_VERIFY2(panel->geometry().bottom() < window->preview()->y() && panel->y() >= page->top_bar()->y(), qPrintable(where + ": " + tool + " panel covers the canvas"));
                QTRY_VERIFY2(panel->geometry().bottom() < toolbar->y(), qPrintable(where + ": " + tool + " panel covers the toolbar"));
                for (const QWidget *button : std::initializer_list<const QWidget *>{page->back_button(), page->undo_button(), page->redo_button()})
                    QVERIFY2(!panel->geometry().intersects(QRect(button->mapTo(window.data(), QPoint(0, 0)), button->size())), qPrintable(where + ": " + tool + " panel covers a button"));
                QVERIFY2(page->column()->geometry().contains(toolbar->geometry()), qPrintable(where + ": " + tool + " pushes the toolbar out"));
                QVERIFY2(page->top_bar()->geometry().contains(panel->geometry()), qPrintable(where + ": " + tool + " panel leaves the page"));
                for (const auto *control : panel->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
                    if (control->isHidden() || control->isWindow() || control->objectName() == "separator") continue;
                    QVERIFY2(panel->rect().contains(control->geometry()), qPrintable(where + ": " + tool + " cuts off a control"));
                }
            }
            discard(window);
            settle();
        }
        config_->set_app_setting("collage_toolbar_layout", "");
    }

    // 工具的设置排在「返回拼图」右边，顶部条不加高；放不下时单占一行。
    void theToolSettingsSitInTheTopStrip() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        const int bar_height = window->panel()->height();
        annotate(*window);
        auto *page = window->annotator();
        auto *back = page->back_button();
        auto *toolbar = page->toolbar();
        toolbar->select_tool("rect");
        const QWidget *panel = toolbar->ensure_panel_for_tool("rect");
        back->setText("<");
        toolbar->place();
        const int top = page->top_bar()->y();
        QTRY_COMPARE(window->preview()->y(), top + bar_height);
        QVERIFY(panel->x() > back->geometry().right());
        QVERIFY(panel->y() >= top && panel->geometry().bottom() < top + bar_height);
        back->setText(QString(200, 'x'));
        toolbar->place();
        QTRY_VERIFY(window->preview()->y() > top + bar_height);
        QVERIFY(panel->y() >= top + bar_height && panel->geometry().bottom() < window->preview()->y());
    }

    // 工具栏和设置是窗口的一部分：自己不画底，透出窗口的颜色，深浅主题一换就跟着换。
    void theAnnotationToolsWearTheWindowColours() {
        const auto restore = qScopeGuard([] { get_ui_theme()->set_mode("light", false); });
        get_ui_theme()->set_mode("light", false);
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        auto *page = window->annotator();
        auto *toolbar = page->toolbar();
        toolbar->select_tool("rect");
        auto *panel = toolbar->ensure_panel_for_tool("rect");
        const auto darkest = [](const QIcon &icon) {
            const QImage image = icon.pixmap(24, 24).toImage();
            int low = 255;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (const QColor c = image.pixelColor(x, y); c.alpha() > 200) low = std::min(low, c.lightness());
            return low;
        };
        for (const char *mode : {"light", "dark"}) {
            get_ui_theme()->set_mode(mode, false);
            QApplication::processEvents();
            const QImage shot = window->grab().toImage();
            const auto at = [&](const QPoint &point) { return shot.pixelColor(point * shot.devicePixelRatio()); };
            const QColor strip = at(page->top_bar()->geometry().topLeft() + QPoint(4, 4));
            // 按钮之间、设置的四角都是窗口的底色。
            QCOMPARE(at(toolbar->geometry().topLeft() + QPoint(1, 1)), at(page->column()->geometry().bottomLeft() + QPoint(1, -1)));
            QCOMPARE(at(panel->geometry().topLeft() + QPoint(6, 1)), strip);
            QCOMPARE(at(panel->geometry().bottomRight() - QPoint(2, 1)), strip);
            const bool dark = QString(mode) == "dark";
            QCOMPARE(strip.lightness() < 128, dark);
            QCOMPARE(darkest(toolbar->pen_btn->icon()) > 128, dark);
            QCOMPARE(panel_look(panel).ink.lightness() > 128, dark);
        }
        // 截图和钉图的工具栏仍是固定的浅色。
        Toolbar floating;
        QVERIFY(!panel_look(&floating).docked);
        QCOMPARE(panel_look(&floating).ink, CONTROL_INK);
    }

    // 撤销、重做和拼图的设置条在同一个位置，也是同一份历史。
    void theHistoryButtonsAreTheSameOnesInBothStrips() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        window->document()->clear_history();
        const auto place = [&](const QWidget *button) { return QRect(button->mapTo(window.data(), QPoint(0, 0)), button->size()); };
        const QRect undo_at = place(window->panel()->undo_button), redo_at = place(window->panel()->redo_button);
        annotate(*window);
        auto *page = window->annotator();
        QVERIFY(!page->undo_button()->isEnabled() && !page->redo_button()->isEnabled());
        draw_box(*window, QRectF(100, 100, 200, 200));
        QVERIFY(page->undo_button()->isEnabled());
        page->undo_button()->click();
        QCOMPARE(drawings(*window), 0);
        QVERIFY(!page->undo_button()->isEnabled() && page->redo_button()->isEnabled());
        page->redo_button()->click();
        QCOMPARE(drawings(*window), 1);
        if (!page->toolbar()->panels_below()) {
            QCOMPARE(place(page->undo_button()), undo_at);
            QCOMPARE(place(page->redo_button()), redo_at);
        }
        window->leave_annotation();
        window->panel()->undo_button->click();
        QCOMPARE(drawings(*window), 0);
    }

    // 收起的工具从左栏右侧弹出，不盖住工具栏，也不伸出页面。
    void theFoldedToolsOpenBesideTheToolbar() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(plain_images());
        annotate(*window);
        auto *toolbar = window->annotator()->toolbar();
        QVERIFY(toolbar->height() > toolbar->width());
        QCOMPARE(toolbar->more_btn->geometry().bottom(), toolbar->rect().bottom());
        toolbar->more_btn->click();
        auto *popup = toolbar->more_popup();
        QVERIFY(popup && popup->isVisible());
        QVERIFY(popup->x() >= toolbar->geometry().right());
        QVERIFY(popup->x() >= window->preview()->x());
        QVERIFY(window->rect().contains(popup->geometry()));
    }

    // ---- 复制单张、关闭确认、超大警告 ----

    void annotatingIsRefusedWithoutImages() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->request_annotate();
        QVERIFY(!window->annotating());
        QVERIFY(!window->actions()->annotate_button->isEnabled());
    }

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

    void withoutCandidatesThePlusOpensTheFileDialogDirectly() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->refresh_history();
        QCOMPARE(window->add_popup()->grid()->item_count(), 0);
        QVERIFY(!window->preview()->guide_grid()->isVisible());
        window->add_images(two_images());
        window->open_add_popup();
        QVERIFY(!window->add_popup()->isVisible());
        auto *dialog = window->findChild<QFileDialog *>();
        QVERIFY(dialog);
        dialog->reject();
    }

    void theEmptyWindowOffersTheRecentClipboardImages() {
        int calls = 0;
        int limit = 0;
        CollageWindow window;
        window.history = fake_history({11, 12, 13}, &calls, &limit);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *grid = window.preview()->guide_grid();
        QTRY_COMPARE(grid->item_count(), 3);
        QCOMPARE(calls, 1);
        QCOMPARE(limit, CollageWindow::HISTORY_LIMIT);
        QVERIFY(grid->isVisible());
        QVERIFY(grid->item_button(0)->toolTip().contains("chrome.exe"));
        // 同样的候选再读一次：不重建按钮。
        auto *first = grid->item_button(0);
        window.refresh_history();
        QTRY_COMPARE(calls, 2);
        QTest::qWait(20);
        QCOMPARE(grid->item_button(0), first);
        // 点一张就加进拼图，空状态收起。
        first->click();
        QTRY_COMPARE(window.document()->image_count(), 1);
        QVERIFY(!grid->isVisible());
        discard(&window);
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

    void anUnreadableCandidateIsReportedAndNothingIsAdded() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->history = fake_history({13});
        window->refresh_history();
        QTRY_COMPARE(window->preview()->guide_grid()->item_count(), 1);
        window->preview()->guide_grid()->item_button(0)->click();
        QTRY_COMPARE(window->last_toast(), QString("Could not read that image"));
        QCOMPARE(window->document()->image_count(), 0);
        window->history.full = nullptr;
        window->add_from_history(11);
        QCOMPARE(window->document()->image_count(), 0);
    }

    void theCandidatesFollowTheHistory() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->history = fake_history({11, 12});
        window->refresh_history();
        auto *grid = window->add_popup()->grid();
        QTRY_COMPARE(grid->item_count(), 2);
        // 复制了新图：排在最前。
        window->history = fake_history({15, 11, 12});
        window->refresh_history();
        QTRY_COMPARE(grid->item_count(), 3);
        QCOMPARE(grid->item_button(0)->id(), 15);
        // 连着刷新两次只认最后一次。
        window->history = fake_history({11});
        window->refresh_history();
        window->history = fake_history({12, 11});
        window->refresh_history();
        QTRY_COMPARE(grid->item_count(), 2);
        QTest::qWait(30);
        QCOMPARE(grid->item_count(), 2);
        // 历史清空、剪贴板功能关掉：候选也没有了。
        window->history = fake_history({});
        window->refresh_history();
        QTRY_COMPARE(grid->item_count(), 0);
        window->history = fake_history({11});
        window->history.available = [] { return false; };
        window->refresh_history();
        QTest::qWait(30);
        QCOMPARE(grid->item_count(), 0);
        QVERIFY(!window->preview()->guide_grid()->isVisible());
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

    // 先选的文件还没读完就又从截图加了一张：顺序仍按加的先后。
    void imagesKeepTheOrderTheyWereAddedIn() {
        Recorder recorder;
        auto window = make_window(recorder);
        QVERIFY(solid(900, 700, Qt::red).save(dir_.filePath("slow.png")));
        window->add_files({dir_.filePath("slow.png")});
        window->add_images({{"later", solid(10, 10, Qt::blue)}});
        QTRY_COMPARE(window->document()->image_count(), 2);
        QCOMPARE(window->document()->state().images[0].name, QString("slow.png"));
        QCOMPARE(window->document()->state().images[1].name, QString("later"));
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

    // 等得久了预览下沿出现进度条，处理完收起。
    void aLongReadShowsTheWaitBar() {
        Recorder recorder;
        auto window = make_window(recorder);
        std::atomic<bool> go{false};
        window->history = fake_history({11});
        window->history.full = [&go](qint64) {
            while (!go) QThread::msleep(5);
            return solid(20, 20, Qt::red);
        };
        auto *bar = window->findChild<WaitBar *>();
        QVERIFY(bar);
        window->add_from_history(11);
        QVERIFY(!bar->isVisible());
        QTRY_VERIFY(bar->isVisible());
        go = true;
        QTRY_COMPARE(window->document()->image_count(), 1);
        QVERIFY(!bar->isVisible() && !bar->show_pending());
    }

    // 超出一次刷新额度的缩放先画未平滑的，后台算好再换上。
    void hugeImagesAreScaledInTheBackground() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(600, 500);
        expose(preview);
        document.add_images({{"huge", solid(9000, 6000, Qt::red)}});
        preview.sync(true);
        const QPoint centre = preview.canvas_rect().center().toPoint();
        const QImage at_once = preview.grab().toImage();
        QVERIFY(preview.scaling());
        QCOMPARE(at_once.pixelColor(centre * at_once.devicePixelRatio()), QColor(Qt::red));
        QTRY_VERIFY(!preview.scaling());
        const QImage smooth = preview.grab().toImage();
        QVERIFY(!preview.scaling());
        QCOMPARE(smooth.pixelColor(centre * smooth.devicePixelRatio()), QColor(Qt::red));
    }

    void aNewClipboardImageRefreshesAnOpenWindowOnly() {
        int calls = 0;
        CollageWindow *window = CollageWindow::open_with({});
        window->history = fake_history({11}, &calls);
        collage_entry::clipboard_image_recorded();
        QTRY_COMPARE(window->add_popup()->grid()->item_count(), 1);
        QCOMPARE(calls, 1);
        window->hide();
        collage_entry::clipboard_image_recorded();
        QTest::qWait(30);
        QCOMPARE(calls, 1);
        window->close();
        settle();
        // 没有窗口时什么都不做。
        collage_entry::clipboard_image_recorded();
    }

    // 空状态里的剪贴板图片按窗口高度排一到三行，不和上面的按钮挤在一起。
    void theGuideShowsAsManyRowsOfCandidatesAsFit() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->setMinimumSize(0, 0);
        window->history = fake_history({11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22});
        window->refresh_history();
        auto *grid = window->preview()->guide_grid();
        QTRY_COMPARE(grid->item_count(), 12);
        const auto shown = [&] {
            QApplication::processEvents();
            int count = 0;
            for (int i = 0; i < 12; ++i) count += grid->item_button(i)->isVisibleTo(grid);
            return count;
        };
        window->resize(1200, 480);
        QCOMPARE(shown(), 4);
        window->resize(1200, 900);
        QCOMPARE(shown(), 12);
        QVERIFY(window->preview()->guide_add_button()->mapTo(window->preview(), QPoint(0, 0)).y() >= 0);
        QVERIFY(grid->mapTo(window->preview(), QPoint(0, grid->height())).y() <= window->preview()->height());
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

    void theContextMenuOffersRotateFlipCropAndRestore() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        const auto ids = ids_of(*window->document());
        const auto menu_texts = [&](const QSet<quint64> &selection) {
            window->list()->set_selection(selection);
            window->show_context_menu(*selection.begin(), QPoint(100, 100));
            QStringList texts;
            for (auto *widget : QApplication::topLevelWidgets())
                if (auto *menu = qobject_cast<QMenu *>(widget); menu && menu->isVisible()) {
                    for (auto *action : menu->actions())
                        if (!action->isSeparator()) texts << action->text();
                    menu->close();
                }
            return texts;
        };
        const QStringList single = menu_texts({ids[0]});
        for (const char *text : {"Rotate left", "Rotate right", "Flip horizontally", "Flip vertically", "Crop...", "Copy this image"}) QVERIFY2(single.contains(text), text);
        QVERIFY(!single.contains("Restore the original image"));
        const QStringList several = menu_texts({ids[0], ids[1]});
        QVERIFY(several.contains("Rotate left"));
        QVERIFY(!several.contains("Crop..."));
        // 改过的图才有「还原为原图」。
        window->list()->set_selection({ids[0]});
        window->transform_selected(Transform::FlipVertical);
        QVERIFY(menu_texts({ids[0]}).contains("Restore the original image"));
        QVERIFY(!menu_texts({ids[1]}).contains("Restore the original image"));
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

    // 四边的边距也一样；弹层留着。
    void enterInAMarginGoesToTheNextSide() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window));
        auto *panel = window->panel();
        panel->toggle_popup(panel->canvas_button);
        QTRY_VERIFY(panel->popup_of(panel->canvas_button)->isVisible());
        panel->margin_more_button->setChecked(true);
        panel->margin_top_spin->setFocus();
        for (auto *spin : {panel->margin_top_spin, panel->margin_bottom_spin, panel->margin_left_spin, panel->margin_right_spin}) {
            QCOMPARE(QApplication::focusWidget(), spin);
            spin->selectAll();
            QTest::keyClicks(spin, "7");
            QTest::keyClick(spin, Qt::Key_Return);
        }
        QCOMPARE(QApplication::focusWidget(), panel->margin_right_spin);
        QVERIFY(panel->popup_of(panel->canvas_button)->isVisible());
        QCOMPARE(window->document()->state().layout.margins, (Margins{7, 7, 7, 7}));
        panel->popup_of(panel->canvas_button)->hide();
    }

    // 裁切的四格里按回车是去下一格，不是确定。
    void enterInACropEdgeGoesToTheNextEdge() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window));
        window->list()->set_selection({ids_of(*window->document())[0]});
        window->crop_selected();
        QPointer<CollageCard> card = window->card();
        QVERIFY(card);
        auto *editor = card->card()->findChild<CollageCropEditor *>();
        editor->spin(Qt::LeftEdge)->setFocus();
        for (auto edge : {Qt::LeftEdge, Qt::TopEdge, Qt::RightEdge, Qt::BottomEdge}) {
            QCOMPARE(QApplication::focusWidget(), editor->spin(edge));
            editor->spin(edge)->selectAll();
            QTest::keyClicks(editor->spin(edge), "3");
            QTest::keyClick(editor->spin(edge), Qt::Key_Return);
        }
        QCOMPARE(QApplication::focusWidget(), editor->spin(Qt::BottomEdge));
        QCOMPARE(editor->trim(), QMargins(3, 3, 3, 3));
        settle();
        QVERIFY(card);
        QCOMPARE(window->document()->state().images[0].pixels.size(), QSize(100, 50));
        card->trigger(0);
    }

    void theCropLimitsKeepFourPixelsOfEveryEdge() {
        QImage image(30, 20, QImage::Format_ARGB32);
        image.fill(Qt::red);
        CollageCropEditor editor(image);
        QCOMPARE(editor.spin(Qt::LeftEdge)->maximum(), 26);
        QCOMPARE(editor.spin(Qt::TopEdge)->maximum(), 16);
        editor.spin(Qt::LeftEdge)->setValue(20);
        // 左边裁了 20，右边最多再裁 6。
        QCOMPARE(editor.spin(Qt::RightEdge)->maximum(), 6);
        editor.spin(Qt::RightEdge)->setValue(100);
        QCOMPARE(editor.trim().right(), 6);
        QCOMPARE(editor.result_size(), QSize(4, 20));
        editor.set_trim(QMargins(0, 0, 0, 0));
        QCOMPARE(editor.result_size(), QSize(30, 20));
        QCOMPARE(editor.spin(Qt::RightEdge)->maximum(), 26);
        // 预览能画出来：未裁的区域保持原样，裁掉的区域变暗。
        editor.resize(300, editor.sizeHint().height());
        editor.set_trim(QMargins(10, 0, 0, 0));
        const QImage painted = editor.grab().toImage();
        QVERIFY(!painted.isNull());
        const QImage preview = editor.preview()->grab().toImage();
        const QPoint dimmed(preview.width() / 2 - 2 * (preview.height() / 3), preview.height() / 2);
        const QPoint kept(preview.width() / 2 + 2 * (preview.height() / 3), preview.height() / 2);
        QVERIFY(preview.pixelColor(dimmed).red() < preview.pixelColor(kept).red());
    }

    void cropCardLabelsFollowTheWindowScale() {
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        get_dialog_scale().set_percent(200);
        CollageCropEditor editor(solid(100, 80, Qt::red));
        const auto labels = editor.findChildren<QLabel *>();
        // 四边名称和裁切后尺寸。
        QCOMPARE(labels.size(), 5);
        for (auto *label : labels) QCOMPARE(label->font().pointSizeF(), QApplication::font(label).pointSizeF() * 2);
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

    void aWindowThatIsNotShownClosesWithoutAsking() {
        QPointer<CollageWindow> window = new CollageWindow;
        window->add_images(two_images());
        QVERIFY(window->has_unsaved_work());
        window->close();
        settle();
        QVERIFY(!window);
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

    // 提示在滑块还按着时就弹出，之后继续拖的那段和前面是同一次改动。
    void cancellingTheLongCollageWarningUndoesTheWholeDrag() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images({{"a", solid(10, 14450, Qt::red)}, {"b", solid(10, 14450, Qt::blue)}});
        window->document()->set_gap(5);
        auto *slider = window->panel()->gap_slider->slider();
        slider->setSliderDown(true);
        slider->setSliderPosition(110);
        QVERIFY(window->card());
        slider->setSliderPosition(120);
        slider->setSliderDown(false);
        QCOMPARE(window->document()->state().layout.gap, 120);
        window->card()->trigger(0);
        settle();
        QCOMPARE(window->document()->state().layout.gap, 5);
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

    void theWindowClosesAfterCopyingWhenAsked() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        window->actions()->close_after_copy_action->setChecked(true);
        window->start_output(CollageWindow::Output::Copy);
        QTRY_VERIFY(!window || !window->isVisible());
        QCOMPARE(recorder.copied.size(), 1);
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

    // 钉图没成（图为空、或在「钉图太小」里选了否）：不关窗口、不提示成功、拼图仍算没带走。
    void aPinThatIsNotMadeKeepsTheCollageAndDoesNotClaimSuccess() {
        Recorder recorder;
        recorder.pin_result = false;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QSignalSpy done(window, &CollageWindow::output_done);
        window->start_output(CollageWindow::Output::Pin);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(recorder.pinned.size(), 1);
        QVERIFY(window->last_toast() != QString("Pinned to the screen"));
        QVERIFY(window->has_unsaved_work());
        QVERIFY(window->isVisible());
        QCOMPARE(window->document()->image_count(), 2);
        QVERIFY(window->has_unsaved_work());
        // 之后钉成了才算带走。
        recorder.pin_result = true;
        window->start_output(CollageWindow::Output::Pin);
        QTRY_COMPARE(done.size(), 2);
        QCOMPARE(window->last_toast(), QString("Pinned to the screen"));
        QVERIFY(!window->has_unsaved_work());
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

    // 生成中、卡片开着时用户加图被拒绝并提示；外部入口（截图、钉图）不受这条限制。
    void addingByHandIsRefusedWhileGeneratingOrACardIsOpen() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        QVERIFY(window->start_output(CollageWindow::Output::Copy));
        const QString file = dir_.filePath("extra.png");
        QVERIFY(solid(40, 40, Qt::green).save(file));
        window->add_files({file});
        QCOMPARE(window->document()->image_count(), 2);
        QCOMPARE(window->last_toast(), QString("Finish the current step before adding images"));
        QMimeData mime;
        mime.setImageData(solid(40, 40, Qt::green));
        window->add_mime(&mime, "pasted");
        QCOMPARE(window->document()->image_count(), 2);
        QTRY_VERIFY(!window->busy());
        window->add_files({file});
        QTRY_COMPARE(window->document()->image_count(), 3);
        // 卡片开着也一样。
        window->document()->set_mode(Mode::Free);
        window->request_mode(Mode::Vertical);
        QVERIFY(window->card());
        window->add_files({file});
        QCOMPARE(window->document()->image_count(), 3);
        window->card()->trigger(0);
        settle();
        window->add_files({file});
        QTRY_COMPARE(window->document()->image_count(), 4);
    }

    // 点生成时画面上超限的拼图：复制、钉图按钮置灰并写明原因，保存和标注仍可用。
    void shareButtonsAreDisabledForAHugeCollageWithTheNumbersInTheTip() {
        Recorder recorder;
        auto window = make_window(recorder);
        auto *bar = window->actions();
        window->add_images({{"a", solid(100, 50, Qt::red)}});
        QVERIFY(bar->copy_button->isEnabled() && bar->annotate_button->isEnabled() && bar->pin_button->isEnabled());
        QVERIFY(bar->copy_button->toolTip().isEmpty());
        // 单边 30000：画布 30000 × 15000。
        window->document()->set_fixed_width(30000);
        QVERIFY(bar->save_button->isEnabled() && bar->annotate_button->isEnabled());
        for (auto *button : QList<QAbstractButton *>{bar->copy_button, bar->pin_button}) {
            QVERIFY(!button->isEnabled());
            QVERIFY2(button->toolTip().contains("30000 × 15000"), qPrintable(button->toolTip()));
            QVERIFY(button->toolTip().contains("29000"));
            QVERIFY(button->toolTip().contains("60 million"));
        }
        // 单边 20000 没超过 29000，但 20000 × 10000 = 2 亿像素，超过 6000 万。
        window->document()->set_fixed_width(20000);
        QVERIFY(!bar->copy_button->isEnabled());
        QVERIFY(bar->copy_button->toolTip().contains("20000 × 10000"));
        QVERIFY(bar->save_button->isEnabled());
        // 8000 × 4000 = 3200 万，可以。
        window->document()->set_fixed_width(8000);
        QVERIFY(bar->copy_button->isEnabled() && bar->annotate_button->isEnabled() && bar->pin_button->isEnabled());
        QVERIFY(bar->copy_button->toolTip().isEmpty());
        // 没有图时的原因仍是「先加图」。
        window->document()->remove_layers({window->document()->state().images[0].id});
        QVERIFY(!bar->copy_button->isEnabled());
        QCOMPARE(bar->copy_button->toolTip(), QString("Add images first"));
    }

    // 最小化时第二个入口进来：窗口恢复出来，不是留在任务栏里。
    void openWithRestoresAMinimisedWindow() {
        auto *window = CollageWindow::open_with(two_images());
        window->setWindowState(window->windowState() | Qt::WindowMinimized);
        QVERIFY(window->windowState() & Qt::WindowMinimized);
        auto *again = CollageWindow::open_with({{"extra", solid(30, 30, Qt::green)}});
        QCOMPARE(again, window);
        QVERIFY(!(window->windowState() & Qt::WindowMinimized));
        QCOMPARE(window->document()->image_count(), 3);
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

    // 撤销、重做和模式切换在没有图时仍可用：删光之后能撤销回来。
    void undoStaysUsableAfterEveryImageIsRemoved() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        auto *panel = window->panel();
        window->document()->remove_layers({window->document()->state().images[0].id, window->document()->state().images[1].id});
        QCOMPARE(window->document()->image_count(), 0);
        QVERIFY(!panel->fixed_width_check->isEnabled());
        QVERIFY(!window->actions()->copy_button->isEnabled());
        QVERIFY(panel->undo_button->isEnabled());
        QVERIFY(panel->mode_switch->isEnabled());
        panel->undo_button->click();
        QCOMPARE(window->document()->image_count(), 2);
        QVERIFY(panel->fixed_width_check->isEnabled());
        QVERIFY(panel->redo_button->isEnabled());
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

    void theContextMenuActsOnTheSelection() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        const auto ids = ids_of(*window->document());
        window->list()->set_selection({ids[1]});
        window->show_context_menu(ids[1], QPoint(100, 100));
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        QStringList texts;
        for (auto *action : menu->actions()) texts << action->text();
        QVERIFY(texts.contains("Move up"));
        QVERIFY(texts.contains("Remove"));
        for (auto *action : menu->actions())
            if (action->text() == "Move up") action->trigger();
        menu->close();
        QCOMPARE(ids_of(*window->document()), QList<quint64>({ids[1], ids[0]}));
        window->show_context_menu(0, QPoint(100, 100));
        menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        QStringList blank;
        for (auto *action : menu->actions()) blank << action->text();
        QCOMPARE(blank, QStringList({"Add images...", "Paste"}));
        menu->close();
        // 自由模式的菜单有层级和恢复原始大小。
        window->document()->set_mode(Mode::Free);
        window->list()->set_selection({ids[0]});
        window->show_context_menu(ids[0], QPoint(100, 100));
        menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        texts.clear();
        for (auto *action : menu->actions()) texts << action->text();
        QVERIFY(texts.contains("Bring to front"));
        QVERIFY(texts.contains("Restore original size"));
        menu->close();
    }

    void theAddDialogOpensWithoutBlockingAndCanBeCancelled() {
        Recorder recorder;
        auto window = make_window(recorder);
        window->open_add_dialog();
        auto *dialog = window->findChild<QFileDialog *>();
        QVERIFY(dialog);
        QVERIFY(dialog->nameFilters().join(";;").contains("*.png"));
        QCOMPARE(dialog->fileMode(), QFileDialog::ExistingFiles);
        dialog->reject();
        settle();
        QCOMPARE(window->document()->image_count(), 0);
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

    void aNewUserStartsInFreeModeAndTheChoiceIsRemembered() {
        settings_->clear();
        Recorder recorder;
        for (const Mode mode : {Mode::Free, Mode::Vertical, Mode::Horizontal, Mode::Free}) {
            auto window = make_window(recorder);
            // 第一轮是默认值；之后是上一轮关窗时的选择。
            static Mode expected = Mode::Free;
            QCOMPARE(window->document()->state().layout.mode, expected);
            window->request_mode(mode);
            QCOMPARE(window->document()->state().layout.mode, mode);
            expected = mode;
            discard(window);
            settle();
        }
    }

    // 自由排版没动过就换成纵向、横向，不问；摆过才问。
    void leavingFreeModeAsksOnlyAfterSomethingWasPlaced() {
        config_->set_collage_mode("free");
        Recorder recorder;
        auto window = make_window(recorder);
        window->add_images(two_images());
        window->add_images({{"c", solid(10, 10, Qt::green)}});
        window->request_mode(Mode::Vertical);
        QVERIFY(!window->card());
        QCOMPARE(window->document()->state().layout.mode, Mode::Vertical);
        window->undo();
        const auto id = ids_of(*window->document())[0];
        QVERIFY(window->document()->set_free_rects({{id, QRect(5, 5, 40, 30)}}));
        window->request_mode(Mode::Vertical);
        QVERIFY(window->card());
        QCOMPARE(window->document()->state().layout.mode, Mode::Free);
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

    void openWithReusesTheOnlyWindow() {
        auto *first = CollageWindow::open_with(two_images());
        QVERIFY(first->isVisible());
        QCOMPARE(CollageWindow::existing(), first);
        QCOMPARE(first->document()->image_count(), 2);
        auto *second = CollageWindow::open_with({{"c", solid(10, 10, Qt::green)}});
        QCOMPARE(second, first);
        QCOMPARE(first->document()->image_count(), 3);
        discard(first);
        settle();
        QCOMPARE(CollageWindow::existing(), nullptr);
        // 记下了大小：再开时按它。
        config_->set_collage_window_size("1100,700");
        auto *again = CollageWindow::open_with({});
        QCOMPARE(again->size(), QSize(1100, 700).boundedTo(available_screen()));
        again->close();
        settle();
    }

    void thePinButtonKeepsTheWindowOnTop() {
        Recorder recorder;
        auto window = make_window(recorder);
        QVERIFY(!window->pin_button()->isChecked());
        window->pin_button()->click();
        QVERIFY(config_->get_collage_on_top());
        QCOMPARE(window->pin_button()->toolTip(), QString("Always on top: ON"));
        window->pin_button()->click();
        QVERIFY(!config_->get_collage_on_top());
    }

    void theCaptionFollowsTheSharedLayout() {
        use_test_app_icon();
        CollageWindow window;
        VERIFY_STANDARD_CAPTION(window);
    }

    void overlongStatusTextIsElidedWithTheFullTextInTheTip() {
        CollageDocument document;
        CollagePreview preview(&document);
        preview.resize(300, 400);
        expose(preview);
        document.add_images({{"a", solid(100, 100, Qt::red)}, {"b", solid(100, 100, Qt::blue)}});
        document.set_fixed_width(30000);
        preview.sync(true);
        QVERIFY(preview.status_text().endsWith("(Super-long image, save only)"));
        // 放在窗口里量：单独作为顶层窗口时布局不让它再窄。
        QWidget host;
        host.resize(1700, 80);
        CollageActionBar bar(&host);
        expose(host);
        bar.resize(1600, 58);
        bar.set_status(preview.status_text());
        for (int width = 1600; width > 300 && bar.status_label()->text() == preview.status_text(); width -= 10) bar.resize(width, 58);
        // 放不下时先把标注、钉到屏幕收成图标，名字进悬停提示；还不够才省略。
        QVERIFY(bar.compact());
        QVERIFY(bar.annotate_button->text().isEmpty() && !bar.annotate_button->toolTip().isEmpty());
        QVERIFY(bar.status_label()->text().endsWith("…"));
        QCOMPARE(bar.status_label()->toolTip(), preview.status_text());
        // 宽了、文字短了就整句显示，不带提示。
        bar.resize(1600, bar.height());
        bar.set_status("2 images · 200 × 100 px");
        QVERIFY(!bar.compact());
        QCOMPARE(bar.annotate_button->text(), QString("Annotate"));
        QVERIFY(bar.annotate_button->toolTip().isEmpty());
        QCOMPARE(bar.status_label()->text(), QString("2 images · 200 × 100 px"));
        QVERIFY(bar.status_label()->toolTip().isEmpty());
    }

    // 当前能做什么：鼠标停在没有图的地方才弹出，停在图上不挡。
    void theHintShowsOverBlankSpaceOnly() {
        FreeBoard board;
        board.setup();
        QCOMPARE(board.preview.hint_text(), QString("Drag to move · Ctrl disables snapping"));
        const auto hover = [&](const QPoint &pos) {
            QToolTip::hideText();
            QHelpEvent event(QEvent::ToolTip, pos, board.preview.mapToGlobal(pos));
            QApplication::sendEvent(board.preview.viewport(), &event);
            return QToolTip::text();
        };
        QCOMPARE(hover(QPoint(4, 4)), board.preview.hint_text());
        hover(board.center_of(board.a).toPoint());
        QTRY_VERIFY(!QToolTip::isVisible());
        board.document.set_mode(Mode::Vertical);
        QVERIFY(board.preview.hint_text().isEmpty());
        board.document.set_per_gap(true);
        QVERIFY(!board.preview.hint_text().isEmpty());
        QToolTip::hideText();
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

    // 确认卡片里的文字和按钮在每种语言、每档缩放下放得下：不被挤出、不超出窗口。
    void theCardsFitEveryLanguageAtEveryWindowScale() {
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
                for (const char *which : {"close", "oversize", "free_to_linear", "crop"}) {
                    Recorder recorder;
                    auto window = make_window(recorder);
                    window->resize(window->minimumSize());
                    window->add_images(two_images());
                    const QString where = QString("%1 at %2%, %3 card").arg(code).arg(percent).arg(which);
                    const QString name = which;
                    if (name == "close") {
                        window->close();
                    } else if (name == "oversize") {
                        window->document()->set_fixed_width(30000);
                    } else if (name == "crop") {
                        window->list()->set_selection({ids_of(*window->document())[0]});
                        window->crop_selected();
                    } else {
                        // 新窗口沿用上次的排版；从有序排版转成自由排版，才有会丢的位置和大小。
                        window->document()->set_mode(Mode::Vertical);
                        window->document()->set_mode(Mode::Free);
                        window->request_mode(Mode::Vertical);
                    }
                    QApplication::processEvents();
                    auto *card = window->card();
                    QVERIFY2(card, qPrintable(where + ": no card"));
                    QVERIFY2(window->rect().contains(card->card()->geometry()), qPrintable(where + ": the card leaves the window"));
                    for (auto *button : card->buttons()) QVERIFY2(button->width() >= button->sizeHint().width(), qPrintable(where + ": a button is squeezed"));
                    for (auto *label : card->card()->findChildren<QLabel *>()) {
                        if (label->wordWrap()) QVERIFY2(label->height() >= label->heightForWidth(label->width()), qPrintable(where + ": a text is cut"));
                        else if (!label->text().isEmpty()) QVERIFY2(label->width() >= label->sizeHint().width(), qPrintable(where + ": a label is cut"));
                    }
                    for (auto *spin : card->card()->findChildren<QSpinBox *>()) QVERIFY2(spin->width() >= spin->sizeHint().width(), qPrintable(where + QString(": a number box is cut (%1 < %2, card %3)").arg(spin->width()).arg(spin->sizeHint().width()).arg(card->card()->width())));
                    card->dismiss();
                    discard(window);
                    settle();
                }
            }
        }
    }

    // ---- 入口 ----

    void entryNamesSayWhereAnImageCameFrom() {
        const QDateTime when(QDate(2026, 12, 21), QTime(12, 3, 45));
        QCOMPARE(collage_entry::image_name(collage_entry::Source::Screenshot, when), i18n_tr("Screenshot", "CollageEntry") + " 12:03:45");
        QCOMPARE(collage_entry::image_name(collage_entry::Source::Pin, when), i18n_tr("Pin", "CollageEntry") + " 12:03:45");
        QCOMPARE(collage_entry::image_name(collage_entry::Source::Clipboard, when), i18n_tr("Clipboard", "CollageEntry") + " 12:03:45");
        QVERIFY(i18n_tr("Screenshot", "CollageEntry") != i18n_tr("Pin", "CollageEntry"));
    }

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

    void theWindowIsNewWhenTheLastOneWasClosed() {
        collage_entry::add_image(solid(8, 8, Qt::red), collage_entry::Source::Screenshot);
        auto *first = CollageWindow::existing();
        QVERIFY(first);
        discard(first);
        settle();
        QVERIFY(!CollageWindow::existing());
        collage_entry::add_image(solid(8, 8, Qt::red), collage_entry::Source::Screenshot);
        QVERIFY(CollageWindow::existing());
        QCOMPARE(CollageWindow::existing()->document()->state().images.size(), 1);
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

    void theThumbnailsFollowTheWindowScale() {
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        get_dialog_scale().set_percent(200);
        CollageWindow window;
        window.show();
        window.add_images({{"wide", solid(1920, 1080, Qt::red)}});
        QCOMPARE(window.list()->rows().first()->thumb_rect().size(), QSize(192, 108));
        QCOMPARE(window.list()->rows().first()->remove_button()->size(), QSize(40, 40));
        QCOMPARE(window.list()->add_tile()->size(), QSize(192, 88));
    }

    void panelIconButtonsFollowTheWindowScale() {
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        get_dialog_scale().set_percent(200);
        CollageWindow window;
        QCOMPARE(window.panel()->lock_button->iconSize(), QSize(36, 36));
        QCOMPARE(window.panel()->margin_more_button->iconSize(), QSize(28, 28));
        QCOMPARE(window.panel()->undo_button->iconSize(), QSize(36, 36));
    }

    void contextMenusFollowTheWindowScale() {
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        get_dialog_scale().set_percent(200);
        CollageWindow window;
        window.show();
        window.add_images(two_images());
        const auto ids = ids_of(*window.document());
        window.list()->set_selection({ids[1]});
        window.show_context_menu(ids[1], QPoint(100, 100));
        QMenu *menu = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *candidate = qobject_cast<QMenu *>(widget); candidate && candidate->isVisible()) menu = candidate;
        QVERIFY(menu);
        QCOMPARE(menu->font().pointSizeF(), QApplication::font(menu).pointSizeF() * 2);
        menu->close();
    }

    void theDisabledPrimaryButtonLooksDisabled() {
        CollageActionBar bar;
        expose(bar);
        bar.set_output_enabled(bar.copy_button, true, QString());
        const QImage enabled = bar.copy_button->grab().toImage();
        bar.set_output_enabled(bar.copy_button, false, "reason");
        QCOMPARE(bar.copy_button->toolTip(), QString("reason"));
        const QImage disabled = bar.copy_button->grab().toImage();
        // 按钮内、文字之外的一点：可用时是醒目的蓝，禁用后没有颜色。
        const QPoint spot(8, enabled.height() / 2);
        QVERIFY(enabled.pixelColor(spot).hslSaturation() > 120);
        QVERIFY(disabled.pixelColor(spot).hslSaturation() < 40 || disabled.pixelColor(spot).alpha() < 60);
        bar.set_output_enabled(bar.copy_button, true, "ignored");
        QVERIFY(bar.copy_button->toolTip().isEmpty());
    }

    // ---- 布局：工具栏、左栏、底栏、背景色块、预览 ----

    static int gray_at(const QImage &image, const QPoint &point) { return qGray(image.pixel(point)); }

    void theActionBarSpansTheWholeWindowBottom() {
        Recorder recorder;
        auto window = make_window(recorder);
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        window->setMinimumSize(0, 0);
        window->resize(1300, 760);
        window->add_images(two_images());
        QApplication::processEvents();
        auto *bar = window->actions();
        // 通栏：宽度是整个窗口去掉两道边，底边贴着窗口底边；左栏和预览在它上面。
        QCOMPARE(bar->width(), window->width() - 2 * dialog_scaled(1));
        QCOMPARE(bar->geometry().bottom() + 1 + dialog_scaled(1), window->height());
        QVERIFY(window->list()->geometry().bottom() < bar->geometry().top());
        QVERIFY(window->preview()->geometry().bottom() < bar->geometry().top());
        // 从左到右：状态、缩放、标注、钉到屏幕、更多、保存、复制。
        const QList<QWidget *> order = {bar->status_label(), bar->zoom_out_button, bar->zoom_label, bar->zoom_in_button, bar->fit_button, bar->annotate_button, bar->pin_button, bar->more_button, bar->save_button, bar->copy_button};
        int right = -1;
        for (QWidget *widget : order) {
            const int left = widget->mapTo(bar, QPoint(0, 0)).x();
            QVERIFY2(left > right, qPrintable(widget->metaObject()->className()));
            right = left + widget->width() - 1;
        }
        QVERIFY(right <= bar->width());
        QCOMPARE(bar->status_full(), QString("2 image(s) · 100 × 100 px"));
        QCOMPARE(bar->status_full(), window->preview()->status_text());
        // 画布放不下时复制灰掉，提示写原因。
        window->document()->set_fixed_width(30000);
        QApplication::processEvents();
        QVERIFY(!bar->copy_button->isEnabled());
        QVERIFY(!bar->copy_button->toolTip().isEmpty());
        QVERIFY(bar->save_button->isEnabled());
        QVERIFY(bar->status_full().endsWith("(Super-long image, save only)"));
    }

    // 工具栏放不下时先收起模式的文字，再收起各项的当前值；名字一直在，收起的进悬停提示。
    void theToolbarCollapsesInStepsWhenNarrow() {
        CollageDocument document;
        QWidget host;
        host.resize(1700, 80);
        CollageSettingsPanel panel(&document, &host);
        document.add_images(two_images());
        document.set_unify(UnifyTarget::Largest);
        panel.sync();
        panel.resize(1600, panel.height());
        host.show();
        QApplication::processEvents();
        QCOMPARE(panel.compact_level(), 0);
        QVERIFY(panel.size_button->toolTip().startsWith("Every image"));
        int width = 1600;
        int last = 0;
        while (panel.compact_level() < 2 && width > 100) {
            width -= 20;
            panel.resize(width, panel.height());
            QVERIFY(panel.compact_level() >= last);
            last = panel.compact_level();
            QVERIFY(panel.rect().contains(panel.redo_button->geometry()) || last == 2);
        }
        QCOMPARE(panel.compact_level(), 2);
        QVERIFY(panel.mode_switch->compact());
        QVERIFY(panel.size_button->toolTip().startsWith("Image width: Widest image\n"));
        panel.resize(1600, panel.height());
        QCOMPARE(panel.compact_level(), 0);
        QVERIFY(!panel.mode_switch->compact());
    }

    void theToolbarRunsAcrossTheTopWithTheModesFirst() {
        Recorder recorder;
        auto window = make_window(recorder);
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
        window->setMinimumSize(0, 0);
        window->resize(1300, 760);
        // 没有图时没有左栏，预览占满整个宽度。
        QApplication::processEvents();
        QVERIFY(window->list()->isHidden());
        QCOMPARE(window->preview()->width(), window->panel()->width());
        window->add_images(two_images());
        QApplication::processEvents();
        auto *panel = window->panel();
        auto *mode_switch = panel->mode_switch;
        QVERIFY(window->list()->isVisible());
        QCOMPARE(panel->width(), window->width() - 2 * dialog_scaled(1));
        QCOMPARE(panel->geometry().bottom() + 1, window->list()->geometry().top());
        QCOMPARE(panel->geometry().bottom() + 1, window->preview()->geometry().top());
        QCOMPARE(window->list()->geometry().right() + 1, window->preview()->geometry().left());
        int right = -1;
        for (QWidget *widget : std::initializer_list<QWidget *>{mode_switch, panel->size_button, panel->gap_button, panel->background_button, panel->canvas_button, panel->undo_button, panel->redo_button}) {
            QVERIFY(widget->geometry().left() > right);
            right = widget->geometry().right();
        }
        // 三项带图标和文字，点哪项发哪项的请求。
        QSignalSpy requests(panel, &CollageSettingsPanel::mode_requested);
        for (const Mode mode : {Mode::Horizontal, Mode::Free, Mode::Vertical}) {
            QTest::mouseClick(mode_switch, Qt::LeftButton, {}, mode_switch->item_rect(mode).center());
            QCOMPARE(requests.last()[0].value<Mode>(), mode);
        }
        QCOMPARE(requests.size(), 3);
        QVERIFY(mode_switch->item_rect(Mode::Vertical).right() < mode_switch->item_rect(Mode::Horizontal).left());
        QVERIFY(mode_switch->item_rect(Mode::Horizontal).right() < mode_switch->item_rect(Mode::Free).left());
    }

    void theBackgroundRowShowsFiveCaptionedBlocks() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.resize(1200, panel.height());
        expose(panel);
        document.add_images(two_images());
        panel.sync();
        auto *popup = panel.popup_of(panel.background_button);
        panel.toggle_popup(panel.background_button);
        QVERIFY(popup->isVisible());
        // 弹层里是五个大块：透明、自动、白、黑、更多，每块下面有字；常用色在「更多」里。
        QList<CollageSwatch *> shown;
        for (auto *swatch : popup->findChildren<CollageSwatch *>())
            if (swatch->isVisibleTo(popup)) shown << swatch;
        QCOMPARE(shown.size(), 5);
        const QStringList captions = {"Clear", "Auto", "White", "Black", "More"};
        QList<CollageSwatch *> blocks = panel.swatches().mid(0, 4);
        blocks << panel.more_block();
        for (int i = 0; i < 5; ++i) {
            QVERIFY2(shown.contains(blocks[i]), qPrintable(captions[i]));
            QCOMPARE(blocks[i]->caption(), captions[i]);
            // 块比原来的小色块大，说明文字放得进块的宽度。
            QVERIFY(blocks[i]->box_rect().width() > dialog_scaled(28));
            QVERIFY(blocks[i]->fontMetrics().horizontalAdvance(captions[i]) <= blocks[i]->width());
        }
        // 当前背景是「自动」：它带选中，其余没有。
        QVERIFY(blocks[1]->isChecked());
        QVERIFY(!blocks[0]->isChecked() && !blocks[2]->isChecked() && !blocks[3]->isChecked() && !blocks[4]->isChecked());
        // 选黑：选中环跟过去。
        blocks[3]->click();
        QVERIFY(blocks[3]->isChecked());
        QVERIFY(!blocks[1]->isChecked());
        // 五个块在同一行，间隔相同，宽度相同。
        for (int i = 1; i < 5; ++i) {
            QCOMPARE(blocks[i]->geometry().top(), blocks[0]->geometry().top());
            QVERIFY(std::abs(blocks[i]->width() - blocks[0]->width()) <= 1);
        }
        // 色块外框到板边：块里的色块本体在块中央。
        QCOMPARE(int(blocks[0]->box_rect().center().x()), blocks[0]->width() / 2);
    }

    void theMorePopupHoldsTheFavouritesAndACustomButton() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.show();
        document.add_images(two_images());
        panel.sync();
        panel.toggle_popup(panel.background_button);
        QApplication::processEvents();
        auto *popup = panel.color_popup();
        QVERIFY(!popup->isVisible());
        QTest::mouseClick(panel.more_block(), Qt::LeftButton);
        QVERIFY(popup->isVisible());
        // 弹层里只有常用色块和「自定义…」。
        const auto favourites = popup->swatch_host()->findChildren<CollageSwatch *>();
        QCOMPARE(favourites.size(), CollageSettingsPanel::default_favorite_colors().size());
        for (auto *swatch : favourites) QVERIFY(swatch->isVisibleTo(popup));
        QCOMPARE(popup->custom_button()->text(), QString("Custom color..."));
        QVERIFY(popup->custom_button()->isVisibleTo(popup));
        QCOMPARE(popup->findChildren<QAbstractButton *>().size(), favourites.size() + 1);
        // 弹层贴着「更多」块，左边对齐，在它下面（放不下才在上面）。
        const QRect more = QRect(panel.more_block()->mapToGlobal(QPoint(0, 0)), panel.more_block()->size());
        const QRect area = panel.screen()->availableGeometry();
        const int wanted = std::min(more.left(), area.right() + 1 - popup->panel_geometry().width());
        QCOMPARE(popup->panel_geometry().left(), wanted);
        QVERIFY(popup->panel_geometry().top() > more.bottom() || popup->panel_geometry().bottom() < more.top());
        // 点一个色块：背景换成它，弹层收起，「更多」块显示这个颜色并带选中。
        const QColor color = QColor::fromString(CollageSettingsPanel::default_favorite_colors()[2]);
        favourites[2]->click();
        QVERIFY(!popup->isVisible());
        QCOMPARE(document.state().background.kind, BackgroundKind::Custom);
        QCOMPARE(document.state().background.color, color);
        QVERIFY(panel.more_block()->isChecked());
        const QImage shot = panel.more_block()->grab().toImage();
        const QPointF centre = panel.more_block()->box_rect().center();
        QCOMPARE(shot.pixelColor(int(centre.x() * shot.devicePixelRatio()), int(centre.y() * shot.devicePixelRatio())), color);
        // 选回固定的块：「更多」恢复成没有颜色。
        panel.swatches()[2]->click();
        QVERIFY(!panel.more_block()->isChecked());
        // 「自定义…」：弹层先收起，再取色，新颜色成为背景并进了常用色。
        panel.pick_color = [](const QColor &, QWidget *) { return std::optional<QColor>(QColor("#336699")); };
        QTest::mouseClick(panel.more_block(), Qt::LeftButton);
        QVERIFY(popup->isVisible());
        popup->custom_button()->click();
        QVERIFY(!popup->isVisible());
        QCOMPARE(document.state().background.color, QColor("#336699"));
        QVERIFY(panel.favorite_colors().last().endsWith("336699"));
        // 删光常用色，弹层只剩「自定义…」。
        panel.set_favorite_colors({});
        settle();
        QCOMPARE(popup->swatch_host()->findChildren<CollageSwatch *>().size(), 0);
    }

    void thePanelHasNoGreyCaptionsUnderItsGroups() {
        CollageDocument document;
        CollageSettingsPanel panel(&document);
        panel.show();
        document.add_images(two_images());
        for (const Mode mode : {Mode::Vertical, Mode::Horizontal, Mode::Free}) {
            document.set_mode(mode);
            panel.sync();
            // 分组下面不放说明小字：露出来的小号标签只剩数值框后面的单位。
            for (auto *label : panel.findChildren<CaptionLabel *>())
                if (!label->text().isEmpty()) QCOMPARE(label->text(), QString("px"));
        }
        // 说明改放悬停提示。
        panel.sync();
        for (QWidget *widget : std::initializer_list<QWidget *>{panel.fixed_width_check, panel.fixed_height_check, panel.size_button, panel.gap_mode_switch, panel.margin_spin})
            QVERIFY2(!widget->toolTip().isEmpty(), widget->metaObject()->className());
        document.set_mode(Mode::Free);
        panel.sync();
        QVERIFY(!panel.auto_arrange_button->toolTip().isEmpty());
    }

    void undoAndRedoAreRoomyAndShowWhenDisabled() {
        for (const int percent : {100, 150}) {
            get_dialog_scale().set_percent(percent);
            const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
            CollageDocument document;
            CollageSettingsPanel panel(&document);
            panel.show();
            for (auto *button : {panel.undo_button, panel.redo_button}) {
                QVERIFY2(button->width() >= dialog_scaled(28) && button->height() >= dialog_scaled(28), qPrintable(QString("%1%").arg(percent)));
                QVERIFY(!button->icon().isNull());
                QVERIFY(button->text().isEmpty());
                // 禁用时的图标比可用时淡。
                const QSize size = button->iconSize();
                const QImage normal = button->icon().pixmap(size, QIcon::Normal).toImage();
                const QImage disabled = button->icon().pixmap(size, QIcon::Disabled).toImage();
                QVERIFY(normal != disabled);
            }
            // 窗口缩放放大，图标和可点区一起放大。
            QCOMPARE(panel.undo_button->width(), dialog_scaled(32));
            QCOMPARE(panel.undo_button->iconSize(), QSize(dialog_scaled(18), dialog_scaled(18)));
        }
    }

    void theMoreMenuChecksFollowTheSettings() {
        config_->set_collage_close_after_copy(true);
        config_->set_collage_close_after_save(false);
        CollageActionBar bar;
        QVERIFY(bar.close_after_copy_action->isCheckable() && bar.close_after_save_action->isCheckable());
        QVERIFY(bar.close_after_copy_action->isChecked());
        QVERIFY(!bar.close_after_save_action->isChecked());
        // 勾选写回原来的设置键。
        bar.close_after_save_action->setChecked(true);
        QVERIFY(config_->get_collage_close_after_save());
        bar.close_after_copy_action->setChecked(false);
        QVERIFY(!config_->get_collage_close_after_copy());
        // 点「更多」弹出菜单：只有这两项，开在按钮上方，右边对齐。
        bar.move(0, 200);
        bar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&bar));
        bar.more_button->click();
        QVERIFY(bar.more_menu->isVisible());
        QCOMPARE(bar.more_menu->actions().size(), 2);
        QCOMPARE(bar.more_menu->actions()[0], bar.close_after_copy_action);
        QCOMPARE(bar.more_menu->actions()[1], bar.close_after_save_action);
        QVERIFY(bar.more_menu->geometry().right() <= bar.more_button->mapToGlobal(QPoint(bar.more_button->width() - 1, 0)).x());
        QVERIFY(bar.more_menu->geometry().bottom() < bar.more_button->mapToGlobal(QPoint(0, 0)).y());
        bar.more_menu->close();
        // 菜单是单独的窗口，字体每次弹出都跟窗口缩放。
        get_dialog_scale().set_percent(200);
        const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
        bar.more_button->click();
        QCOMPARE(bar.more_menu->font().pointSizeF(), QApplication::font(bar.more_menu).pointSizeF() * 2);
        bar.more_menu->close();
    }

    void thePreviewBackdropIsDeeperThanTheSideColumns() {
        const auto restore = qScopeGuard([mode = get_ui_theme()->mode()] { get_ui_theme()->set_mode(mode == UIThemeMode::DARK ? "dark" : mode == UIThemeMode::LIGHT ? "light" : "system", false); });
        for (const char *theme : {"light", "dark"}) {
            get_ui_theme()->set_mode(theme, false);
            Recorder recorder;
            auto window = make_window(recorder);
            window->show();
            QVERIFY(QTest::qWaitForWindowExposed(window.get()));
            window->add_images(two_images());
            QApplication::processEvents();
            const QImage shot = window->grab().toImage();
            const double ratio = shot.devicePixelRatio();
            const auto spot = [&](QWidget *widget, QPoint inside) { return QPoint(int((widget->mapTo(window.get(), inside).x()) * ratio), int((widget->mapTo(window.get(), inside).y()) * ratio)); };
            const int backdrop = gray_at(shot, spot(window->preview(), QPoint(6, 6)));
            const int list = gray_at(shot, spot(window->list(), QPoint(window->list()->width() / 2, window->list()->height() - 8)));
            const int panel = gray_at(shot, spot(window->panel(), QPoint(window->panel()->width() / 2, 6)));
            QVERIFY2(backdrop < list - 10, qPrintable(QString("%1: backdrop %2, list %3").arg(theme).arg(backdrop).arg(list)));
            QVERIFY2(backdrop < panel - 10, qPrintable(QString("%1: backdrop %2, panel %3").arg(theme).arg(backdrop).arg(panel)));
            // 画布外面有一圈细边和阴影：画布左边外一个像素不是底色。
            auto *preview = window->preview();
            const QRectF canvas = preview->canvas_rect();
            const int edge = gray_at(shot, spot(preview, QPoint(int(canvas.left()) - 1, int(canvas.center().y()))));
            QVERIFY2(edge != backdrop, qPrintable(QString("%1: no edge around the canvas").arg(theme)));
            discard(window);
        }
    }

    void theZoomControlsSitInTheActionBarAndFollowThePreview() {
        Recorder recorder;
        auto window = make_window(recorder);
        auto *bar = window->actions();
        auto *preview = window->preview();
        // 没有图时没什么可缩放的。
        QVERIFY(!bar->zoom_out_button->isVisibleTo(bar));
        window->add_images({{"large", solid(2400, 1800, Qt::red)}});
        QVERIFY(bar->zoom_out_button->isVisibleTo(bar));
        for (auto *button : {bar->zoom_out_button, bar->zoom_in_button, bar->fit_button}) {
            QVERIFY(!button->icon().isNull());
            QVERIFY(button->text().isEmpty());
            QVERIFY(!button->toolTip().isEmpty());
            QVERIFY(button->width() >= dialog_scaled(28) && button->height() >= dialog_scaled(28));
        }
        const auto shown = [&] { return QString("%1%").arg(int(std::lround(preview->zoom() * 100))); };
        const double fitted = preview->zoom();
        QVERIFY(fitted < 1.0);
        QCOMPARE(bar->zoom_label->text(), shown());
        bar->zoom_in_button->click();
        QVERIFY(preview->zoom() > fitted);
        QCOMPARE(bar->zoom_label->text(), shown());
        bar->zoom_out_button->click();
        QCOMPARE(preview->zoom(), fitted);
        bar->zoom_label->click();
        QCOMPARE(bar->zoom_label->text(), QString("100%"));
        QVERIFY(!preview->fit_mode());
        bar->fit_button->click();
        QVERIFY(preview->fit_mode());
        QCOMPARE(bar->zoom_label->text(), shown());
        wheel(preview, QPointF(100, 100), 120);
        QCOMPARE(bar->zoom_label->text(), shown());
    }

    void theModeSwitchAndActionBarFollowTheWindowScale() {
        for (const int percent : {100, 200}) {
            get_dialog_scale().set_percent(percent);
            const auto restore = qScopeGuard([] { get_dialog_scale().set_percent(100); });
            CollageWindow window;
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            window.add_images(two_images());
            QApplication::processEvents();
            QCOMPARE(window.panel()->mode_switch->height(), dialog_scaled(34));
            const QFont window_font = window.font();
            for (auto *button : {static_cast<QAbstractButton *>(window.actions()->annotate_button), static_cast<QAbstractButton *>(window.actions()->pin_button),
                                 static_cast<QAbstractButton *>(window.actions()->save_button), static_cast<QAbstractButton *>(window.actions()->copy_button)}) {
                QVERIFY2(button->height() >= dialog_scaled(30), qPrintable(QString("%1% %2").arg(percent).arg(button->text())));
            }
            QCOMPARE(window.actions()->more_button->width(), dialog_scaled(32));
            QCOMPARE(window.panel()->mode_switch->font().pointSizeF(), window_font.pointSizeF());
        }
    }

    // 文字宽度要真实字体：每种语言、每档缩放下，默认大小下工具栏露出每项的当前值，底栏的按钮和状态都放得下。
    // 面板缩放比窗口缩放大时，工具设置换行，不从窗口右边切掉。
    void theToolSettingsFitEveryLanguageAtEveryPanelScale() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_ui_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 175, 200}) {
            get_ui_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                Recorder recorder;
                auto window = make_window(recorder);
                window->add_images(plain_images());
                annotate(*window);
                auto *page = window->annotator();
                for (const char *tool : {"pen", "highlighter", "rect", "arrow", "number", "text", "mosaic", "spotlight", "watermark"}) {
                    page->toolbar()->select_tool(tool);
                    const auto *panel = page->toolbar()->ensure_panel_for_tool(tool);
                    // 最小的窗口放得下，拉大再缩回来也放得下。
                    for (const QSize &size : {window->minimumSize(), QSize(1800, 900), window->minimumSize()}) {
                        window->resize(size);
                        const QString where = QString("%1 at %2%, %3 px: %4").arg(code).arg(percent).arg(size.width()).arg(tool);
                        QTRY_VERIFY2(page->top_bar()->geometry().contains(panel->geometry()) && panel->geometry().bottom() < window->preview()->y(), qPrintable(where));
                        for (const auto *control : panel->findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
                            if (!control->isHidden() && !control->isWindow() && control->objectName() != "separator")
                                QVERIFY2(panel->rect().contains(control->geometry()), qPrintable(where + " cuts off a control"));
                    }
                }
                discard(window);
                settle();
            }
        }
    }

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
