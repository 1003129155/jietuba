#include "canvas/items/arrow_item.h"
#include "canvas/items/background_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/item_record.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/smart_erase_fill.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/text_item.h"
#include "canvas/scene.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "core/constants.h"
#include "ocr/ocr_manager.h"
#include "pin/pin_animation.h"
#include "pin/pin_canvas.h"
#include "pin/pin_canvas_view.h"
#include "pin/pin_file_card.h"
#include "pin/pin_manager.h"
#include "pin/pin_ocr_manager.h"
#include "pin/pin_session.h"
#include "pin/pin_state.h"
#include "pin/pin_text_content.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "tools/number.h"
#include <QApplication>
#include <QDataStream>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QScopeGuard>
#include <QScreen>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <atomic>
#include <memory>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace jietuba;

namespace {
constexpr PinSession::Delays QUICK{120, 60, 40, 200};
// Longer than any of these, for telling that nothing happens.
// A busy machine without Windows' scheduling keeps the low-priority writer waiting longer.
constexpr int SETTLED_MS = ON_MAC ? 1500 : 500;

// Three frames, red, blue and green, 40 x 30.
const char *const ANIMATED_GIF =
    "R0lGODlhKAAeAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACwAAAAAKAAeAAAIOgABCBxIsKDBgwgTKlzIsKHDhxAjSpxIsaLFixgzatzIsaPHjyBDihxJsqTJkyhTqlzJ"
    "sqXLlzAxBgQAIfkEAQoAAQAsAAAAACgAHgCBAAD/AAAAAAAAAAAACDoAAQgcSLCgwYMIEypcyLChw4cQI0qcSLGixYsYM2rcyLGjx48gQ4ocSbKkyZMoU6pcybKly5cwMQYEACH5BAEKAAEALAAAAAAoAB4A"
    "gQD/AAAAAAAAAAAAAAg6AAEIHEiwoMGDCBMqXMiwocOHECNKnEixosWLGDNq3Mixo8ePIEOKHEmypMmTKFOqXMmypcuXMDEGBAA7";

QImage striped(const QSize &size = QSize(240, 160)) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    for (int x = 0; x < size.width(); x += 20) painter.fillRect(x, 0, 9, size.height(), QColor(x % 256, 200 - x % 200, 120));
    return image;
}

QImage plain_pixels(const QImage &image) { return image.convertToFormat(QImage::Format_ARGB32_Premultiplied); }

ItemReference reference_of(QGraphicsItem *item) { return ItemReference(dynamic_cast<TrackedItem *>(item)); }
}

// The offscreen platform activates every window it shows, also those shown without activating.
class NoActivation : public QObject {
protected:
    bool eventFilter(QObject *watched, QEvent *event) override { return event->type() == QEvent::WindowActivate && qobject_cast<PinWindow *>(watched); }
};

class PinSessionTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;
    QString folder_;
    std::unique_ptr<PinSession> session_;
    int run_ = 0;

    PinManager *manager() { return PinManager::instance(); }
    // The next start of the program: opens what the folder holds. How many pins that was.
    int start() {
        session_ = std::make_unique<PinSession>(config_, folder_, QUICK);
        QSignalSpy restored(session_.get(), &PinSession::restored);
        session_->start();
        if (!session_->restoring()) return 0;
        if (!QTest::qWaitFor([&] { return !restored.isEmpty(); }, 10000)) return -1;
        return restored[0][0].toInt();
    }
    // The process ends at once, as when another start ends it: nothing gets a chance to write.
    void kill() {
        session_.reset();
        manager()->close_all();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    // As QApplication::quit does it: the windows close one after another, then the application says goodbye.
    void quit() {
        for (auto *pin : manager()->get_all_pins()) pin->close();
        session_->finish();
        kill();
    }
    PinWindow *only_pin() { return manager()->count() == 1 ? manager()->get_all_pins().first() : nullptr; }
    QStringList files(const QString &filter = "*") const { return QDir(folder_).entryList({filter}, QDir::Files, QDir::Name); }
    QByteArray state_bytes() const {
        const auto names = files("*.pin");
        QFile file(QDir(folder_).filePath(names.value(0)));
        return names.size() == 1 && file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }
    std::optional<PinState> stored() const {
        PinState state;
        return read_pin_state(state_bytes(), state) == PinStateRead::Ok ? std::optional(state) : std::nullopt;
    }
    // Waits until what is on the disk no longer changes.
    bool settle() {
        if (!QTest::qWaitFor([&] { return files("*.pin").size() == manager()->count(); }, 5000)) return false;
        QTest::qWait(SETTLED_MS);
        return true;
    }
    static void draw(PinWindow *pin, QGraphicsItem *item) { pin->canvas->undo_stack->push_command(new AddItemCommand(pin->canvas->scene, reference_of(item))); }
    static QList<ItemRecord> records_of(PinWindow *pin) {
        QList<ItemRecord> records;
        for (const auto *item : pin->canvas->scene->annotations_in(pin->canvas->scene->scene_rect))
            if (auto record = record_item(item)) records.append(*std::move(record));
        return records;
    }
    QString write_gif(const QString &name) {
        const auto path = dir_.filePath(name);
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(QByteArray::fromBase64(ANIMATED_GIF)) > 0 ? path : QString();
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        if (!settings_) settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
        QCOMPARE(&config_->settings(), settings_);
    }
    void init() {
        settings_->clear();
        config_->set_ocr_enabled(false);
        config_->set_pin_restore_on_start(true);
        folder_ = dir_.filePath(QString("Pins%1").arg(++run_));
    }
    void cleanup() { kill(); }

    void itIsOffUntilTurnedOnAndThenLeavesTheDiskAlone() {
        settings_->clear();
        QVERIFY(!config_->get_pin_restore_on_start());
        QCOMPARE(start(), 0);
        manager()->create_pin(striped(), QPoint(30, 40), config_);
        QTest::qWait(SETTLED_MS);
        QVERIFY(!QFileInfo::exists(folder_));
    }

    void aPinComesBackAsItWas() {
        QCOMPARE(start(), 0);
        auto *pin = manager()->create_pin(striped(), QPoint(30, 40), config_);
        QPainterPath path(QPointF(20, 20));
        path.cubicTo({60, 90}, {120, 10}, {200, 120});
        draw(pin, new StrokeItem(path, QPen(QColor(200, 30, 30), 6)));
        draw(pin, new ArrowItem({20, 130}, {180, 60}, QPen(QColor(0, 90, 200), 4), ArrowItem::STYLE_SINGLE));
        draw(pin, new MosaicItem(path, 18, 12, pin->canvas->scene->background->reduced_image(12), QRectF(0, 0, 240, 160)));
        auto *number = new NumberItem(3, {100, 80}, 14, QColor(90, 0, 160));
        draw(pin, number);
        number->setRotation(15);
        NumberTool::set_next_number_and_refresh(pin->canvas->scene, 9);
        pin->rotate_image_cw();
        pin->flip_image_horizontal();
        for (int i = 0; i < 3; ++i) QTest::wheelEvent(pin->windowHandle(), QPointF(pin->rect().center()), QPoint(0, 120));
        pin->toggle_stay_on_top();
        pin->toggle_border_effect();
        pin->set_locked(true);
        pin->move(210, 90);
        const auto placement = pin->placement();
        QVERIFY(placement.scale > 1.2);
        const auto size = pin->size();
        const auto picture = plain_pixels(pin->get_current_image());
        const auto records = records_of(pin);
        QCOMPARE(records.size(), 4);
        QVERIFY(settle());
        QCOMPARE(files().size(), 2);
        kill();

        QCOMPARE(start(), 1);
        auto *back = only_pin();
        QVERIFY(back);
        QCOMPARE(back->placement(), placement);
        QCOMPARE(back->size(), size);
        QCOMPARE(back->pos(), QPoint(210, 90));
        QCOMPARE(plain_pixels(back->get_current_image()), picture);
        QCOMPARE(records_of(back), records);
        QCOMPARE(NumberTool::get_next_number(back->canvas->scene), 9);
        // The annotations are annotations still: each can be picked, and the last one undone first.
        const auto items = back->canvas->scene->annotations_in(back->canvas->scene->scene_rect);
        QVERIFY(back->view->smart_edit_controller->can_select_item(items.first(), Qt::ControlModifier));
        back->canvas->undo_stack->undo();
        QCOMPARE(records_of(back).size(), 3);
        QVERIFY(settle());
        QCOMPARE(stored()->items.size(), 3);
        QCOMPARE(files().size(), 2);
    }

    void aPinClosedByHandIsGoneFromTheDisk() {
        QCOMPARE(start(), 0);
        auto *kept = manager()->create_pin(striped(), QPoint(30, 40), config_);
        auto *closed = manager()->create_pin(striped(QSize(100, 80)), QPoint(330, 40), config_);
        QVERIFY(settle());
        QCOMPARE(files().size(), 4);
        closed->close_window();
        QTRY_COMPARE(files().size(), 2);
        // Closed again right after opening: it never gets there.
        manager()->create_pin(striped(QSize(90, 70)), QPoint(330, 40), config_)->close_window();
        QTest::qWait(SETTLED_MS);
        QCOMPARE(files().size(), 2);
        QCOMPARE(stored()->image_size, kept->orig_size());
        manager()->close_all();
        QTRY_COMPARE(files().size(), 0);
    }

    void endingTheProgramKeepsThePinsWithTheirLastChange() {
        QCOMPARE(start(), 0);
        auto *pin = manager()->create_pin(striped(), QPoint(30, 40), config_);
        QVERIFY(settle());
        // One moved just now, and one that was not written at all yet.
        pin->move(70, 80);
        manager()->create_pin(striped(QSize(100, 80)), QPoint(330, 40), config_);
        quit();
        QCOMPARE(files().size(), 4);
        QCOMPARE(start(), 2);
        QCOMPARE(manager()->get_all_pins()[0]->pos(), QPoint(70, 80));
        QCOMPARE(manager()->get_all_pins()[1]->pos(), QPoint(330, 40));
    }

    void hiddenPinsAreKeptAndShowAgain() {
        QCOMPARE(start(), 0);
        manager()->create_pin(striped(), QPoint(30, 40), config_)->move(50, 60);
        manager()->set_all_hidden(true);
        // Quitting leaves hidden windows alone, so they are not told to close.
        session_->finish();
        kill();
        QCOMPARE(start(), 1);
        QVERIFY(only_pin()->isVisible());
        QCOMPARE(only_pin()->pos(), QPoint(50, 60));
    }

    void aNewColorIsWrittenThoughNoUndoStepTellsOfIt() {
        QCOMPARE(start(), 0);
        auto *pin = manager()->create_pin(striped(), QPoint(30, 40), config_);
        auto *box = new RectItem({40, 40, 90, 50}, QPen(Qt::red, 4));
        draw(pin, box);
        QVERIFY(settle());
        const auto pen_of = [](const PinState &state) { return state.items[0].values["pen"].value<QPen>(); };
        QCOMPARE(pen_of(*stored()).color(), QColor(Qt::red));
        const int steps = pin->canvas->undo_stack->index();
        pin->view->smart_edit_controller->select_item(box);
        pin->view->apply_toolbar_color(Qt::green);
        QCOMPARE(box->pen().color(), QColor(Qt::green));
        QCOMPARE(pin->canvas->undo_stack->index(), steps);
        QTRY_COMPARE(pen_of(*stored()).color(), QColor(Qt::green));
    }

    void lookingAtAPinDoesNotWriteItAgain() {
        QCOMPARE(start(), 0);
        auto *pin = manager()->create_pin(striped(), QPoint(30, 40), config_);
        draw(pin, new RectItem({40, 40, 90, 50}, QPen(Qt::red, 4)));
        QVERIFY(settle());
        const QString state = QDir(folder_).filePath(files("*.pin").first());
        // A write replaces the file, which this older time would not survive.
        const auto old = QDateTime::currentDateTime().addDays(-1);
        {
            QFile file(state);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(old, QFileDevice::FileModificationTime));
        }
        for (int i = 0; i < 5; ++i) {
            pin->view->viewport()->update();
            QTest::qWait(80);
        }
        QTest::qWait(SETTLED_MS);
        QVERIFY(std::abs(QFileInfo(state).lastModified().msecsTo(old)) < 5000);
        pin->move(90, 90);
        QTRY_VERIFY(std::abs(QFileInfo(state).lastModified().msecsTo(old)) > 5000);
    }

    void aSmartEraseShowsItsPixelsWithoutRebuildingThem() {
        QCOMPARE(start(), 0);
        auto *pin = manager()->create_pin(striped(), QPoint(30, 40), config_);
        QPainterPath box;
        box.addRect(60, 40, 50, 40);
        auto *erase = new MosaicItem(box, 20, 8, pin->canvas->scene->background->reduced_image(8), QRectF(0, 0, 240, 160), true, MosaicKind::SmartErase);
        draw(pin, erase);
        QTRY_VERIFY(erase->smart_erase_fill()->ready());
        // Pixels only the original scene could give, as with a pin made from a capture.
        QImage patch(50, 40, QImage::Format_ARGB32_Premultiplied);
        patch.fill(QColor(10, 200, 30));
        erase->show_patch(SmartErasePatch{patch, QRectF(60, 40, 50, 40)});
        QVERIFY(settle());
        const auto picture = plain_pixels(pin->get_current_image());
        QCOMPARE(picture.pixelColor(80, 60), QColor(10, 200, 30));
        kill();
        const int runs = smart_erase_runs();
        QCOMPARE(start(), 1);
        QCOMPARE(plain_pixels(only_pin()->get_current_image()), picture);
        QTest::qWait(200);
        QCOMPARE(smart_erase_runs(), runs);
    }

    void aTextPinComesBackAsText() {
        QCOMPARE(start(), 0);
        const QString html = "<p>some <b>bold</b> words</p>";
        auto *pin = manager()->create_text_pin(std::make_unique<PinTextContent>("some bold words", html, true), QPoint(30, 40), config_);
        QVERIFY(settle());
        // Only what it says is stored, no picture of it.
        QCOMPARE(files().size(), 1);
        const auto formatted_size = pin->size();
        kill();
        QCOMPARE(start(), 1);
        QVERIFY(only_pin()->text_only());
        QVERIFY(only_pin()->text_formatted());
        QCOMPARE(only_pin()->text_content()->text(), QString("some bold words"));
        QCOMPARE(only_pin()->size(), formatted_size);
        QVERIFY(only_pin()->text_selection());

        only_pin()->toggle_text_formatting();
        QTRY_VERIFY(!only_pin()->text_content()->formatted());
        QTRY_VERIFY(!stored()->formatted);
        kill();
        QCOMPARE(start(), 1);
        QVERIFY(!only_pin()->text_formatted());
        // Its menu can still switch back.
        QVERIFY(only_pin()->text_content()->has_formatting());
    }

    void aFilePinComesBackWithItsFiles() {
        QStringList paths;
        for (const char *name : {"one.txt", "two.txt", "three.txt"}) {
            QFile file(dir_.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
            paths.append(file.fileName());
        }
        QCOMPARE(start(), 0);
        // Laid out in two columns, though one screen would hold three.
        const PinFileCard card(paths, QSize(PinFileCard::CELL_WIDTH * 2, PinFileCard::CELL_HEIGHT * 4));
        manager()->create_file_pin(card, QPoint(30, 40), config_);
        QVERIFY(settle());
        QCOMPARE(files().size(), 1);
        kill();
        QCOMPARE(start(), 1);
        QVERIFY(only_pin()->file_card());
        QCOMPARE(only_pin()->file_card()->files(), paths);
        QCOMPARE(only_pin()->size(), card.size());
        QCOMPARE(only_pin()->file_card()->columns(), 2);
    }

    void anAnimationPlaysAgainWithoutTheOriginalFile() {
        const auto path = write_gif("moving.gif");
        QCOMPARE(start(), 0);
        auto source = load_animation(path);
        QVERIFY(source);
        manager()->create_animation_pin(std::move(*source), QPoint(30, 40), config_);
        QVERIFY(settle());
        QCOMPARE(files("*.gif").size(), 1);
        kill();
        QVERIFY(QFile::remove(path));
        QCOMPARE(start(), 1);
        auto *back = only_pin();
        QVERIFY(back->animation());
        // Known by the file it came from: a save is named after it, and pinning it again is a repeat.
        QCOMPARE(back->animation()->source().file_path, path);
        QCOMPARE(QFileInfo(back->animation()->source().path()).fileName(), QString("moving.gif"));
        QCOMPARE(back->size(), QSize(40, 30));
        const auto first = back->base_pixmap().toImage().pixel(5, 5);
        QTRY_VERIFY(back->base_pixmap().toImage().pixel(5, 5) != first);
        back->flip_image_horizontal();
        QTRY_VERIFY(stored()->placement.flip_h);
        const QPointF inside(10, 10);
        QWheelEvent wheel(inside, back->mapToGlobal(inside), {}, {0, -120}, Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(back, &wheel);
        QVERIFY(back->placement().opacity < 1.0);
        QTRY_COMPARE(stored()->placement.opacity, back->placement().opacity);
        back->close_window();
        QTRY_COMPARE(files().size(), 0);
    }

    void aThumbnailComesBackAsOneAndGoesBackToItsPlace() {
        QCOMPARE(start(), 0);
        auto *pin = manager()->create_pin(striped(QSize(400, 300)), QPoint(30, 40), config_);
        pin->toggle_thumbnail_mode();
        pin->move(pin->pos() + QPoint(25, 10));
        const auto shown = pin->geometry();
        const auto placement = pin->placement();
        QVERIFY(placement.thumbnail);
        QVERIFY(settle());
        pin->toggle_thumbnail_mode();
        const auto full = pin->geometry();
        QCOMPARE(full.topLeft(), placement.position);
        pin->toggle_thumbnail_mode();
        kill();
        // The state is the one written before the way back and forth.
        QCOMPARE(start(), 1);
        QVERIFY(only_pin()->thumbnail_mode());
        QCOMPARE(only_pin()->geometry(), shown);
        QCOMPARE(only_pin()->placement(), placement);
        only_pin()->toggle_thumbnail_mode();
        QCOMPARE(only_pin()->geometry(), full);
    }

    void clickThroughComesBackWithBothOpacities() {
        config_->set_app_setting("pin_default_opacity", 0.8);
        QCOMPARE(start(), 0);
        auto *pin = manager()->create_pin(striped(), QPoint(30, 40), config_);
        pin->set_click_through(true);
        pin->set_click_through_opacity(0.3);
        QVERIFY(settle());
        kill();
        // The pin keeps its own values, whatever new pins get.
        config_->set_app_setting("pin_default_opacity", 1.0);
        QCOMPARE(start(), 1);
        QVERIFY(only_pin()->click_through());
        QVERIFY(std::abs(only_pin()->windowOpacity() - 0.3) < 0.01);
        only_pin()->set_click_through(false);
        QVERIFY(std::abs(only_pin()->windowOpacity() - 0.8) < 0.01);
    }

    void thePinsOpenInTheOrderTheyStood() {
        QCOMPARE(start(), 0);
        for (int i = 0; i < 3; ++i) manager()->create_pin(striped(QSize(100 + i, 80)), QPoint(30 + 20 * i, 40), config_);
        QTest::qWait(20);
        // The first one is brought to the front.
        QEvent activated(QEvent::WindowActivate);
        QCoreApplication::sendEvent(manager()->get_all_pins()[0], &activated);
        QVERIFY(settle());
        kill();
        NoActivation filter;
        qApp->installEventFilter(&filter);
        QCOMPARE(start(), 3);
        // Loaded side by side, so the order they open in is not told; the order they stand in is the desktop
        // test's. What is stored must not have changed by opening them.
        QList<std::pair<qint64, int>> order;
        for (const auto &name : files("*.pin")) {
            QFile file(QDir(folder_).filePath(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            PinState state;
            QCOMPARE(read_pin_state(file.readAll(), state), PinStateRead::Ok);
            order.append({state.raised, state.image_size.width()});
        }
        std::sort(order.begin(), order.end());
        QCOMPARE(order.last().second, 100);
    }

    void onlyTheTenUsedLastComeBack() {
        QCOMPARE(start(), 0);
        for (int i = 0; i < 13; ++i) {
            manager()->create_pin(striped(QSize(100 + i, 80)), QPoint(30 + 20 * i, 40), config_);
            QTest::qWait(3);
        }
        // An old one that is used again is among the last.
        auto *used = manager()->get_all_pins().first();
        QEvent activated(QEvent::WindowActivate);
        QApplication::sendEvent(used, &activated);
        QVERIFY(settle());
        QCOMPARE(files("*.pin").size(), 13);
        kill();
        QCOMPARE(start(), 10);
        QList<int> widths;
        for (auto *pin : manager()->get_all_pins()) widths.append(pin->orig_size().width());
        std::sort(widths.begin(), widths.end());
        QCOMPARE(widths, QList<int>({100, 104, 105, 106, 107, 108, 109, 110, 111, 112}));
        // The others are gone for good.
        QTRY_COMPARE(files("*.pin").size(), 10);
        QCOMPARE(files("*.png").size(), 10);
        kill();
        QCOMPARE(start(), 10);
    }
    void aPinFromAScreenThatIsGoneMovesIntoView() {
        const QList<QRect> screens{{0, 0, 1920, 1080}, {1920, 0, 1280, 1024}};
        const QRect inside(100, 100, 400, 300), over_the_edge(-350, 100, 400, 300);
        QCOMPARE(rect_on_screens(inside, screens), inside);
        // Enough of it shows to drag it back.
        QCOMPARE(rect_on_screens(over_the_edge, screens), over_the_edge);
        QCOMPARE(rect_on_screens(QRect(-390, 100, 400, 300), screens), QRect(0, 100, 400, 300));
        QCOMPARE(rect_on_screens(QRect(5000, 200, 400, 300), screens), QRect(2800, 200, 400, 300));
        QCOMPARE(rect_on_screens(QRect(300, -2000, 400, 300), screens), QRect(300, 0, 400, 300));
        // Small ones need to show whole, larger than a screen the top-left corner.
        QCOMPARE(rect_on_screens(QRect(-10, 50, 30, 30), {{0, 0, 1920, 1080}}), QRect(0, 50, 30, 30));
        QCOMPARE(rect_on_screens(QRect(9000, 9000, 5000, 4000), {{0, 0, 1920, 1080}}), QRect(0, 0, 5000, 4000));
        QCOMPARE(rect_on_screens(inside, {}), inside);

        QCOMPARE(start(), 0);
        manager()->create_pin(striped(), QPoint(30, 40), config_)->move(20000, 60);
        QVERIFY(settle());
        QCOMPARE(stored()->placement.position, QPoint(20000, 60));
        kill();
        QCOMPARE(start(), 1);
        QVERIFY(QGuiApplication::primaryScreen()->geometry().contains(only_pin()->geometry()));
    }

    void theSwitchTakesEffectAtOnce() {
        config_->set_pin_restore_on_start(false);
        QCOMPARE(start(), 0);
        manager()->create_pin(striped(), QPoint(30, 40), config_);
        config_->set_pin_restore_on_start(true);
        session_->apply_setting();
        // The pin open already is kept as well.
        QVERIFY(settle());
        QCOMPARE(files().size(), 2);
        config_->set_pin_restore_on_start(false);
        session_->apply_setting();
        QTRY_VERIFY(!QFileInfo::exists(folder_));
        only_pin()->move(80, 80);
        QTest::qWait(SETTLED_MS);
        QVERIFY(!QFileInfo::exists(folder_));
    }

    void filesLeftFromWhenItWasOnGo() {
        QCOMPARE(start(), 0);
        manager()->create_pin(striped(), QPoint(30, 40), config_);
        QVERIFY(settle());
        kill();
        QFile note(QDir(folder_).filePath("notes.txt"));
        QVERIFY(note.open(QIODevice::WriteOnly));
        note.close();
        config_->set_pin_restore_on_start(false);
        QCOMPARE(start(), 0);
        QTRY_COMPARE(files(), QStringList{"notes.txt"});
        QCOMPARE(manager()->count(), 0);
    }

    void whatCannotBeOpenedIsLeftOutAndTheOthersOpen() {
        QCOMPARE(start(), 0);
        for (int i = 0; i < 3; ++i) manager()->create_pin(striped(QSize(100 + i, 80)), QPoint(30, 40), config_);
        QVERIFY(settle());
        kill();
        const QDir folder(folder_);
        const auto states = files("*.pin");
        // One state cut short, as by a full disk; one of a later version; leftovers without a state; and a file of the user's.
        QVERIFY(QFile::resize(folder.filePath(states[0]), QFileInfo(folder.filePath(states[0])).size() / 2));
        {
            QFile later(folder.filePath(states[1]));
            QVERIFY(later.open(QIODevice::ReadWrite));
            QVERIFY(later.seek(5));
            later.putChar(char(99));
        }
        const auto put = [&](const QString &name) {
            QFile file(folder.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write("x") == 1;
        };
        QVERIFY(put("20261223-101112131-00ff.png"));
        QVERIFY(put("holiday.png"));
        QCOMPARE(start(), 1);
        QCOMPARE(only_pin()->orig_size().height(), 80);
        const auto left = files();
        QVERIFY(!left.contains(states[0]));
        QVERIFY(left.contains(states[1]));
        QVERIFY(left.contains(states[2]));
        QVERIFY(left.contains("holiday.png"));
        QCOMPARE(left.size(), 5);
    }

    void aWriteThatFailsIsTriedAgainOnItsOwn() {
        // A file where the folder should be.
        QFile blocker(folder_);
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        QCOMPARE(start(), 0);
        manager()->create_pin(striped(), QPoint(30, 40), config_);
        QTest::qWait(SETTLED_MS);
        QVERIFY(QFileInfo(folder_).isFile());
        QVERIFY(QFile::remove(folder_));
        QTRY_COMPARE(files().size(), 2);
        kill();
        QCOMPARE(start(), 1);
    }

    void aFileHeldByAnotherProgramIsWrittenOnceItIsLetGo() {
        QCOMPARE(start(), 0);
        auto *pin = manager()->create_pin(striped(), QPoint(30, 40), config_);
        QVERIFY(settle());
#ifdef Q_OS_WIN
        const auto path = QDir::toNativeSeparators(QDir(folder_).filePath(files("*.pin").first())).toStdWString();
        // Readable for others, but not to be replaced.
        const HANDLE held = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        pin->move(75, 85);
        QTest::qWait(SETTLED_MS);
        QCOMPARE(stored()->placement.position, QPoint(30, 40));
        CloseHandle(held);
        QTRY_COMPARE(stored()->placement.position, QPoint(75, 85));
        // Nothing of the failed ones is left behind.
        QCOMPARE(files().size(), 2);
#else
        Q_UNUSED(pin);
#endif
    }

#ifdef Q_OS_WIN
    // As a virus scanner or a backup may hold it: others can read the file, not remove it.
    void aClosedPinWhoseFilesCannotBeRemovedStaysClosed_data() {
        QTest::addColumn<bool>("text");
        QTest::addColumn<QString>("held_files");
        QTest::addColumn<bool>("switched_off");
        QTest::newRow("state") << false << "*.pin" << false;
        QTest::newRow("picture") << false << "*.png" << false;
        QTest::newRow("both") << false << "*" << false;
        QTest::newRow("both, by switching off") << false << "*" << true;
        // It has no other file.
        QTest::newRow("text") << true << "*" << false;
        QTest::newRow("text, by switching off") << true << "*" << true;
    }
    void aClosedPinWhoseFilesCannotBeRemovedStaysClosed() {
        QFETCH(bool, text);
        QFETCH(QString, held_files);
        QFETCH(bool, switched_off);
        QCOMPARE(start(), 0);
        if (text) manager()->create_text_pin(std::make_unique<PinTextContent>("some words", QString(), false), QPoint(30, 40), config_);
        else manager()->create_pin(striped(), QPoint(30, 40), config_);
        QVERIFY(settle());
        const auto names = files(held_files);
        QList<HANDLE> held;
        const auto release = [&held] {
            for (const HANDLE handle : std::exchange(held, {})) CloseHandle(handle);
        };
        const auto released = qScopeGuard(release);
        for (const auto &name : names) {
            const auto path = QDir::toNativeSeparators(QDir(folder_).filePath(name)).toStdWString();
            held.append(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
            QVERIFY(held.last() != INVALID_HANDLE_VALUE);
        }
        if (switched_off) {
            config_->set_pin_restore_on_start(false);
            session_->apply_setting();
            QTest::qWait(SETTLED_MS);
            config_->set_pin_restore_on_start(true);
        }
        only_pin()->close_window();
        QTest::qWait(SETTLED_MS);
        for (const auto &name : names) QVERIFY(files().contains(name));
        // Not opened while the file is still held, nor once it is let go; then nothing is left.
        kill();
        QCOMPARE(start(), 0);
        kill();
        release();
        QCOMPARE(start(), 0);
        QTRY_COMPARE(files().size(), 0);
    }
#endif

    void aPictureCutShortIsLeftOutAndSoIsAHalfWrittenOne() {
        QCOMPARE(start(), 0);
        manager()->create_pin(striped(), QPoint(30, 40), config_);
        QVERIFY(settle());
        kill();
        const QDir folder(folder_);
        QFile half(folder.filePath("20261223-101112131-00ff.png.part"));
        QVERIFY(half.open(QIODevice::WriteOnly) && half.write("x") == 1);
        half.close();
        const auto picture = folder.filePath(files("*.png").first());
        QVERIFY(QFile::resize(picture, QFileInfo(picture).size() - 40));
        QCOMPARE(start(), 0);
        QTRY_COMPARE(files().size(), 0);
    }

    // As a long screenshot is: more than Qt decodes by default.
    void aVeryLargePictureComesBack() {
        const int limit = QImageReader::allocationLimit();
        const auto restore = qScopeGuard([limit] { QImageReader::setAllocationLimit(limit); });
        QImageReader::setAllocationLimit(1);
        QCOMPARE(start(), 0);
        manager()->create_pin(striped(QSize(700, 900)), QPoint(30, 40), config_);
        QVERIFY(settle());
        kill();
        QCOMPARE(start(), 1);
        QCOMPARE(only_pin()->orig_size(), QSize(700, 900));
    }

    void aPictureWithMorePixelsThanPointsKeepsItsSize() {
        QCOMPARE(start(), 0);
        auto image = striped(QSize(480, 320));
        image.setDevicePixelRatio(2);
        auto *pin = manager()->create_pin(image, QPoint(30, 40), config_);
        QCOMPARE(pin->size(), QSize(240, 160));
        draw(pin, new RectItem({40, 40, 90, 50}, QPen(Qt::red, 4)));
        const auto picture = plain_pixels(pin->get_current_image());
        QVERIFY(settle());
        kill();
        QCOMPARE(start(), 1);
        QCOMPARE(only_pin()->size(), QSize(240, 160));
        QCOMPARE(plain_pixels(only_pin()->get_current_image()), picture);
    }

    void endingWhileThePinsStillOpenLosesNone() {
        QCOMPARE(start(), 0);
        for (int i = 0; i < 6; ++i) manager()->create_pin(striped(QSize(300 + i, 200)), QPoint(30, 40), config_);
        QVERIFY(settle());
        kill();
        for (const int turns : {0, 1, 2, 4}) {
            session_ = std::make_unique<PinSession>(config_, folder_, QUICK);
            session_->start();
            for (int i = 0; i < turns; ++i) QTest::qWait(3);
            quit();
            QCOMPARE(files().size(), 12);
        }
        QCOMPARE(start(), 6);
        // Switched off half-way, nothing more opens and nothing stays.
        kill();
        session_ = std::make_unique<PinSession>(config_, folder_, QUICK);
        session_->start();
        QTRY_VERIFY(manager()->count() > 0 || !session_->restoring());
        config_->set_pin_restore_on_start(false);
        session_->apply_setting();
        const int opened = manager()->count();
        QTRY_VERIFY(!session_->restoring());
        QCOMPARE(manager()->count(), opened);
        QTRY_VERIFY(!QFileInfo::exists(folder_));
    }

    void aRestoredPinIsRecognizedOnlyOnceTheMouseComes() {
        QCOMPARE(start(), 0);
        manager()->create_pin(striped(), QPoint(30, 40), config_);
        QVERIFY(settle());
        kill();
        config_->set_ocr_enabled(true);
        std::atomic_int runs = 0;
        set_recognizer_for_test([&runs](const QImage &) {
            ++runs;
            return OcrResult();
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        QCOMPARE(start(), 1);
        QTest::qWait(600);
        QCOMPARE(runs.load(), 0);
        QEnterEvent enter(QPointF(5, 5), QPointF(35, 45), QPointF(35, 45));
        QCoreApplication::sendEvent(only_pin(), &enter);
        QTRY_COMPARE(runs.load(), 1);
        QCoreApplication::sendEvent(only_pin(), &enter);
        QTest::qWait(100);
        QCOMPARE(runs.load(), 1);
        QTRY_VERIFY(!only_pin()->ocr_manager()->is_running());
    }

#ifdef Q_OS_WIN
    // On real windows only: the focus stays where it was, and the pins stand as they stood.
    void restoredPinsLeaveTheFocusAndKeepTheirStackingOrder() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs real windows");
        QCOMPARE(start(), 0);
        for (int i = 0; i < 5; ++i) {
            // A larger picture takes longer to load, so the order they come in is not the order they stand in.
            manager()->create_pin(striped(i == 1 ? QSize(1800, 1000) : QSize(100 + i, 80)), QPoint(30 + 20 * i, 40), config_);
            QTest::qWait(5);
        }
        auto *raised = manager()->get_all_pins()[2];
        raised->raise();
        raised->activateWindow();
        QTRY_VERIFY(raised->isActiveWindow());
        QVERIFY(settle());
        const auto widths = [this] {
            QList<int> found;
            for (HWND hwnd = GetTopWindow(nullptr); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT))
                for (auto *pin : manager()->get_all_pins())
                    if (reinterpret_cast<HWND>(pin->winId()) == hwnd) found.append(pin->orig_size().width());
            return found;
        };
        const auto before = widths();
        QCOMPARE(before.first(), 102);
        kill();
        QWidget other;
        other.setGeometry(600, 600, 200, 100);
        other.show();
        other.activateWindow();
        QTRY_VERIFY(other.isActiveWindow());
        QCOMPARE(start(), 5);
        QTest::qWait(200);
        QCOMPARE(widths(), before);
        QVERIFY(other.isActiveWindow());
        for (auto *pin : manager()->get_all_pins()) QVERIFY(GetWindowLongPtrW(reinterpret_cast<HWND>(pin->winId()), GWL_EXSTYLE) & WS_EX_TOPMOST);
    }
#endif
};

QTEST_MAIN(PinSessionTests)
#include "test_pin_session.moc"
