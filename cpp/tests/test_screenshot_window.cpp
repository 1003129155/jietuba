#include "ui/fluent_lite/fluent_dialog.h"
#include "save_dialog_answerer.h"
#include "scripted_translation.h"
#include "pool_block.h"
#include "canvas/items/mosaic_item.h"
#include "tools/mosaic.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/background_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/scene.h"
#include "canvas/selection_model.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/view.h"
#include "capture/msaa_element_finder.h"
#include "app/quick_capture_controller.h"
#include "capture/window_finder.h"
#include "collage/collage_card.h"
#include "collage/collage_window.h"
#include "core/clipboard_utils.h"
#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include "core/last_capture_region.h"
#include "core/native.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include "pin/pin_canvas.h"
#include "pin/pin_window.h"
#include "pin/pin_manager.h"
#include "pin/pin_overlay_translation.h"
#include "settings/tool_settings.h"
#include "tools/controller.h"
#include "app/mask_overlay.h"
#include "canvas/magnifier.h"
#include "core/shortcut_manager.h"
#include "annotation/screen_annotation.h"
#include "annotation/annotation_view.h"
#include "gif/drawing_view.h"
#include "gif/overlay.h"
#include "gif/record_toolbar.h"
#include "gif/record_window.h"
#include "app/screenshot_window.h"
#include "app/selection_info/panel.h"
#include "app/selection_info/border_shadow.h"
#include "app/selection_info/rounded_corners.h"
#include "app/action.h"
#include "ui/color_picker_button.h"
#include "ui/color_picker_dialog.h"
#include "tools/toolbar.h"
#include "core/i18n.h"
#include "canvas/export.h"
#include "canvas/undo.h"
#include "tools/arrow_settings_panel.h"
#include "tools/mosaic_settings_panel.h"
#include "tools/number_settings_panel.h"
#include "tools/paint_settings_panel.h"
#include "tools/shape_settings_panel.h"
#include "tools/text_settings_panel.h"
#include "ui/toast.h"
#include "ui/toolbar_layout.h"
#include "ui/toolbar_layout_dialog.h"
#include "ui/segmented_toggle.h"
#include "translation/translation_panel.h"
#include "barcode/result_window.h"
#include "text_recognition/recognizer.h"
#include "text_recognition/result_window.h"
#include "canvas/overlay_translation_session.h"
#include "translation/setup_prompt.h"
#include "translation/translation_manager.h"
#include "upload/s3_target.h"
#include <QClipboard>
#include <QMimeData>
#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QGraphicsTextItem>
#include <QImageReader>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWindow>
#include <QtEndian>
#include <atomic>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include "mac_test_pasteboard.h"
#endif

using namespace jietuba;

namespace {
constexpr int W = 400;
constexpr int H = 300;

QPushButton *dialog_button(StandardDialog *dialog, const QString &text) {
    for (auto *button : dialog->button_box->buttons())
        if (button->text() == text) return qobject_cast<QPushButton *>(button);
    return nullptr;
}

QImage capture_image() {
    QImage image(W, H, QImage::Format_ARGB32);
    image.fill(Qt::blue);
    return image;
}

void send_mouse(ScreenshotWindow *window, QEvent::Type type, Qt::MouseButton button, const QPoint &pos, Qt::MouseButtons buttons,
                Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    // An action may have ended the session on the press.
    if (!window->view) return;
    auto *viewport = window->view->viewport();
    QMouseEvent event(type, QPointF(pos), QPointF(viewport->mapToGlobal(pos)), button, buttons, modifiers);
    QApplication::sendEvent(viewport, &event);
}

void click(ScreenshotWindow *window, const QPoint &pos) {
    send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, pos, Qt::LeftButton);
    send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, pos, Qt::NoButton);
    QApplication::processEvents();
}

void drag(ScreenshotWindow *window, const QPoint &start, const QPoint &end) {
    send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, start, Qt::LeftButton);
    send_mouse(window, QEvent::MouseMove, Qt::NoButton, (start + end) / 2, Qt::LeftButton);
    send_mouse(window, QEvent::MouseMove, Qt::NoButton, end, Qt::LeftButton);
    send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, end, Qt::NoButton);
    QApplication::processEvents();
}

#ifdef Q_OS_WIN
// The bitmap size on the system clipboard, read back through Win32: the offscreen
// platform's QClipboard is a separate in-process one.
QSize clipboard_bitmap_size() {
    QSize size;
    for (int attempt = 0; attempt < 20 && size.isEmpty(); ++attempt) {
        if (OpenClipboard(nullptr)) {
            if (HANDLE handle = GetClipboardData(CF_DIBV5)) {
                if (const auto *header = static_cast<const BITMAPV5HEADER *>(GlobalLock(handle))) {
                    size = QSize(header->bV5Width, std::abs(header->bV5Height));
                    GlobalUnlock(handle);
                }
            }
            CloseClipboard();
        }
        if (size.isEmpty()) QTest::qWait(25);
    }
    return size;
}

void clear_clipboard() {
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        CloseClipboard();
    }
}
#else
QSize clipboard_bitmap_size() {
    QSize size;
    for (int attempt = 0; attempt < 20 && size.isEmpty(); ++attempt) {
        size = mac_test::pasteboard_image_size();
        if (size.isEmpty()) QTest::qWait(25);
    }
    return size;
}

void clear_clipboard() { mac_test::clear_pasteboard(); }
#endif

void click(ScreenshotWindow *window, Qt::MouseButton button, const QPoint &pos = QPoint(30, 30)) {
    send_mouse(window, QEvent::MouseButtonPress, button, pos, button);
    send_mouse(window, QEvent::MouseButtonRelease, button, pos, Qt::NoButton);
}

// Answers the next modal file dialog: an empty path cancels it, otherwise the name is typed in.
// An unanswered dialog is cancelled after ten seconds, so a test never waits for a person.
// opened_in receives the folder the dialog started in.
void answer_file_dialog(const QString &path, const QString &filter = {}, QString *opened_in = nullptr) {
    auto *timer = new QTimer;
    auto started = std::make_shared<QElapsedTimer>();
    started->start();
    QObject::connect(timer, &QTimer::timeout, [timer, path, filter, started, opened_in] {
        auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        auto *name = dialog ? dialog->findChild<QLineEdit *>("fileNameEdit") : nullptr;
        const bool give_up = started->elapsed() > 10000;
        if ((!name || !dialog->isVisible()) && !give_up) return;
        timer->stop();
        timer->deleteLater();
        if (!dialog) return;
        if (opened_in) *opened_in = dialog->directory().absolutePath();
        if (path.isEmpty() || give_up) {
            dialog->reject();
            return;
        }
        if (!filter.isEmpty()) dialog->selectNameFilter(filter);
        dialog->setDirectory(QFileInfo(path).absolutePath());
        name->setText(QFileInfo(path).fileName());
        static_cast<QDialog *>(dialog)->accept();
    });
    timer->start(50);
}

// Runs action on the next modal dialog once it shows. One left open is declined after ten seconds,
// so a test never waits for a person.
void on_next_question(const std::function<void(QDialog *)> &action) {
    auto *timer = new QTimer;
    auto started = std::make_shared<QElapsedTimer>();
    started->start();
    QObject::connect(timer, &QTimer::timeout, [timer, action, started] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        const bool give_up = started->elapsed() > 10000;
        if ((!dialog || !dialog->isVisible()) && !give_up) return;
        timer->stop();
        timer->deleteLater();
        if (!dialog) return;
        if (give_up) dialog->reject();
        else action(dialog);
    });
    timer->start(10);
}

template <typename T>
T *visible_window() {
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *typed = qobject_cast<T *>(widget); typed && typed->isVisible()) return typed;
    return nullptr;
}
}

class ScreenshotWindowTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;
    QPointer<ScreenshotWindow> window_;

    // A new window per capture, as the application opens them; the ended one is deleted first.
    ScreenshotWindow *open(const QRectF &rect = QRectF(0, 0, W, H)) {
        if (window_) window_->cleanup_and_close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        window_ = new ScreenshotWindow(config_, capture_image(), rect);
        QApplication::processEvents();
        return window_;
    }

    // As open(), but no event has run since the window showed.
    ScreenshotWindow *open_unprocessed() {
        if (window_) window_->cleanup_and_close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        window_ = new ScreenshotWindow(config_, capture_image(), QRectF(0, 0, W, H));
        return window_;
    }

    // A confirmed 200x150 selection at (50, 40).
    ScreenshotWindow *open_with_selection() {
        auto *window = open();
        drag(window, QPoint(50, 40), QPoint(249, 189));
        return window;
    }

    QStringList saved_files() const { return QDir(dir_.filePath("captures")).entryList(QDir::Files); }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
    }

    void init() {
        settings_->clear();
        config_->set_screenshot_save_path(dir_.filePath("captures"));
        config_->set_screenshot_save_enabled(false);
        config_->set_app_setting("ocr_enabled", false);
        config_->set_smart_selection(false);
        config_->set_smart_selection_mode("off");
        reset_last_region_for_test();
        QDir(dir_.filePath("captures")).removeRecursively();
    }

    void cleanup() {
        if (window_ && window_->session_active()) window_->cleanup_and_close();
        PinManager::instance()->close_all();
        QApplication::processEvents();
    }

    void cleanupTestCase() {
        if (window_) window_->cleanup_and_close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!window_);
    }

    // ---- Session ----

    void aSessionStartsWithoutToolbarAndShowsItOnceSelected() {
        auto *window = open();
        QVERIFY(window->session_active());
        QVERIFY(window->isVisible());
        QVERIFY(window->view && window->scene);
        QCOMPARE(window->geometry(), QRect(0, 0, W, H));
        QVERIFY(!window->toolbar->isVisible());
        QVERIFY(!window->scene->selection_model->is_confirmed());
        // Pins made while it is open go below it.
        QVERIFY(PinManager::instance()->capture_open());

        drag(window, QPoint(50, 40), QPoint(249, 189));
        QVERIFY(window->scene->selection_model->is_confirmed());
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 40, 200, 150));
        QVERIFY(window->toolbar->isVisible());
        QVERIFY(window->info_panel->isVisible());
        // The toolbar sits below the selection, or above it when there is no room.
        const auto bar = window->toolbar->geometry();
        QVERIFY2(bar.top() >= 190 || bar.bottom() <= 40, qPrintable(QString("%1,%2 %3x%4").arg(bar.x()).arg(bar.y()).arg(bar.width()).arg(bar.height())));
    }

    // The pixel pressed and the pixel pointed at on release are both captured, whichever way the drag goes.
    void aDragSelectsThePressedAndThePointedPixel() {
        auto *window = open();
        drag(window, QPoint(249, 189), QPoint(50, 40));
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 40, 200, 150));
        window->cleanup_and_close();
        window = open();
        drag(window, QPoint(50, 189), QPoint(249, 40));
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 40, 200, 150));
    }

    // The command line's --capture=<action>: the selection runs it with no toolbar in between.
    void anActionAfterSelectionRunsInPlaceOfTheToolbar() {
        auto *window = open();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        window->set_action_after_selection("quick_save");
        drag(window, QPoint(50, 40), QPoint(249, 189));
        QVERIFY(!window->toolbar->isVisible());
        QTRY_COMPARE(ended.count(), 1);
        QCOMPARE(saved_files().size(), 1);
        QCOMPARE(QImage(QDir(dir_.filePath("captures")).filePath(saved_files().first())).size(), QSize(200, 150));
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<Toast *>(widget)) widget->close();
    }

    void editAfterSelectionKeepsTheToolbar() {
        auto *window = open();
        window->set_action_after_selection("edit");
        drag(window, QPoint(50, 40), QPoint(249, 189));
        QApplication::processEvents();
        QVERIFY(window->toolbar->isVisible());
        QVERIFY(window->session_active());
        QVERIFY(saved_files().isEmpty());
    }

    // The tray's recording entry: the selection opens the recording window over that region, with
    // no capture toolbar in between. A click that selects nothing keeps the capture open.
    void aRecordingCaptureOpensTheRecordingWindowOnceSelected() {
        config_->set_recording_format("mp4");
        auto *window = open();
        window->set_action_after_selection("record");
        click(window, Qt::LeftButton, QPoint(80, 80));
        QApplication::processEvents();
        QVERIFY(!window->scene->selection_model->is_confirmed());
        QVERIFY(window->session_active());
        QVERIFY(active_gif_window().isNull());

        drag(window, QPoint(50, 40), QPoint(249, 189));
        QVERIFY(!window->toolbar->isVisible());
        QTRY_VERIFY(!window->session_active());
        QPointer<GifRecordWindow> recording = active_gif_window();
        QVERIFY(recording);
        const auto cleanup_recording = qScopeGuard([&] {
            if (recording) recording->close_all();
        });
        auto *overlay = visible_window<CaptureOverlay>();
        QVERIFY(overlay);
        QCOMPARE(overlay->capture_rect(), QRect(50, 40, 200, 150));
        // The border is 3 whole pixels from the area's outermost one outward; the recorder starts a pixel in.
        const auto frame = overlay->grab().toImage();
        const QPoint origin = overlay->capture_rect().topLeft() - overlay->geometry().topLeft();
        const int right = origin.x() + 199, bottom = origin.y() + 149;
        const auto alpha = [&frame](int x, int y) { return qAlpha(frame.pixel(x, y)); };
        for (const int y : {origin.y() + 75, origin.y() - 2, bottom + 2}) {
            QCOMPARE(alpha(origin.x() - 3, y), 0);
            for (int x = origin.x() - 2; x <= origin.x(); ++x) QCOMPARE(alpha(x, y), 255);
            for (int x = right; x <= right + 2; ++x) QCOMPARE(alpha(x, y), 255);
            QCOMPARE(alpha(right + 3, y), 0);
        }
        for (const int x : {origin.x() + 100, origin.x() - 2, right + 2}) {
            QCOMPARE(alpha(x, origin.y() - 3), 0);
            for (int y = origin.y() - 2; y <= origin.y(); ++y) QCOMPARE(alpha(x, y), 255);
            for (int y = bottom; y <= bottom + 2; ++y) QCOMPARE(alpha(x, y), 255);
            QCOMPARE(alpha(x, bottom + 3), 0);
        }
        for (const QPoint &inside : {QPoint(origin.x() + 1, origin.y() + 75), QPoint(right - 1, origin.y() + 75), QPoint(origin.x() + 100, origin.y() + 1), QPoint(origin.x() + 100, bottom - 1)})
            QCOMPARE(alpha(inside.x(), inside.y()), 0);
        QVERIFY(visible_window<RecordToolbar>());
        recording->close_all();
        QTRY_VERIFY(!recording);
    }

    void escEndsTheSessionAndDeletesTheWindow() {
        auto *window = open_with_selection();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        QPointer<ScreenshotWindow> ended_window = window;
        QPointer<CanvasView> old_view = window->view;
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(ended.count(), 1);
        QVERIFY(!window->session_active());
        QVERIFY(!window->isVisible());
        QVERIFY(!window->scene && !window->view);
        QVERIFY(!PinManager::instance()->capture_open());
        // A second end before the deletion is harmless.
        window->cleanup_and_close();
        QCOMPARE(ended.count(), 1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!old_view);
        QVERIFY(!ended_window);

        // The next capture starts fresh on the current desktop.
        auto *again = open(QRectF(-200, 0, W, H));
        QVERIFY(again->session_active());
        QCOMPARE(again->geometry(), QRect(-200, 0, W, H));
        QVERIFY(!again->toolbar->isVisible());
        QVERIFY(!again->scene->selection_model->is_confirmed());
        QVERIFY(!again->toolbar->current_tool);
    }

    // A text box being typed in, from a click with the text tool inside the selection.
    QGraphicsTextItem *start_typing(ScreenshotWindow *window) {
        window->activateWindow();
        if (!QTest::qWaitForWindowActive(window)) return nullptr;
        window->toolbar->select_tool("text");
        click(window, QPoint(100, 100));
        if (!window->is_text_editing() || QApplication::focusWidget() != window->view) return nullptr;
        return window->view->get_active_text_item();
    }

    // Esc while typing leaves the text and keeps it; the next Esc ends the capture.
    void escLeavesTheTextBeforeEndingTheCapture() {
        auto *window = open_with_selection();
        auto *text = start_typing(window);
        QVERIFY(text);
        QTest::keyClicks(window->view, "hi");
        QCOMPARE(text->toPlainText(), QString("hi"));
        const QRect on_screen = window->active_text_screen_rect();
        QVERIFY(!on_screen.isEmpty());
        QVERIFY(on_screen.contains(window->view->viewport()->mapToGlobal(QPoint(102, 102))));
        QTest::keyClick(window->view, Qt::Key_Escape);
        QVERIFY(window->session_active());
        QVERIFY(!window->is_text_editing());
        QVERIFY(window->active_text_screen_rect().isEmpty());
        QCOMPARE(text->toPlainText(), QString("hi"));
        QTest::keyClick(window->view, Qt::Key_Escape);
        QVERIFY(!window->session_active());
    }

    // The toolbar's undo while typing takes back the text typed, not the annotation made before it, and redo
    // brings the text back.
    void undoOnTheToolbarWhileTypingTakesBackTheText() {
        auto *window = open_with_selection();
        auto *rect = new RectItem(QRectF(150, 60, 40, 30), QPen(Qt::blue, 4));
        window->scene->addItem(rect);
        window->scene->undo_stack->push(new AddItemCommand(window->scene, ItemReference(rect)));
        auto *text = start_typing(window);
        QVERIFY(text);
        QTest::keyClicks(window->view, "hi");
        window->toolbar->undo_btn->click();
        QVERIFY(!window->is_text_editing());
        QVERIFY(rect->scene());
        QVERIFY(!text->scene());
        window->toolbar->redo_btn->click();
        QVERIFY(text->scene());
        QCOMPARE(text->toPlainText(), QString("hi"));
    }

    // A window shown over the capture, such as the clipboard history, keeps its keys.
    void keysOfAWindowOverTheCaptureStayThere() {
        auto *window = open_with_selection();
        QWidget picker;
        picker.resize(100, 100);
        picker.show();
        QTest::keyClick(&picker, Qt::Key_Escape);
        QVERIFY(window->session_active());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!window->session_active());
    }

    // Another window taking the focus while typing, as when picking from the clipboard history, does
    // not end the text: the new empty box stays, and typing goes on once the capture is active again.
    void typingSurvivesAnotherWindowTakingTheFocus() {
        auto *window = open_with_selection();
        QPointer<QGraphicsTextItem> text = start_typing(window);
        QVERIFY(text);
        QWidget picker;
        picker.resize(100, 100);
        picker.show();
        picker.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&picker));
        QVERIFY(!window->is_text_editing());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(text && text->scene());
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTRY_VERIFY(window->is_text_editing());
        QCOMPARE(window->view->get_active_text_item(), text.data());
        QTest::keyClicks(window->view, "ok");
        QCOMPARE(text->toPlainText(), QString("ok"));
    }

    // The retry of the first activation, due 50 ms after showing, takes neither the focus from the
    // text nor the activation from a window of ours opened over the capture.
    void theLateActivationRetryLeavesTypingAndOtherWindowsAlone() {
        auto *window = open_with_selection();
        QPointer<QGraphicsTextItem> text = start_typing(window);
        QVERIFY(text);
        QTest::qWait(100);
        QVERIFY(window->is_text_editing());
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(window->view));
        window = open_with_selection();
        QWidget picker;
        picker.resize(100, 100);
        picker.show();
        picker.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&picker));
        QTest::qWait(100);
        QVERIFY(picker.isActiveWindow());
    }

    // Pasted text takes the box's own font and colour, not the formatting it was copied with.
    void pastedTextTakesTheFormattingOfTheBox() {
        auto *window = open_with_selection();
        auto *text = start_typing(window);
        QVERIFY(text);
        // The offscreen platform's clipboard is in-process, so this leaves the system clipboard alone.
        auto *mime = new QMimeData;
        mime->setHtml("<span style=\"color:#ff0000; font-size:40pt\">pasted</span>");
        mime->setText("pasted");
        QGuiApplication::clipboard()->setMimeData(mime);
        QTest::keyClick(window->view, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(text->toPlainText(), QString("pasted"));
        QVERIFY(!text->toHtml().contains("ff0000"));
        QVERIFY(!text->toHtml().contains("40pt"));
        QGuiApplication::clipboard()->clear();
    }

    void theCancelButtonAndWindowCloseEndTheSession() {
        auto *window = open_with_selection();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        window->toolbar->cancel_btn->click();
        QCOMPARE(ended.count(), 1);
        window = open();
        QSignalSpy closed(window, &ScreenshotWindow::session_ended);
        window->close();
        QCOMPARE(closed.count(), 1);
        QVERIFY(!window->session_active());
    }

    // ---- Mouse actions ----

    void aRightClickClosesByDefault() {
        auto *window = open_with_selection();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        send_mouse(window, QEvent::MouseButtonPress, Qt::RightButton, QPoint(30, 30), Qt::RightButton);
        QCOMPARE(ended.count(), 1);
    }

    void anUnboundRightClickNeverReachesSelectionOrDrawing() {
        config_->set_app_setting("mouse_capture_close", "");
        auto *window = open();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease, QEvent::MouseButtonDblClick})
            send_mouse(window, type, Qt::RightButton, QPoint(30, 30), type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::RightButton);
        QVERIFY(!window->view->selection_drag->active);
        QCOMPARE(ended.count(), 0);
        // A right click in the middle of a left drag does not end the drag.
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(30, 30), Qt::LeftButton);
        QVERIFY(window->view->selection_drag->active);
        send_mouse(window, QEvent::MouseButtonPress, Qt::RightButton, QPoint(30, 30), Qt::LeftButton | Qt::RightButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::RightButton, QPoint(30, 30), Qt::LeftButton);
        QVERIFY(window->view->selection_drag->active);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(30, 30), Qt::NoButton);
        QVERIFY(!window->view->selection_drag->active);
        // The capture view never shows a context menu.
        QContextMenuEvent menu(QContextMenuEvent::Mouse, QPoint(30, 30), QPoint(30, 30));
        menu.ignore();
        QApplication::sendEvent(window->view->viewport(), &menu);
        QVERIFY(menu.isAccepted());
    }

    void aReboundRightClickQuickSavesTheSelection() {
        config_->set_app_setting("mouse_capture_close", "middle");
        config_->set_app_setting("mouse_capture_quick_save", "right");
        auto *window = open();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        // Without a selection the action does nothing.
        click(window, Qt::RightButton);
        QCOMPARE(ended.count(), 0);
        QVERIFY(saved_files().isEmpty());
        drag(window, QPoint(50, 40), QPoint(249, 189));
        click(window, Qt::RightButton, QPoint(100, 100));
        QCOMPARE(ended.count(), 1);
        QCOMPARE(saved_files().size(), 1);
        QCOMPARE(QImage(QDir(dir_.filePath("captures")).filePath(saved_files().first())).size(), QSize(200, 150));
        // The saved region is remembered for the next capture.
        QCOMPARE(get_last_region(), std::optional<QRect>(QRect(50, 40, 200, 150)));
    }

    void doubleClickRunsItsBindingInsideTheSelection() {
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        auto *window = open_with_selection();
        QVERIFY(window->view->confirm_on_double_click);
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        // Outside the selection a double click does nothing.
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(10, 10), Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(10, 10), Qt::NoButton);
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, QPoint(10, 10), Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(10, 10), Qt::NoButton);
        QCOMPARE(ended.count(), 0);
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(120, 100), Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(120, 100), Qt::NoButton);
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, QPoint(120, 100), Qt::LeftButton);
        QCOMPARE(ended.count(), 1);
        QCOMPARE(saved_files().size(), 1);
    }

    void aDoubleClickCanConfirmSmartSelectionAndRunItsBinding() {
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        auto *window = open();
        window->view->smart_selection_enabled = window->view->smart_selection_drills_to_elements = true;
        window->view->window_finder = std::make_unique<WindowFinder>();
        window->view->window_finder->windows = {{100, {0, 0, W, H}, "fixture"}};
        window->view->use_element_finder(std::make_unique<MSAAElementFinder>(window->view, [](quintptr, int, int, bool) {
            return std::vector<MSAAElementSnapshot>{{{50, 40, 250, 190}, 0}};
        }));
        const QPoint point(120, 100);
        QTRY_COMPARE(window->view->get_smart_selection_rect(point), QRectF(50, 40, 200, 150));
        click(window, point);
        QVERIFY(window->scene->selection_model->is_confirmed());
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 40, 200, 150));
        QVERIFY(saved_files().isEmpty());
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, point, Qt::LeftButton);
        QCOMPARE(saved_files().size(), 1);
        QCOMPARE(QImage(QDir(dir_.filePath("captures")).filePath(saved_files().first())).size(), QSize(200, 150));
    }

    void aSelectionDragDoesNotArmDoubleClick() {
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        auto *window = open();
        window->view->smart_selection_enabled = true;
        const QPoint start(50, 40);
        drag(window, start, QPoint(249, 189));
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, start, Qt::LeftButton);
        QVERIFY(window->session_active());
        QVERIFY(saved_files().isEmpty());
    }

    // --capture=translate laying the translation over the capture: double-clicking a smart selection
    // translates it, the second click does not run the double-click binding and end the capture.
    void aDoubleClickThatRunsAnActionAfterSelectionDoesNotAlsoRunItsBinding() {
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        config_->set_screenshot_translate_mode("overlay");
        set_recognizer_for_test([](const QImage &) {
            OcrResult result;
            result.data = {OcrLine{{QPointF(20, 20), QPointF(170, 20), QPointF(170, 44), QPointF(20, 44)}, "Settings"}};
            return result;
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        auto *window = open();
        window->action_handler->overlay_translation()->make_service = [] {
            return scripted_service([](const QString &text) { return translated_as(QString::fromUtf8("译") + text); });
        };
        window->set_action_after_selection("translate");
        window->view->smart_selection_enabled = window->view->smart_selection_drills_to_elements = true;
        window->view->window_finder = std::make_unique<WindowFinder>();
        window->view->window_finder->windows = {{100, {0, 0, W, H}, "fixture"}};
        window->view->use_element_finder(std::make_unique<MSAAElementFinder>(window->view, [](quintptr, int, int, bool) {
            return std::vector<MSAAElementSnapshot>{{{50, 40, 250, 190}, 0}};
        }));
        const QPoint point(120, 100);
        QTRY_COMPARE(window->view->get_smart_selection_rect(point), QRectF(50, 40, 200, 150));
        click(window, point);
        auto *session = window->action_handler->overlay_translation();
        QTRY_VERIFY(session->shown());
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, point, Qt::LeftButton);
        QTRY_VERIFY(!session->busy());
        QVERIFY(window->session_active());
        QVERIFY(session->shown());
        QVERIFY(saved_files().isEmpty());
    }

    void aDoubleClickOnANumbersLabelSelectsItsText() {
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        auto *window = open_with_selection();
        window->toolbar->number_btn->click();
        click(window, Qt::LeftButton, QPoint(120, 100));
        NumberItem *number = nullptr;
        for (auto *item : window->scene->items())
            if ((number = dynamic_cast<NumberItem *>(item))) break;
        QVERIFY(number);
        window->view->smart_edit_controller->select_item(number);
        number->set_label("note");
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        const QPoint at = window->view->mapFromScene(number->label()->sceneBoundingRect().center());
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, at, Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, at, Qt::NoButton);
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, at, Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, at, Qt::NoButton);
        QCOMPARE(ended.count(), 0);
        QVERIFY(number->label()->is_editing());
        QCOMPARE(number->label()->textCursor().selectedText(), QString("note"));
    }

    void withoutADoubleClickBindingTheViewDoesNotWaitForOne() {
        config_->set_app_setting("mouse_capture_copy", "");
        QVERIFY(!open()->view->confirm_on_double_click);
    }

    void theMiddleButtonRunsItsCaptureAction() {
        config_->set_app_setting("mouse_capture_quick_save", "middle");
        auto *window = open_with_selection();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        click(window, Qt::MiddleButton, QPoint(120, 100));
        QCOMPARE(ended.count(), 1);
        QCOMPARE(saved_files().size(), 1);
    }

    // Windows paints the thread's current cursor when the window appears; left alone it is the last
    // cursor of the capture before (a tool's, on Esc), flashed for a frame.
    void theWindowShowsWithTheCaptureCursorNotTheLastOne() {
#ifndef Q_OS_WIN
        QSKIP("checks the Win32 cursor");
#else
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        auto *window = open_unprocessed();
        QCOMPARE(GetCursor(), LoadCursorW(nullptr, IDC_CROSS));
        // Before the first mouse event the window's own cursor is what Qt answers a cursor request with; it
        // is the arrow unless set, which would show for a frame between two crosses.
        QCOMPARE(window->windowHandle()->cursor().shape(), Qt::CrossCursor);
#endif
    }

    void theFullscreenCrosshairShowsWithNoSystemCursor() {
#ifndef Q_OS_WIN
        QSKIP("checks the Win32 cursor");
#else
        config_->set_app_setting("capture_fullscreen_crosshair", true);
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        auto *window = open_unprocessed();
        QVERIFY(!GetCursor());
        QCOMPARE(window->windowHandle()->cursor().shape(), Qt::BlankCursor);
#endif
    }

    void fullscreenCrosshairIsRebuiltPerSession() {
        config_->set_app_setting("capture_fullscreen_crosshair", true);
        auto *window = open();
        auto *viewport = window->view->viewport();
        window->view->setCursor(Qt::CrossCursor);
        const QPoint pos(140, 100);
        QMouseEvent move(QEvent::MouseMove, QPointF(pos), QPointF(viewport->mapToGlobal(pos)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
        // The native cross is hidden; the mask draws the full-screen one.
        QCOMPARE(viewport->cursor().shape(), Qt::BlankCursor);
        window->cleanup_and_close();
        config_->set_app_setting("capture_fullscreen_crosshair", false);
        window = open();
        window->view->setCursor(Qt::CrossCursor);
        QCOMPARE(window->view->viewport()->cursor().shape(), Qt::CrossCursor);
    }

    // The full-screen crosshair is for selecting; once confirmed, drawing tools keep the system cross cursor.
    void fullscreenCrosshairOnlyWhileSelecting() {
        config_->set_app_setting("capture_fullscreen_crosshair", true);
        auto *window = open();
        auto *viewport = window->view->viewport();
        window->view->setCursor(Qt::CrossCursor);
        const QPoint pos(140, 100);
        const auto move = [viewport, pos] {
            QMouseEvent event(QEvent::MouseMove, QPointF(pos), QPointF(viewport->mapToGlobal(pos)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &event);
        };
        move();
        QCOMPARE(viewport->cursor().shape(), Qt::BlankCursor);
        QRectF rect(20, 10, 100, 80);
        window->scene->selection_model->activate();
        window->scene->selection_model->set_rect(rect);
        window->scene->confirm_selection();
        QCOMPARE(viewport->cursor().shape(), Qt::CrossCursor);
        QVERIFY(!window->mask_overlay->crosshair_position());
        window->view->setCursor(Qt::CrossCursor);
        move();
        QCOMPARE(viewport->cursor().shape(), Qt::CrossCursor);
        QVERIFY(!window->mask_overlay->crosshair_position());
    }

    // ---- Keys and the toolbar ----

    void toolKeysAndButtonsSwitchTools() {
        auto *window = open_with_selection();
        // Tool keys only work once the selection is confirmed.
        QTest::keyClick(window, Qt::Key_P);
        QCOMPARE(window->scene->tool_controller->current_tool_id(), QString("pen"));
        QCOMPARE(window->toolbar->current_tool, std::optional<QString>("pen"));
        QVERIFY(window->toolbar->pen_btn->isChecked());
        window->toolbar->rect_btn->click();
        QCOMPARE(window->scene->tool_controller->current_tool_id(), QString("rect"));
        QVERIFY(!window->toolbar->pen_btn->isChecked());
        // A second click on the same tool leaves it.
        window->toolbar->rect_btn->click();
        QCOMPARE(window->scene->tool_controller->current_tool_id(), QString("cursor"));
    }

    void theArrowsNudgeThePointer() {
        auto *window = open_with_selection();
        const auto restore = qScopeGuard([at = QCursor::pos()] { QCursor::setPos(at); });
        QCursor::setPos(100, 100);
        // The arrows come with the keypad mark on macOS.
        QTest::keyClick(window, Qt::Key_Right, Qt::KeypadModifier);
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(QCursor::pos(), QPoint(101, 101));
    }

    // ---- A polyline being placed ----

    int polylines(ScreenshotWindow *window) {
        int count = 0;
        for (auto *item : window->scene->items()) count += dynamic_cast<PolylineItem *>(item) != nullptr;
        return count;
    }

    PolylineItem *only_polyline(ScreenshotWindow *window) {
        for (auto *item : window->scene->items())
            if (auto *line = dynamic_cast<PolylineItem *>(item)) return line;
        return nullptr;
    }

    ScreenshotWindow *open_for_polylines() {
        config_->update_settings("arrow", {{"draw_mode", "polyline"}});
        auto *window = open_with_selection();
        window->toolbar->select_tool("arrow");
        return window;
    }

    void escAndEnterEndAPolylineBeforeTheyReachTheCapture() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto *window = open_for_polylines();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        click(window, QPoint(80, 60));
        click(window, QPoint(160, 60));
        click(window, QPoint(160, 120));
        QVERIFY(window->scene->tool_controller->is_placing());
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(ended.count(), 0);
        QVERIFY(window->session_active());
        QVERIFY(!window->scene->tool_controller->is_placing());
        QCOMPARE(polylines(window), 1);
        QCOMPARE(only_polyline(window)->points(), QList<QPointF>({QPointF(80, 60), QPointF(160, 60), QPointF(160, 120)}));

        // Enter ends the next line instead of confirming the capture.
        click(window, QPoint(90, 140));
        click(window, QPoint(200, 150));
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(ended.count(), 0);
        QCOMPARE(polylines(window), 2);
        // With nothing to end, Esc closes as usual.
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(ended.count(), 1);
    }

    // Esc during an Alt copy drops the copy; the capture stays open until the next Esc.
    void escDuringAnAltCopyDropsTheCopyOnly() {
        auto *window = open_with_selection();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        window->toolbar->select_tool("rect");
        drag(window, QPoint(80, 60), QPoint(180, 140));
        const auto rects = [&] {
            int count = 0;
            for (auto *item : window->scene->items())
                if (dynamic_cast<RectItem *>(item)) ++count;
            return count;
        };
        QCOMPARE(rects(), 1);
        const int steps = window->scene->undo_stack->count();
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(80, 100), Qt::LeftButton, Qt::AltModifier);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(100, 110), Qt::LeftButton, Qt::AltModifier);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(120, 120), Qt::LeftButton, Qt::AltModifier);
        QCOMPARE(rects(), 2);
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(ended.count(), 0);
        QVERIFY(window->session_active());
        QCOMPARE(rects(), 1);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(120, 120), Qt::NoButton);
        QCOMPARE(rects(), 1);
        QCOMPARE(window->scene->undo_stack->count(), steps);
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(ended.count(), 1);
    }

    void ctrlZWhilePlacingDropsNodesAndNeverUndoesTheEarlierDrawing() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto *window = open_for_polylines();
        click(window, QPoint(80, 60));
        click(window, QPoint(160, 60));
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(polylines(window), 1);
        const int index = window->scene->undo_stack->index();
        click(window, QPoint(90, 140));
        click(window, QPoint(200, 150));
        click(window, QPoint(220, 100));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(window->scene->tool_controller->is_placing());
        QCOMPARE(polylines(window), 2);
        QCOMPARE(window->scene->undo_stack->index(), index);
        // The last node goes with the whole line, which was never an undo step.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!window->scene->tool_controller->is_placing());
        QCOMPARE(polylines(window), 1);
        QCOMPARE(window->scene->undo_stack->index(), index);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(polylines(window), 0);
    }

    void aDoubleClickWhilePlacingEndsTheLineAndDoesNotConfirmTheCapture() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        auto *window = open_for_polylines();
        QVERIFY(window->view->confirm_on_double_click);
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        click(window, QPoint(80, 60));
        click(window, QPoint(160, 60));
        const QPoint last(160, 120);
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, last, Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, last, Qt::NoButton);
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, last, Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, last, Qt::NoButton);
        QCOMPARE(ended.count(), 0);
        QVERIFY(window->session_active());
        QVERIFY(!window->scene->tool_controller->is_placing());
        QCOMPARE(polylines(window), 1);
        QCOMPARE(only_polyline(window)->points(), QList<QPointF>({QPointF(80, 60), QPointF(160, 60), QPointF(160, 120)}));
        QVERIFY(saved_files().isEmpty());
    }

    void aDoubleClickThatOnlyStartedALineStillRunsTheCaptureAction() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        auto *window = open_for_polylines();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        const QPoint at(120, 90);
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, at, Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, at, Qt::NoButton);
        QVERIFY(window->scene->tool_controller->is_placing());
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, at, Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, at, Qt::NoButton);
        QCOMPARE(ended.count(), 1);
        QCOMPARE(saved_files().size(), 1);
    }

    void theUndoKeyFollowsItsBindingWhilePlacing() {
        const auto restore = qScopeGuard([this] {
            config_->reset_tool("arrow");
            config_->set_app_setting("inapp_undo", "ctrl+z");
        });
        config_->set_app_setting("inapp_undo", "ctrl+u");
        auto *window = open_for_polylines();
        click(window, QPoint(80, 60));
        click(window, QPoint(160, 60));
        click(window, QPoint(160, 120));
        QTest::keyClick(window, Qt::Key_U, Qt::ControlModifier);
        QVERIFY(window->scene->tool_controller->is_placing());
        // Ctrl+Z is no longer undo: like any other key it ends the line and keeps it.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!window->scene->tool_controller->is_placing());
        QCOMPARE(only_polyline(window)->points(), QList<QPointF>({QPointF(80, 60), QPointF(160, 60)}));
    }

    void aRightClickWhilePlacingEndsTheLineInsteadOfRunningTheCaptureAction() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        auto *window = open_for_polylines();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        click(window, QPoint(80, 60));
        click(window, QPoint(160, 60));
        // Right click closes the capture by default; here it ends the line first.
        click(window, Qt::RightButton, QPoint(180, 150));
        QCOMPARE(ended.count(), 0);
        QVERIFY(window->session_active());
        QCOMPARE(polylines(window), 1);
        QCOMPARE(only_polyline(window)->points(), QList<QPointF>({QPointF(80, 60), QPointF(160, 60)}));
        click(window, Qt::RightButton, QPoint(180, 150));
        QCOMPARE(ended.count(), 1);
    }

    // One session: a polyline takes only its own clicks and keys, and the capture's bindings work again once it is done.
    void aPolylineConsumesOnlyItsOwnClicksAndShortcuts() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        auto *window = open_for_polylines();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        const int base = window->scene->undo_stack->count();
        // Esc ends the line, keeps what was placed and leaves the capture open.
        click(window, QPoint(80, 60));
        click(window, QPoint(160, 60));
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(ended.count(), 0);
        QVERIFY(!window->scene->tool_controller->is_placing());
        QCOMPARE(only_polyline(window)->points(), QList<QPointF>({QPointF(80, 60), QPointF(160, 60)}));
        QCOMPARE(window->scene->undo_stack->count(), base + 1);
        // Ctrl+Z takes back a node of the line being placed and no step of the canvas.
        const QPoint start(80, 100), turn(180, 100), end(180, 160);
        click(window, start);
        click(window, turn);
        click(window, end);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(window->scene->tool_controller->is_placing());
        QCOMPARE(window->scene->undo_stack->count(), base + 1);
        // A double click ends the line instead of running the capture's double click action.
        click(window, end);
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, end, Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, end, Qt::NoButton);
        QCOMPARE(ended.count(), 0);
        QVERIFY(!window->scene->tool_controller->is_placing());
        QCOMPARE(polylines(window), 2);
        QCOMPARE(window->scene->undo_stack->count(), base + 2);
        auto *line = dynamic_cast<PolylineItem *>(window->view->selected_drawing_item());
        QVERIFY(line);
        QCOMPARE(line->points(), QList<QPointF>({QPointF(start), QPointF(turn), QPointF(end)}));
        // A right click ends a line too; with none placed it is the capture's again.
        click(window, QPoint(70, 175));
        click(window, QPoint(130, 175));
        click(window, Qt::RightButton, QPoint(140, 150));
        QCOMPARE(ended.count(), 0);
        QCOMPARE(polylines(window), 3);
        QCOMPARE(window->scene->undo_stack->count(), base + 3);
        click(window, Qt::RightButton, QPoint(140, 150));
        QCOMPARE(ended.count(), 1);
    }

    // The arrow tool in its default mode draws no line by a click, so a double click after it is the capture's.
    void aDoubleClickAfterASingleArrowClickStillRunsTheCaptureAction() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        config_->update_settings("arrow", {{"draw_mode", "single"}});
        config_->set_app_setting("mouse_capture_copy", "");
        config_->set_app_setting("mouse_capture_quick_save", "doubleleft");
        auto *window = open_with_selection();
        window->toolbar->arrow_btn->click();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        const QPoint at(120, 100);
        click(window, at);
        QVERIFY(!window->scene->tool_controller->is_placing());
        send_mouse(window, QEvent::MouseButtonDblClick, Qt::LeftButton, at, Qt::LeftButton);
        QCOMPARE(ended.count(), 1);
        QCOMPARE(saved_files().size(), 1);
    }

    void drawingUndoRedoAndDeleteThroughKeysAndButtons() {
        auto *window = open_with_selection();
        window->toolbar->select_tool("rect");
        drag(window, QPoint(80, 60), QPoint(180, 140));
        const auto rects = [&] {
            int count = 0;
            for (auto *item : window->scene->items())
                if (dynamic_cast<RectItem *>(item)) ++count;
            return count;
        };
        QCOMPARE(rects(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(rects(), 0);
        QTest::keyClick(window, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(rects(), 1);
        window->toolbar->undo_btn->click();
        QCOMPARE(rects(), 0);
        window->toolbar->redo_btn->click();
        QCOMPARE(rects(), 1);
        // Clicking the rect's outline with its tool selects it; Delete removes it.
        click(window, Qt::LeftButton, QPoint(80, 100));
        QVERIFY(window->view->smart_edit_controller->selected_item());
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(rects(), 0);
        QVERIFY(window->scene->undo_stack->canUndo());
    }

    void toolbarStyleChangesReachTheTools() {
        auto *window = open_with_selection();
        window->toolbar->select_tool("pen");
        auto &ctx = window->scene->tool_controller->ctx;
        emit window->toolbar->color_changed(QColor("#00ff00"));
        QCOMPARE(ctx.color, QColor("#00ff00"));
        emit window->toolbar->stroke_width_changed(9);
        QCOMPARE(ctx.stroke_width, 9.0);
        emit window->toolbar->opacity_changed(128);
        QVERIFY(std::abs(ctx.opacity - 128 / 255.0) < 0.01);
        drag(window, QPoint(80, 60), QPoint(180, 140));
        StrokeItem *stroke = nullptr;
        for (auto *item : window->scene->items())
            if (auto *found = dynamic_cast<StrokeItem *>(item)) stroke = found;
        QVERIFY(stroke);
        QCOMPARE(*stroke->get_stroke_width(), 9.0);
        // A selected item follows the toolbar too.
        window->view->smart_edit_controller->select_item(stroke);
        emit window->toolbar->stroke_width_changed(4);
        QCOMPARE(*stroke->get_stroke_width(), 4.0);
        emit window->toolbar->line_style_changed("dashed");
        QVERIFY(stroke->pen().style() != Qt::SolidLine);
    }

    void theWatermarkButtonAddsOneWatermark() {
        config_->set_screenshot_watermark_text("ACME");
        auto *window = open_with_selection();
        emit window->toolbar->watermark_requested();
        auto *item = WatermarkItem::find(window->scene);
        QVERIFY(item);
        QCOMPARE(item->text(), QString("ACME"));
        QCOMPARE(item->rect(), QRectF(50, 40, 200, 150));
        emit window->toolbar->watermark_requested();
        int count = 0;
        for (auto *i : window->scene->items()) count += dynamic_cast<WatermarkItem *>(i) != nullptr;
        QCOMPARE(count, 1);
        emit window->toolbar->watermark_style_changed("font_size", 40);
        QCOMPARE(item->style().font_size, 40);
        // Ending the capture remembers that it had a watermark.
        config_->set_app_setting("screenshot_watermark_auto", true);
        window->cleanup_and_close();
        QVERIFY(config_->get_screenshot_watermark_last_on());
        // The next capture gets it automatically once a region is selected, outside undo.
        window = open_with_selection();
        QVERIFY(WatermarkItem::find(window->scene));
        QVERIFY(!window->scene->undo_stack->canUndo());
    }

    void restoreLastRegionPresetsTheSelection() {
        set_last_region(QRect(60, 50, 120, 80));
        auto *window = open();
        QTest::keyClick(window, Qt::Key_L);
        QVERIFY(window->scene->selection_model->is_confirmed());
        QCOMPARE(window->scene->selection_model->rect(), QRectF(60, 50, 120, 80));
        QVERIFY(window->toolbar->isVisible());
        // A region off this desktop is not restored.
        window->cleanup_and_close();
        set_last_region(QRect(5000, 50, 120, 80));
        window = open();
        QTest::keyClick(window, Qt::Key_L);
        QVERIFY(!window->scene->selection_model->is_confirmed());
    }

    void draggingTheSelectionHidesTheToolbarUntilRelease() {
        auto *window = open_with_selection();
        QVERIFY(window->toolbar->isVisible());
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(250, 190), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(300, 230), Qt::LeftButton);
        QVERIFY(!window->toolbar->isVisible());
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(300, 230), Qt::NoButton);
        QVERIFY(window->toolbar->isVisible());
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 40, 250, 190));
    }

    // ---- Copying and pinning, which write the system clipboard ----

    void enterCopiesTheSelectionAndEndsTheSession() {
        auto *window = open_with_selection();
        window->toolbar->select_tool("rect");
        drag(window, QPoint(80, 60), QPoint(180, 140));
        clear_clipboard();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(ended.count(), 1);
        QVERIFY(wait_for_clipboard_writes(10.0));
        QCOMPARE(clipboard_bitmap_size(), QSize(200, 150));
        // Auto save is off: nothing on disk.
        QVERIFY(saved_files().isEmpty());
    }

    void autoSaveWritesTheCopyToDiskToo() {
        config_->set_screenshot_save_enabled(true);
        auto *window = open_with_selection();
        clear_clipboard();
        window->toolbar->copy_btn->click();
        QVERIFY(!window->session_active());
        QVERIFY(wait_for_clipboard_writes(10.0));
        QCOMPARE(clipboard_bitmap_size(), QSize(200, 150));
        QTRY_COMPARE_WITH_TIMEOUT(saved_files().size(), 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QImage(QDir(dir_.filePath("captures")).filePath(saved_files().first())).size(), QSize(200, 150), 10000);
    }

    void pinningTheSelectionCarriesItsAnnotations() {
        auto *window = open_with_selection();
        window->toolbar->select_tool("rect");
        drag(window, QPoint(80, 60), QPoint(180, 140));
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        QSignalSpy created(PinManager::instance(), &PinManager::pin_created);
        clear_clipboard();
        window->toolbar->pin_btn->click();
        QCOMPARE(ended.count(), 1);
        QCOMPARE(created.count(), 1);
        const auto pins = PinManager::instance()->get_all_pins();
        QCOMPARE(pins.size(), 1);
        auto *pin = pins.first();
        // The keyboard focus goes from the closing capture to the pin.
        QVERIFY(QTest::qWaitForWindowActive(pin));
        QCOMPARE(pin->geometry(), QRect(50, 40, 200, 150));
        // The background is the plain capture; the rectangle comes along as vector data.
        QCOMPARE(pin->orig_size(), QSize(200, 150));
        QCOMPARE(pin->base_pixmap().toImage().pixelColor(30, 20), QColor(Qt::blue));
        int rects = 0;
        for (auto *item : pin->canvas->scene->items()) rects += dynamic_cast<RectItem *>(item) != nullptr;
        QCOMPARE(rects, 1);
        QVERIFY(wait_for_clipboard_writes(10.0));
        QCOMPARE(clipboard_bitmap_size(), QSize(200, 150));
        QCOMPARE(get_last_region(), std::optional<QRect>(QRect(50, 40, 200, 150)));
    }

    // An engine not set up is said before anything is recognized. Cancel leaves the capture as it was; Open
    // Settings ends it, since the settings window cannot show over it.
    void anEngineNotSetUpOffersItsSettingsBeforeRecognizing() {
        config_->set_screenshot_translate_mode("overlay");
        std::atomic_int recognized = 0;
        set_recognizer_for_test([&recognized](const QImage &) {
            ++recognized;
            return OcrResult{};
        });
        int opened = 0;
        set_translation_settings_opener([&opened] { ++opened; });
        const auto restore = qScopeGuard([] {
            set_recognizer_for_test({});
            set_translation_settings_opener({});
        });
        const auto prompt = [] { return qobject_cast<StandardDialog *>(QApplication::activeModalWidget()); };
        const auto press = [&prompt](const char *text) {
            for (auto *button : prompt()->findChildren<QPushButton *>())
                if (button->text() == i18n_tr(text, "OverlayTranslation")) return button->click();
            QFAIL(text);
        };
        const QPointer<ScreenshotWindow> window = open_with_selection();
        auto *session = window->action_handler->overlay_translation();
        session->make_service = [] { return unconfigured_service(); };
        window->toolbar->screenshot_translate_btn->click();
        QTRY_VERIFY(prompt());
        QCOMPARE(prompt()->parentWidget(), window.data());
        QVERIFY(!session->shown() && !session->busy());
        press("Cancel");
        QTRY_VERIFY(!prompt());
        QVERIFY(window && window->session_active());
        QVERIFY(window->scene->selection_model->is_confirmed());
        QCOMPARE(opened, 0);

        window->toolbar->screenshot_translate_btn->click();
        QTRY_VERIFY(prompt());
        press("Open Settings");
        QTRY_COMPARE(opened, 1);
        QVERIFY(!window || !window->session_active());
        QCOMPARE(recognized.load(), 0);
    }

    void quickTranslationUsesTheComparisonDialogByDefault() {
        set_recognizer_for_test([](const QImage &) { return OcrResult{}; });
        const auto restore = qScopeGuard([] {
            TranslationManager::cleanup();
            set_recognizer_for_test({});
        });
        config_->set_screenshot_pin_save_enabled(true);
        translate_quick_capture(capture_image(), QPoint(50, 40), config_);
        QVERIFY(TranslationManager::instance()->is_dialog_open());
        QCOMPARE(PinManager::instance()->count(), 0);
        QVERIFY(saved_files().isEmpty());
    }

    void quickTranslationOverlaysThePinAtTheSelection() {
        config_->set_screenshot_translate_mode("overlay");
        set_recognizer_for_test([](const QImage &) {
            OcrResult result;
            result.data = {OcrLine{{QPointF(20, 20), QPointF(170, 20), QPointF(170, 44), QPointF(20, 44)}, "Settings"}};
            return result;
        });
        auto *pins = PinManager::instance();
        const auto connection = connect(pins, &PinManager::pin_created, this, [](PinWindow *pin) {
            pin->ensure_overlay_translation()->session()->make_service = [] {
                return scripted_service([](const QString &) { return translated_as("Options"); });
            };
        });
        const auto restore = qScopeGuard([&] {
            disconnect(connection);
            set_recognizer_for_test({});
        });
        config_->set_screenshot_pin_save_enabled(true);
        const auto image = capture_image();
        const QPoint position(50, 40);
        translate_quick_capture(image, position, config_);
        QCOMPARE(pins->count(), 1);
        auto *pin = pins->get_all_pins().first();
        QCOMPARE(pin->geometry(), QRect(position, image.size()));
        QVERIFY(wait_for_clipboard_writes(10.0));
        QTRY_COMPARE_WITH_TIMEOUT(saved_files().size(), 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QImage(QDir(dir_.filePath("captures")).filePath(saved_files().first())).size(), image.size(), 10000);
        auto *overlay = pin->overlay_translation();
        QVERIFY(overlay);
        QTRY_VERIFY(!overlay->busy());
        QVERIFY(overlay->shown());
        QCOMPARE(overlay->session()->blocks().size(), 1);
        QCOMPARE(overlay->session()->blocks().first().translated, QString("Options"));
    }

    // The full-screen capture's shutter sound is plain PCM, played without a decoder, and over in a moment.
    void theShutterSoundIsAShortPcmWave() {
        const QByteArray wave = capture_sound_wave();
        QCOMPARE(wave.left(4), QByteArray("RIFF"));
        QCOMPARE(wave.mid(8, 8), QByteArray("WAVEfmt "));
        QCOMPARE(wave.mid(36, 4), QByteArray("data"));
        const auto *bytes = reinterpret_cast<const uchar *>(wave.constData());
        QCOMPARE(qFromLittleEndian<quint16>(bytes + 20), quint16(1));
        const double seconds = double(qFromLittleEndian<quint32>(bytes + 40)) / qFromLittleEndian<quint32>(bytes + 28);
        QVERIFY2(seconds > 0.05 && seconds < 0.3, qPrintable(QString::number(seconds)));
    }

    // A translation laid over the selection goes on with its pin as a layer of its own: the pin's picture is
    // the capture as it was, the translation shows over it and switches off, and nothing is asked for again.
    void aTranslationOnTheCaptureGoesOnWithItsPin() {
        config_->set_screenshot_translate_mode("overlay");
        set_recognizer_for_test([](const QImage &) {
            OcrResult result;
            result.data = {OcrLine{{QPointF(20, 20), QPointF(170, 20), QPointF(170, 44), QPointF(20, 44)}, "Settings"}};
            return result;
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        auto *window = open_with_selection();
        auto *session = window->action_handler->overlay_translation();
        std::atomic_int asked = 0;
        session->make_service = [&asked] {
            return scripted_service([&asked](const QString &text) {
                ++asked;
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        window->toolbar->screenshot_translate_btn->click();
        QTRY_VERIFY(!session->busy());
        QVERIFY(session->shown());
        QCOMPARE(asked.load(), 1);
        clear_clipboard();
        window->toolbar->pin_btn->click();
        const auto pins = PinManager::instance()->get_all_pins();
        QCOMPARE(pins.size(), 1);
        auto *pin = pins.first();
        const auto picture = pin->base_pixmap().toImage().convertToFormat(QImage::Format_RGB32);
        int painted = 0;
        for (int y = 0; y < picture.height(); ++y)
            for (int x = 0; x < picture.width(); ++x) painted += picture.pixelColor(x, y) != QColor(Qt::blue);
        QCOMPARE(painted, 0);
        auto *translation = pin->overlay_translation();
        QVERIFY(translation && translation->shown());
        QVERIFY(!translation->original_shown());
        QVERIFY(!translation->busy());
        const auto differing = [&] {
            const auto shown = pin->get_current_image().convertToFormat(QImage::Format_RGB32).scaled(picture.size());
            int count = 0;
            for (int y = 20; y < 44; ++y)
                for (int x = 20; x < 170; ++x) count += shown.pixel(x, y) != picture.pixel(x, y);
            return count;
        };
        QVERIFY(differing() > 0);
        pin->toggle_translation_original();
        QCOMPARE(differing(), 0);
        QCOMPARE(asked.load(), 1);
        QVERIFY(wait_for_clipboard_writes(10.0));
    }

    // The translate button takes a shown translation off with its panel; the selection moved afterwards is
    // not translated until the button turns the translation on again.
    void theTranslateButtonTurnsTheTranslationOff() {
        config_->set_screenshot_translate_mode("overlay");
        std::atomic_int recognitions = 0;
        set_recognizer_for_test([&recognitions](const QImage &) {
            ++recognitions;
            OcrResult result;
            result.data = {OcrLine{{QPointF(20, 20), QPointF(170, 20), QPointF(170, 44), QPointF(20, 44)}, "Settings"}};
            return result;
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        auto *window = open_with_selection();
        auto *session = window->action_handler->overlay_translation();
        session->make_service = [] { return scripted_service([](const QString &text) { return translated_as(QString::fromUtf8("译") + text); }); };
        auto *button = window->toolbar->screenshot_translate_btn;
        button->click();
        QTRY_VERIFY(!session->busy());
        auto *panel = window->toolbar->translation_panel;
        QVERIFY(panel && panel->isVisible());
        QVERIFY(window->scene->background->overlay_visible());
        button->click();
        QVERIFY(!session->shown());
        QVERIFY(!window->scene->background->overlay_visible());
        QVERIFY(!panel->isVisible());
        QVERIFY(!button->isChecked());
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(150, 115), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(170, 125), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(190, 135), Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(190, 135), Qt::NoButton);
        const QRectF moved(90, 60, 200, 150);
        QCOMPARE(window->scene->selection_model->rect(), moved);
        QTest::qWait(300);
        QVERIFY(!session->busy());
        QCOMPARE(recognitions.load(), 1);
        QVERIFY(!window->scene->background->overlay_visible());
        QVERIFY(!panel->isVisible());
        button->click();
        QTRY_VERIFY(!session->busy());
        QVERIFY(session->shown());
        QCOMPARE(recognitions.load(), 2);
        QCOMPARE(session->region(), session->region_of(moved));
        QVERIFY(window->scene->background->overlay_visible());
        QVERIFY(panel->isVisible());
        QVERIFY(button->isChecked());
    }

    // Switched to the original, the capture keeps showing it when the selection moves: the new selection is
    // translated behind it, and switching back shows that translation.
    void theOriginalStaysShownWhenTheSelectionMoves() {
        config_->set_screenshot_translate_mode("overlay");
        std::atomic_int recognitions = 0;
        set_recognizer_for_test([&recognitions](const QImage &) {
            ++recognitions;
            OcrResult result;
            result.data = {OcrLine{{QPointF(20, 20), QPointF(170, 20), QPointF(170, 44), QPointF(20, 44)}, "Settings"}};
            return result;
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        auto *window = open_with_selection();
        auto *session = window->action_handler->overlay_translation();
        session->make_service = [] { return scripted_service([](const QString &text) { return translated_as(QString::fromUtf8("译") + text); }); };
        window->toolbar->screenshot_translate_btn->click();
        QTRY_VERIFY(!session->busy());
        auto *panel = window->toolbar->translation_panel;
        QVERIFY(panel && panel->isVisible());
        QTest::mouseClick(panel->view_toggle, Qt::LeftButton, {}, panel->view_toggle->segment_rect(1).center());
        QVERIFY(session->original_shown());
        QVERIFY(!window->scene->background->overlay_visible());
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(150, 115), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(170, 125), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(190, 135), Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(190, 135), Qt::NoButton);
        const QRectF moved(90, 60, 200, 150);
        QCOMPARE(window->scene->selection_model->rect(), moved);
        QTRY_COMPARE(recognitions.load(), 2);
        QTRY_VERIFY(!session->busy());
        QCOMPARE(session->region(), session->region_of(moved));
        QVERIFY(session->original_shown());
        QVERIFY(!window->scene->background->overlay_visible());
        QTRY_VERIFY(panel->isVisible());
        QVERIFY(panel->original_shown());
        QTest::mouseClick(panel->view_toggle, Qt::LeftButton, {}, panel->view_toggle->segment_rect(0).center());
        QVERIFY(!session->original_shown());
        QVERIFY(window->scene->background->overlay_visible());
        QCOMPARE(session->blocks().first().translated, QString::fromUtf8("译Settings"));
    }

    // A number outside the selection whose label is inside comes along to the pin, once, label and guide line included.
    void pinningCarriesANumbersLabelOnce() {
        auto *window = open_with_selection();
        auto *number = new NumberItem(1, QPointF(100, 240), 20.0, Qt::red);
        window->scene->addItem(number);
        window->scene->undo_stack->push(new AddItemCommand(window->scene, ItemReference(number)));
        number->apply_extras_state({{"label_guide", true}});
        number->set_label("note", QPointF(0, -100));
        QVERIFY(!number->sceneBoundingRect().intersects(QRectF(50, 40, 200, 150)));
        QVERIFY(number->label()->sceneBoundingRect().intersects(QRectF(50, 40, 200, 150)));
        clear_clipboard();
        window->toolbar->pin_btn->click();
        const auto pins = PinManager::instance()->get_all_pins();
        QCOMPARE(pins.size(), 1);
        NumberItem *copied = nullptr;
        int numbers = 0, loose_texts = 0;
        for (auto *item : pins.first()->canvas->scene->items()) {
            if (auto *candidate = dynamic_cast<NumberItem *>(item)) {
                copied = candidate;
                ++numbers;
            }
            if (dynamic_cast<QGraphicsTextItem *>(item) && !item->parentItem()) ++loose_texts;
        }
        QCOMPARE(numbers, 1);
        QCOMPARE(loose_texts, 0);
        QCOMPARE(copied->label_text(), QString("note"));
        QVERIFY(copied->label_guide() && copied->guide() && copied->guide()->isVisible());
        QVERIFY(wait_for_clipboard_writes(10.0));
    }

    void thePinShortcutPinsOnlyAConfirmedSelection() {
        auto *window = open();
        window->pin_from_global_hotkey();
        QCOMPARE(PinManager::instance()->count(), 0);
        QVERIFY(window->session_active());
        drag(window, QPoint(50, 40), QPoint(249, 189));
        window->pin_from_global_hotkey();
        QCOMPARE(PinManager::instance()->count(), 1);
        QVERIFY(!window->session_active());
        QVERIFY(wait_for_clipboard_writes(10.0));
    }

    void aSmallSelectionAsksBeforePinning() {
        auto *window = open();
        drag(window, QPoint(50, 40), QPoint(249, 59));
        bool asked = false;
        QTimer::singleShot(0, this, [&asked] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                asked = true;
                dialog->reject();
            }
        });
        // Declined, the capture stays open with its selection.
        window->toolbar->pin_btn->click();
        QVERIFY(asked);
        QCOMPARE(PinManager::instance()->count(), 0);
        QVERIFY(window->session_active());
        QTimer::singleShot(0, this, [] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            auto *box = dialog ? dialog->findChild<jietuba::DialogButtonRow *>() : nullptr;
            if (!box) return;
            for (auto *button : box->buttons())
                if (box->buttonRole(button) == QDialogButtonBox::YesRole) button->click();
        });
        window->toolbar->pin_btn->click();
        QCOMPARE(PinManager::instance()->count(), 1);
        QCOMPARE(PinManager::instance()->get_all_pins().first()->orig_size(), QSize(200, 20));
        QVERIFY(wait_for_clipboard_writes(10.0));
    }

    // The capture is a topmost tool window. The question belongs to it, so it shows above it and holds
    // its keys: Esc pressed on the question declines the pin instead of ending the capture under it.
    void theSmallPinQuestionShowsAboveTheCaptureAndTakesEsc() {
        auto *window = open();
        drag(window, QPoint(50, 40), QPoint(249, 59));
        QString asked;
        bool owned = false;
        on_next_question([window, &asked, &owned](QDialog *dialog) {
            asked = dialog->windowTitle();
            owned = dialog->windowHandle() && dialog->windowHandle()->transientParent() == window->windowHandle();
            QTest::keyClick(dialog, Qt::Key_Escape);
        });
        window->toolbar->pin_btn->click();
        QCOMPARE(asked, i18n_tr("Pin Too Small", "PinWindow"));
        QVERIFY(owned);
        QVERIFY(window_);
        QVERIFY(window->session_active());
        QVERIFY(window->scene->selection_model->is_confirmed());
        QCOMPARE(PinManager::instance()->count(), 0);
    }

    // A capture that ends anyway while the question is open takes the question with it: nothing is pinned.
    void aCaptureEndingUnderTheSmallPinQuestionPinsNothing() {
        auto *window = open();
        drag(window, QPoint(50, 40), QPoint(249, 59));
        QPointer<QDialog> question;
        on_next_question([window, &question](QDialog *dialog) {
            question = dialog;
            window->cleanup_and_close();
        });
        window->toolbar->pin_btn->click();
        QVERIFY(!window_);
        QVERIFY(question.isNull());
        QCOMPARE(PinManager::instance()->count(), 0);
    }

    // On Windows a native child takes the mouse over its whole area, even one transparent for it: once a
    // question or a notice over the capture had made its overlays native, the selection could not be dragged.
    void questionsAndNoticesOverTheCaptureLeaveItsWidgetsNonNative() {
        config_->set_screenshot_translate_mode("overlay");
        set_recognizer_for_test([](const QImage &) { return OcrResult{}; });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        auto *window = open();
        const auto native_widgets = [window] {
            int count = 0;
            for (auto *child : window->findChildren<QWidget *>()) count += child->window() == window && child->testAttribute(Qt::WA_NativeWindow);
            return count;
        };
        drag(window, QPoint(50, 40), QPoint(249, 59));
        on_next_question([](QDialog *dialog) { dialog->reject(); });
        window->toolbar->pin_btn->click();
        QCOMPARE(PinManager::instance()->count(), 0);
        QCOMPARE(native_widgets(), 0);

        auto *session = window->action_handler->overlay_translation();
        session->make_service = [] { return scripted_service([](const QString &text) { return translated_as(text); }); };
        window->toolbar->screenshot_translate_btn->click();
        QPointer<StandardDialog> notice;
        QTRY_VERIFY((notice = window->findChild<StandardDialog *>()) && notice->isVisible());
        notice->button_box->buttons().first()->click();
        QTRY_VERIFY(!notice);
        QVERIFY(window->session_active());
        QCOMPARE(native_widgets(), 0);
    }

    // ---- The selection info panel ----

    // Rounded corners: the slider popup follows the button, the export loses its corners,
    // and the choice carries into the next capture.
    void roundedCornersShapeTheExportAndAreRemembered() {
        auto *window = open_with_selection();
        auto *panel = window->info_panel;
        auto *popup = window->findChild<RoundedSliderPopup *>();
        QVERIFY(popup);
        QVERIFY(!popup->isVisible());
        panel->btn_rounded->click();
        QVERIFY(popup->isVisible());
        QVERIFY(config_->get_app_setting("screenshot_rounded_enabled").toBool());
        popup->set_value(30);
        QCOMPARE(config_->get_app_setting("screenshot_rounded_radius").toInt(), 30);
        QVERIFY(!window->grab().isNull());
        // Follows the window variable: each capture has its own window.
        const auto exported = [&window] { return window->action_handler->export_service.export_image(window->scene->selection_model->rect()); };
        auto image = exported();
        QCOMPARE(image.size(), QSize(200, 150));
        QCOMPARE(qAlpha(image.pixel(0, 0)), 0);
        QCOMPARE(qAlpha(image.pixel(199, 149)), 0);
        QCOMPARE(qAlpha(image.pixel(100, 75)), 255);
        // Leaving the button hides the popup shortly after; coming back shows it again.
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(panel->btn_rounded, &leave);
        QTRY_VERIFY(!popup->isVisible());
        QEnterEvent enter(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
        QApplication::sendEvent(panel->btn_rounded, &enter);
        QVERIFY(popup->isVisible());
        QApplication::sendEvent(popup, &leave);
        QApplication::sendEvent(popup, &enter);
        QTest::qWait(300);
        QVERIFY(popup->isVisible());
        popup->apply_scale();
        QVERIFY(popup->isVisible());
        // Off: square corners again.
        panel->btn_rounded->click();
        QVERIFY(!popup->isVisible());
        QCOMPARE(qAlpha(exported().pixel(0, 0)), 255);
        // On again, then a new capture starts rounded with the same radius.
        panel->btn_rounded->click();
        window->cleanup_and_close();
        window = open_with_selection();
        QVERIFY(window->info_panel->btn_rounded->isChecked());
        QCOMPARE(window->findChild<RoundedSliderPopup *>()->value(), 30);
        QCOMPARE(qAlpha(exported().pixel(0, 0)), 0);
    }

    // Border or shadow around the export, chosen and styled in the popup.
    void borderAndShadowSurroundTheExport() {
        auto *window = open_with_selection();
        auto *panel = window->info_panel;
        auto *popup = window->findChild<BorderShadowPopup *>();
        QVERIFY(popup);
        panel->btn_border->click();
        QVERIFY(popup->isVisible());
        QCOMPARE(popup->mode(), QString("border"));
        popup->set_size_value(10);
        QCOMPARE(config_->get_app_setting("screenshot_border_size").toInt(), 10);
        QVERIFY(!window->grab().isNull());
        // Follows the window variable: each capture has its own window.
        const auto exported = [&window] {
            return window->action_handler->export_service.export_image(window->scene->selection_model->rect()).convertToFormat(QImage::Format_ARGB32);
        };
        auto image = exported();
        QCOMPARE(image.size(), QSize(220, 170));
        QCOMPARE(QColor(image.pixel(3, 85)), QColor("#FF0000"));
        QCOMPARE(QColor(image.pixel(110, 85)), QColor(Qt::blue));
        // A new border colour from the colour dialog opened by a right click on the group.
        auto groups = popup->findChildren<BorderShadowGroup *>();
        QCOMPARE(groups.size(), 2);
        BorderShadowGroup *border_group = nullptr, *shadow_group = nullptr;
        for (auto *group : groups) {
            for (auto *block : group->findChildren<ColorPickerButton *>())
                (block->color() == QColor("#FF0000") ? border_group : shadow_group) = group;
        }
        QVERIFY(border_group && shadow_group);
        QTimer::singleShot(0, qApp, [] {
            if (auto *dialog = qobject_cast<ColorPickerDialog *>(QApplication::activeModalWidget())) {
                dialog->setCurrentColor(QColor("#00AA00"));
                dialog->accept();
            }
        });
        QTest::mousePress(border_group, Qt::RightButton);
        QCOMPARE(config_->get_app_setting("screenshot_border_color").toString().toUpper(), QString("#00AA00"));
        QCOMPARE(QColor(exported().pixel(3, 85)), QColor("#00AA00"));
        // A left click on the shadow group switches to a soft shadow.
        QTest::mousePress(shadow_group, Qt::LeftButton);
        QCOMPARE(popup->mode(), QString("shadow"));
        QCOMPARE(config_->get_app_setting("screenshot_border_mode").toString(), QString("shadow"));
        for (auto *block : shadow_group->findChildren<ColorPickerButton *>()) emit block->color_changed(QColor("#202020"));
        QCOMPARE(config_->get_app_setting("screenshot_shadow_color").toString(), QString("#202020"));
        QVERIFY(!window->grab().isNull());
        image = exported();
        QCOMPARE(image.size(), QSize(220, 170));
        // Fading out away from the image.
        QVERIFY2(qAlpha(image.pixel(0, 85)) < qAlpha(image.pixel(8, 85)), qPrintable(QString("%1 %2").arg(qAlpha(image.pixel(0, 85))).arg(qAlpha(image.pixel(8, 85)))));
        // With rounded corners the effect follows the radius.
        panel->btn_rounded->click();
        QVERIFY(!window->grab().isNull());
        QCOMPARE(exported().size(), QSize(220, 170));
        panel->btn_rounded->click();
        // Hover leaves hide the popup; the preview goes with it.
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(panel->btn_border, &leave);
        QTRY_VERIFY(!popup->isVisible());
        QEnterEvent enter(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
        QApplication::sendEvent(panel->btn_border, &enter);
        QVERIFY(popup->isVisible());
        QApplication::sendEvent(popup, &leave);
        QApplication::sendEvent(popup, &enter);
        popup->apply_scale();
        // Without "keep enabled" the next capture starts without the effect.
        window->cleanup_and_close();
        window = open_with_selection();
        QVERIFY(!window->info_panel->btn_border->isChecked());
        QCOMPARE(exported().size(), QSize(200, 150));
        // With it, the effect stays on.
        window->info_panel->btn_border->click();
        auto *persist = window->findChild<BorderShadowPopup *>()->findChild<QCheckBox *>();
        QVERIFY(persist);
        persist->setChecked(true);
        QVERIFY(config_->get_app_setting("screenshot_border_persist").toBool());
        window->cleanup_and_close();
        window = open_with_selection();
        QVERIFY(window->info_panel->btn_border->isChecked());
        QCOMPARE(exported().size(), QSize(220, 170));
        window->info_panel->btn_border->click();
        QVERIFY(!window->findChild<BorderShadowPopup *>()->isVisible());
        QCOMPARE(exported().size(), QSize(200, 150));
    }

    // The lock keeps the selection's ratio while a corner is dragged.
    void lockingTheRatioKeepsItWhileResizing() {
        auto *window = open_with_selection();
        window->info_panel->btn_lock->click();
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(250, 190), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(270, 195), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(290, 200), Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(290, 200), Qt::NoButton);
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 40, 240, 180));
        // Unlocked, the corner moves freely again.
        window->info_panel->btn_lock->click();
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(290, 220), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(330, 280), Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(330, 280), Qt::NoButton);
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 40, 280, 240));
    }

    // On a screen with two pixels per coordinate the export holds all of them, borders and corners included;
    // the magnifier reads single ones, and a pin is as large as the selection was.
    void aDenseScreenKeepsItsPixelsFromSelectionToPin() {
        QImage image(2 * W, 2 * H, QImage::Format_RGB32);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) image.setPixel(x, y, qRgb(x % 256, y % 256, 90));
        image.setDevicePixelRatio(2);
        if (window_) window_->cleanup_and_close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        window_ = new ScreenshotWindow(config_, image, QRectF(0, 0, W, H));
        QApplication::processEvents();
        auto *window = window_.data();
        QCOMPARE(window->capture_rect(), QRectF(0, 0, W, H));
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(60, 45), Qt::NoButton);
        const auto colour = window->magnifier_overlay->get_color_info_text().remove(' ');
        QVERIFY2(colour.contains("120,90,90"), qPrintable(colour));
        drag(window, QPoint(50, 40), QPoint(249, 189));
        const auto exported = [window] {
            return window->action_handler->export_service.export_image(window->scene->selection_model->rect()).convertToFormat(QImage::Format_ARGB32);
        };
        auto out = exported();
        QCOMPARE(out.size(), QSize(400, 300));
        QCOMPARE(QColor(out.pixel(0, 0)), QColor(100, 80, 90));
        QCOMPARE(QColor(out.pixel(1, 1)), QColor(101, 81, 90));

        window->info_panel->btn_rounded->click();
        window->findChild<RoundedSliderPopup *>()->set_value(30);
        out = exported();
        QCOMPARE(out.size(), QSize(400, 300));
        // A radius of 30 is 60 pixels: the arc crosses the diagonal 17.6 in, and row 0 is clear up to there.
        QCOMPARE(qAlpha(out.pixel(16, 16)), 0);
        QCOMPARE(qAlpha(out.pixel(19, 19)), 255);
        QCOMPARE(qAlpha(out.pixel(40, 0)), 0);
        QCOMPARE(qAlpha(out.pixel(61, 1)), 255);
        window->info_panel->btn_rounded->click();

        window->info_panel->btn_border->click();
        window->findChild<BorderShadowPopup *>()->set_size_value(10);
        out = exported();
        QCOMPARE(out.size(), QSize(440, 340));
        QCOMPARE(QColor(out.pixel(18, 170)), QColor("#FF0000"));
        QCOMPARE(QColor(out.pixel(21, 21)), QColor(101, 81, 90));
        window->info_panel->btn_border->click();

        window->action_handler->handle_pin();
        const auto pins = PinManager::instance()->get_all_pins();
        QCOMPARE(pins.size(), 1);
        QCOMPARE(pins.first()->size(), QSize(200, 150));
        const auto pinned = pins.first()->get_current_image();
        QCOMPARE(pinned.size(), QSize(400, 300));
        QCOMPARE(QColor(pinned.pixel(1, 1)), QColor(101, 81, 90));
        PinManager::instance()->close_all();
    }

    // Sizes the ratio does not divide still end on whole pixels, so the export is the capture itself.
    void aLockedRatioKeepsTheSelectionOnWholePixels() {
        QImage image(W, H, QImage::Format_ARGB32);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) image.setPixel(x, y, qRgb(x % 256, y % 256, (x * 7 + y * 13) % 256));
        if (window_) window_->cleanup_and_close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        window_ = new ScreenshotWindow(config_, image, QRectF(0, 0, W, H));
        QApplication::processEvents();
        auto *window = window_.data();
        drag(window, QPoint(50, 40), QPoint(249, 189));
        window->info_panel->btn_lock->click();
        const auto resize = [window](const QPoint &from, const QPoint &to) {
            send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, from, Qt::LeftButton);
            send_mouse(window, QEvent::MouseMove, Qt::NoButton, to, Qt::LeftButton);
            send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, to, Qt::NoButton);
        };
        const auto exported_matches = [window, &image] {
            const auto rect = window->scene->selection_model->rect();
            const auto out = window->action_handler->export_service.export_image(rect).convertToFormat(QImage::Format_RGB32);
            return out == image.copy(rect.toRect()).convertToFormat(QImage::Format_RGB32);
        };
        // 213 wide: 159.75 high, around the middle.
        resize(QPoint(250, 115), QPoint(263, 115));
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 35, 213, 160));
        QVERIFY(exported_matches());
        // 221 wide from the corner: 165.75 high, from the top.
        resize(QPoint(263, 195), QPoint(271, 195));
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 35, 221, 166));
        QVERIFY(exported_matches());
        // 170 high from the top edge: 226.67 wide, around the middle.
        resize(QPoint(160, 35), QPoint(160, 31));
        QCOMPARE(window->scene->selection_model->rect(), QRectF(47, 31, 227, 170));
        QVERIFY(exported_matches());
    }

    // Holding the refresh button recaptures the screens behind the selection.
    void refreshReplacesTheBackground() {
#ifndef Q_OS_WIN
        QSKIP("no screen to capture under the offscreen platform there");
#endif
        auto *window = open_with_selection();
        const QImage before = window->original_image;
        QTest::mousePress(window->info_panel->btn_refresh, Qt::LeftButton);
        QVERIFY(window->original_image.cacheKey() != before.cacheKey());
        // Held past the long press, it keeps refreshing.
        const auto first = window->original_image.cacheKey();
        QTRY_VERIFY_WITH_TIMEOUT(window->original_image.cacheKey() != first, 3000);
        QTest::mouseRelease(window->info_panel->btn_refresh, Qt::LeftButton);
        const auto last = window->original_image.cacheKey();
        QTest::qWait(400);
        QCOMPARE(window->original_image.cacheKey(), last);
        QCOMPARE(window->scene->selection_model->rect(), QRectF(50, 40, 200, 150));
    }

    // ---- Toolbar actions that leave the capture ----

    // With the classic dialog, Save ends the capture and then asks for a file, starting in the save folder; the
    // chosen filter decides the format of a name without one.
    void saveAsksForAFileAndWritesTheSelection() {
        config_->set_app_setting("save_dialog_style", "classic");
        auto *window = open_with_selection();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        QTemporaryDir out;
        QString opened_in;
        answer_file_dialog({}, {}, &opened_in);
        window->toolbar->save_btn->click();
        QCOMPARE(ended.count(), 1);
        QTRY_VERIFY(!opened_in.isEmpty());
        QCOMPARE(QDir(opened_in), QDir(dir_.filePath("captures")));
        QVERIFY(QFileInfo(dir_.filePath("captures")).isDir());
        window = open_with_selection();
        answer_file_dialog(out.filePath("shot"), "JPG (*.jpg)");
        window->toolbar->save_btn->click();
        QTRY_VERIFY(QFileInfo::exists(out.filePath("shot.jpg")));
        QCOMPARE(QImage(out.filePath("shot.jpg")).size(), QSize(200, 150));
        QCOMPARE(QImageReader(out.filePath("shot.jpg")).format(), QByteArray("jpeg"));
        // A typed extension wins over the filter.
        window = open_with_selection();
        answer_file_dialog(out.filePath("typed.bmp"), "JPG (*.jpg)");
        window->toolbar->save_btn->click();
        QTRY_VERIFY(QFileInfo::exists(out.filePath("typed.bmp")));
        QCOMPARE(QImageReader(out.filePath("typed.bmp")).format(), QByteArray("bmp"));
    }

    // Save ends the capture first and then opens the save window, which writes the selection; switching to the
    // classic dialog opens it for the same save.
    void saveWindowWritesTheSelection() {
        auto *window = open_with_selection();
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        QTemporaryDir out;
        {
            SaveDialogAnswerer answer(out.filePath("shot.webp"));
            window->toolbar->save_btn->click();
            QCOMPARE(ended.count(), 1);
            QVERIFY(!answer.answered);
            QTRY_VERIFY(answer.answered);
        }
        QTRY_VERIFY(QFileInfo::exists(out.filePath("shot.webp")));
        QCOMPARE(QImageReader(out.filePath("shot.webp")).size(), QSize(200, 150));
        window = open_with_selection();
        {
            SaveDialogAnswerer answer(QString{});
            window->toolbar->save_btn->click();
            QTRY_VERIFY(answer.answered);
        }
        window = open_with_selection();
        SaveDialogAnswerer classic(SaveDialogAnswerer::CLASSIC);
        answer_file_dialog(out.filePath("classic"), "PNG (*.png)");
        window->toolbar->save_btn->click();
        QTRY_VERIFY(classic.answered);
        QTRY_VERIFY(QFileInfo::exists(out.filePath("classic.png")));
        QCOMPARE(QImageReader(out.filePath("classic.png")).size(), QSize(200, 150));
        QCOMPARE(config_->get_app_setting("save_dialog_style").toString(), QString("classic"));
    }

    // The quick-save action writes to the save folder, with the unannotated original beside it.
    void quickSaveKeepsTheOriginalBesideAnnotatedCaptures() {
        config_->set_screenshot_save_original_enabled(true);
        config_->set_screenshot_format("JPG");
        auto *window = open_with_selection();
        auto *actions = window->action_handler.get();
        QVERIFY(!actions->handle_capture_action("unknown"));
        window->toolbar->rect_btn->click();
        drag(window, QPoint(80, 70), QPoint(160, 130));
        QVERIFY(actions->handle_capture_action("quick_save"));
        QVERIFY(!window->session_active());
        QTRY_COMPARE(saved_files().size(), 2);
        bool original = false;
        for (const auto &name : saved_files()) {
            original |= name.contains("_original");
            // Named and encoded as the setting says, like any other saved capture.
            if (!name.contains("_original")) {
                QVERIFY2(name.endsWith(".jpg", Qt::CaseInsensitive) && name.front().isDigit(), qPrintable(name));
                QCOMPARE(QImageReader(QDir(dir_.filePath("captures")).filePath(name)).format(), QByteArray("jpeg"));
            }
        }
        QVERIFY(original);
        config_->set_screenshot_format("PNG");
        // Without a selection only "close" acts.
        window = open();
        QVERIFY(!window->action_handler->handle_capture_action("copy"));
        QVERIFY(window->action_handler->handle_capture_action("close"));
        QVERIFY(!window->session_active());
    }

    // Quick Save's own folder and format, and its own choice about the original.
    void quickSaveUsesItsOwnSettings() {
        const QDir own(dir_.filePath("quick"));
        config_->set_screenshot_save_original_enabled(true);
        config_->set_quick_save_mode("custom");
        config_->set_quick_save_path(own.path());
        config_->set_quick_save_format("JPG");
        const auto save = [this] {
            auto *window = open_with_selection();
            window->toolbar->rect_btn->click();
            drag(window, QPoint(80, 70), QPoint(160, 130));
            return window->action_handler->handle_capture_action("quick_save");
        };
        QVERIFY(save());
        QTRY_COMPARE(own.entryList({"*.jpg"}, QDir::Files).size(), 1);
        config_->set_quick_save_original_enabled(true);
        QVERIFY(save());
        QTRY_COMPARE(own.entryList({"*.jpg"}, QDir::Files).size(), 3);
        QCOMPARE(own.entryList({"*_original*"}, QDir::Files).size(), 1);
        QVERIFY(saved_files().isEmpty());
    }

    // A smart erase still rebuilding: the capture is gone and the session over at once, and the file
    // carries the rebuilt pixels once they are in.
    void quickSaveHandsOverWhileSmartEraseRebuilds() {
        QImage image = capture_image();
        {
            QPainter painter(&image);
            painter.fillRect(QRect(120, 90, 40, 30), Qt::red);
        }
        if (window_) window_->cleanup_and_close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        window_ = new ScreenshotWindow(config_, image, QRectF(0, 0, W, H));
        QApplication::processEvents();
        auto *window = window_.data();
        drag(window, QPoint(50, 40), QPoint(249, 189));
        config_->update_settings("mosaic", {{"draw_mode", MosaicTool::MODE_RECT}, {"style", MosaicTool::STYLE_SMART_ERASE}});
        window->toolbar->select_tool("mosaic");
        QSignalSpy ended(window, &ScreenshotWindow::session_ended);
        {
            PoolBlock block;
            drag(window, QPoint(110, 80), QPoint(170, 130));
            QVERIFY(window->action_handler->handle_capture_action("quick_save"));
            QCOMPARE(ended.count(), 1);
            QVERIFY(!window->session_active());
            QVERIFY(!window->isVisible());
            QTest::qWait(100);
            QVERIFY(saved_files().isEmpty());
        }
        QTRY_COMPARE(saved_files().size(), 1);
        QCOMPARE(ended.count(), 1);
        const QImage saved(QDir(dir_.filePath("captures")).filePath(saved_files().first()));
        QCOMPARE(saved.size(), QSize(200, 150));
        // The red square, at (70, 50) in the selection, is rebuilt from the blue around it.
        QCOMPARE(saved.pixelColor(90, 65), QColor(Qt::blue));
    }

    void missingFormulaModelKeepsTheSelectionAndExplainsWhereToDownload() {
        ppocr_models::set_models_root_for_test(dir_.filePath("no-formula-model"));
        const auto restore = qScopeGuard([] { ppocr_models::set_models_root_for_test({}); });
        auto *window = open_with_selection();
        const auto rect = window->scene->selection_model->rect();
        window->toolbar->more_btn->click();
        auto *button = window->toolbar->formula_recognize_btn;
        QVERIFY(button->isVisible());
        QVERIFY(!button->icon().isNull());
        const auto previous = get_last_region();
        button->click();
        button->click();
        QCOMPARE(window->findChildren<StandardDialog *>().size(), 1);
        QCOMPARE(get_last_region(), previous);
        auto *notice = window->findChild<StandardDialog *>();
        QVERIFY(notice);
        QVERIFY(notice->label->text().contains("Pix2Text-MFR"));
        dialog_button(notice, i18n_tr("Cancel", "StandardDialog"))->click();
        QVERIFY(window->session_active());
        QVERIFY(window->scene->selection_model->is_confirmed());
        QCOMPARE(window->scene->selection_model->rect(), rect);
    }

    // 设置窗口显示不到截图之上，所以「去下载」先结束截图，再打开模型管理。
    void formulaDownloadButtonEndsTheCaptureAndOpensTheModelManager() {
        ppocr_models::set_models_root_for_test(dir_.filePath("no-formula-model"));
        int opened = 0;
        bool capture_closed_first = false;
        auto *window = open_with_selection();
        set_formula_model_opener([&] {
            capture_closed_first = !window->session_active();
            ++opened;
        });
        const auto restore = qScopeGuard([] {
            ppocr_models::set_models_root_for_test({});
            set_formula_model_opener({});
        });
        window->toolbar->more_btn->click();
        window->toolbar->formula_recognize_btn->click();
        auto *notice = window->findChild<StandardDialog *>();
        QVERIFY(notice);
        auto *download = dialog_button(notice, i18n_tr("Go to Download", "ScreenshotWindow"));
        QVERIFY(download);
        QVERIFY(download->isDefault());
        download->click();
        QTRY_COMPARE(opened, 1);
        QVERIFY(capture_closed_first);
        QVERIFY(!window->session_active());
    }

    void inAppFormulaShortcutRequiresAConfirmedSelection() {
        ppocr_models::set_models_root_for_test(dir_.filePath("no-formula-model"));
        const auto restore = qScopeGuard([&] {
            ppocr_models::set_models_root_for_test({});
            config_->set_inapp_shortcut("inapp_formula_recognize", "");
            config_->set_mouse_capture_formula_recognize("");
        });
        for (const QString binding : {QString("ctrl+f9"), QString("ctrl+mousemiddle"), QString("ctrl+middle")}) {
            // 最后一项来自独立的截图鼠标设置页。
            const bool mouse_page = binding == "ctrl+middle";
            config_->set_inapp_shortcut("inapp_formula_recognize", mouse_page ? QString() : binding);
            config_->set_mouse_capture_formula_recognize(mouse_page ? binding : QString());
            auto *window = open();
            const auto press = [&] {
                if (binding == "ctrl+f9") QTest::keyClick(window, Qt::Key_F9, Qt::ControlModifier);
                else QTest::mouseClick(window->view->viewport(), Qt::MiddleButton, Qt::ControlModifier, QPoint(100, 80));
            };
            press();
            QVERIFY(!window->findChild<StandardDialog *>());
            drag(window, QPoint(50, 40), QPoint(249, 189));
            press();
            auto *notice = window->findChild<StandardDialog *>();
            QVERIFY(notice && notice->label->text().contains("Pix2Text-MFR"));
            if (binding == "ctrl+f9") {
                notice->close();
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                QKeyEvent repeat(QEvent::KeyPress, Qt::Key_F9, Qt::ControlModifier, QString(), true);
                QApplication::sendEvent(window, &repeat);
                QVERIFY(!window->findChild<StandardDialog *>());
            }
        }
    }

    // The collage button ends the capture and puts the selection into the collage window, which stays open;
    // nothing is copied and nothing is saved.
    void theCollageButtonHandsTheSelectionToTheCollageWindow() {
        if (auto *old = CollageWindow::existing()) delete old;
        config_->set_screenshot_save_enabled(true);
        QCOMPARE(toolbar_layout::SCREENSHOT.default_mode("collage"), toolbar_layout::MORE);
        auto *window = open_with_selection();
        QVERIFY(window->toolbar->collage_btn);
        QApplication::clipboard()->clear();
        window->toolbar->collage_btn->click();
        QVERIFY(!window->session_active());
        QTRY_VERIFY(CollageWindow::existing() && CollageWindow::existing()->isVisible());
        auto *collage = CollageWindow::existing();
        const auto &images = collage->document()->state().images;
        QCOMPARE(images.size(), 1);
        QVERIFY(images[0].pixels.width() >= 199 && images[0].pixels.height() >= 149);
        QVERIFY(images[0].name.startsWith(i18n_tr("Screenshot", "CollageEntry")));
        QVERIFY(saved_files().isEmpty());
        collage->close();
        if (auto *card = collage->card()) card->trigger(1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!CollageWindow::existing());
    }

    // Alt+D does what the collage button does, but only once a selection is confirmed; the key is configurable
    // and the old one stops working after a change.
    void theCollageKeyAddsTheSelectionAndFollowsItsSetting() {
        const auto close_collage = [] {
            if (auto *collage = CollageWindow::existing()) {
                collage->close();
                if (auto *card = collage->card()) card->trigger(1);
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        close_collage();
        QCOMPARE(config_->get_inapp_shortcut("inapp_collage"), QString("alt+d"));
        // 没有选区：按了没有反应，截图继续。
        auto *window = open();
        QTest::keyClick(window, Qt::Key_D, Qt::AltModifier);
        QVERIFY(window->session_active());
        QVERIFY(!CollageWindow::existing());
        window->cleanup_and_close();
        // 有选区：结束截图，图进了拼图窗口，没有复制也没有保存。
        config_->set_screenshot_save_enabled(true);
        window = open_with_selection();
        QApplication::clipboard()->clear();
        QTest::keyClick(window, Qt::Key_D, Qt::AltModifier);
        QVERIFY(!window->session_active());
        QTRY_VERIFY(CollageWindow::existing() && CollageWindow::existing()->isVisible());
        QCOMPARE(CollageWindow::existing()->document()->image_count(), 1);
        QVERIFY(saved_files().isEmpty());
        close_collage();
        QVERIFY(!CollageWindow::existing());
        // 改键后只认新的；清空后哪个都不认。
        config_->set_inapp_shortcut("inapp_collage", "ctrl+f9");
        window = open_with_selection();
        QTest::keyClick(window, Qt::Key_D, Qt::AltModifier);
        QVERIFY(window->session_active());
        QVERIFY(!CollageWindow::existing());
        QTest::keyClick(window, Qt::Key_F9, Qt::ControlModifier);
        QVERIFY(!window->session_active());
        QTRY_VERIFY(CollageWindow::existing());
        close_collage();
        config_->set_inapp_shortcut("inapp_collage", "");
        window = open_with_selection();
        QTest::keyClick(window, Qt::Key_F9, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_D, Qt::AltModifier);
        QVERIFY(window->session_active());
        QVERIFY(!CollageWindow::existing());
        window->cleanup_and_close();
        config_->set_inapp_shortcut("inapp_collage", "alt+d");
    }

    // Recognition, code scanning and screenshot translation close the capture and open their windows.
    void recognitionScanningAndTranslationHandOffTheSelection() {
        auto *window = open_with_selection();
        window->toolbar->text_recognize_btn->click();
        QVERIFY(!window->session_active());
        TextRecognitionWindow *text = nullptr;
        QTRY_VERIFY((text = visible_window<TextRecognitionWindow>()));
        text->close();
        window = open_with_selection();
        window->toolbar->scan_code_btn->click();
        QVERIFY(!window->session_active());
        BarcodeResultWindow *codes = nullptr;
        QTRY_VERIFY((codes = visible_window<BarcodeResultWindow>()));
        codes->close();
        // Copying the text directly shows only a short notice.
        config_->set_ocr_copy_directly_enabled(true);
        window = open_with_selection();
        window->toolbar->text_recognize_btn->click();
        QVERIFY(!window->session_active());
        shutdown_recognition();
        // Screenshot translation: an engine without a key answers locally. The default closes
        // the capture and opens the side-by-side translation window.
        config_->set_translation_provider("deepl");
        window = open_with_selection();
        window->toolbar->screenshot_translate_btn->click();
        QVERIFY(!window->session_active());
        QVERIFY(TranslationManager::instance()->is_dialog_open());
        TranslationManager::cleanup();
        // In place, the capture stays open and the missing key is reported over it.
        config_->set_screenshot_translate_mode("overlay");
        window = open_with_selection();
        window->toolbar->screenshot_translate_btn->click();
        QVERIFY(window->session_active());
        QDialog *refusal = nullptr;
        QTRY_VERIFY((refusal = visible_window<QDialog>()));
        refusal->close();
        QVERIFY(window->session_active());
        // Without a confirmed selection a warning explains why nothing happens.
        window = open();
        window->action_handler->handle_scan_code();
        QVERIFY(window->session_active());
        QWidget *warning = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<QDialog *>(widget) && widget->isVisible()) warning = widget;
        QVERIFY(warning);
        warning->close();
    }

    // Moving the selection hides the toolbar and the translation panel under it; both come back
    // at the new place on release.
    void theSizePanelCountsImagePixels() {
        QWidget parent;
        SelectionInfoPanel panel(&parent, InfoPanelView{[&parent] { return &parent; }, [](const QPointF &point) { return point.toPoint(); }});
        panel.set_pixel_ratio(2);
        panel.update_info_text(QRectF(10, 20, 150, 100));
        const auto *label = panel.findChild<QLabel *>();
        QVERIFY(label);
        QVERIFY2(label->text().contains(QString::fromUtf8("10,20</span>&nbsp;&nbsp;300 × 200 px")), qPrintable(label->text()));
    }

    void theTranslationPanelHidesWhileTheSelectionIsDragged() {
        auto *window = open_with_selection();
        window->toolbar->set_translation_shown(true);
        auto *panel = window->toolbar->translation_panel;
        QVERIFY(panel && panel->isVisible());
        const QPoint offset = panel->pos() - window->toolbar->pos();
        const QPoint toolbar_before = window->toolbar->pos();
        send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, QPoint(150, 115), Qt::LeftButton);
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(170, 125), Qt::LeftButton);
        QVERIFY(window->scene->selection_model->is_dragging());
        QVERIFY(!window->toolbar->isVisible());
        QVERIFY(!panel->isVisible());
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(190, 135), Qt::LeftButton);
        send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, QPoint(190, 135), Qt::NoButton);
        QCOMPARE(window->scene->selection_model->rect(), QRectF(90, 60, 200, 150));
        QVERIFY(window->toolbar->isVisible());
        QTRY_VERIFY(panel->isVisible());
        QVERIFY(window->toolbar->pos() != toolbar_before);
        QCOMPARE(panel->pos() - window->toolbar->pos(), offset);
    }

    // ---- The capture toolbar's panels, placement and layout ----

    // Panel style changes become the tools' saved settings; a temporary cross-tool edit leaves them.
    void toolbarPanelStylesAreSaved() {
        auto *window = open_with_selection();
        auto *toolbar = window->toolbar;
        for (const auto &tool_id : Toolbar::PANEL_TOOLS) toolbar->ensure_panel_for_tool(tool_id);
        const auto setting = [this](const char *tool, const char *key) { return config_->get_tool_settings(tool)->get(key); };
        toolbar->rect_btn->click();
        emit toolbar->shape_panel->line_style_changed("dashed");
        QCOMPARE(setting("rect", "line_style").toString(), QString("dashed"));
        QSignalSpy arrow_style(toolbar, &Toolbar::arrow_style_changed);
        emit toolbar->arrow_panel->arrow_style_changed("bar");
        QCOMPARE(setting("arrow", "arrow_style").toString(), QString("bar"));
        QCOMPARE(arrow_style.size(), 1);
        emit toolbar->mosaic_panel->draw_mode_changed("rect");
        QCOMPARE(setting("mosaic", "draw_mode").toString(), QString("rect"));
        QSignalSpy mosaic_style(toolbar, &Toolbar::mosaic_style_changed);
        emit toolbar->mosaic_panel->style_changed("blur");
        QCOMPARE(setting("mosaic", "style").toString(), QString("blur"));
        QCOMPARE(mosaic_style.size(), 1);
        emit toolbar->mosaic_panel->block_size_changed(14);
        QCOMPARE(setting("mosaic", "block_size").toInt(), 14);
        toolbar->highlighter_btn->click();
        emit toolbar->paint_panel->draw_mode_changed("rect");
        QCOMPARE(setting("highlighter", "draw_mode").toString(), QString("rect"));
        toolbar->pen_btn->click();
        emit toolbar->paint_panel->draw_mode_changed("line");
        QCOMPARE(setting("pen", "draw_mode").toString(), QString("line"));
        emit toolbar->paint_panel->draw_mode_changed("freehand");
        QSignalSpy next(toolbar, &Toolbar::number_next_changed);
        emit toolbar->number_panel->next_number_changed(5);
        QCOMPARE(next.size(), 1);
        QSignalSpy text_color(toolbar, &Toolbar::text_color_changed);
        emit toolbar->text_panel->color_changed(QColor("#123456"));
        QCOMPARE(text_color.size(), 1);
        QCOMPARE(setting("text", "color").toString(), QString("#123456"));
        emit toolbar->text_panel->background_changed(true, QColor(255, 255, 0), 120);
        emit toolbar->text_panel->outline_changed(true, QColor(0, 0, 255), 2.0);
        emit toolbar->text_panel->shadow_changed(true, QColor(0, 0, 0, 80));
        emit toolbar->text_panel->background_changed(false, QColor(255, 255, 0), 120);
        emit toolbar->text_panel->outline_changed(false, QColor(0, 0, 255), 2.0);
        emit toolbar->text_panel->shadow_changed(false, QColor(0, 0, 0, 80));
        // A temporary edit of a selected item changes only that item.
        toolbar->temporary_edit_active = true;
        emit toolbar->arrow_panel->arrow_style_changed("double");
        emit toolbar->mosaic_panel->style_changed("pixel");
        emit toolbar->number_panel->next_number_changed(9);
        emit toolbar->text_panel->color_changed(QColor("#654321"));
        QCOMPARE(setting("arrow", "arrow_style").toString(), QString("bar"));
        QCOMPARE(setting("mosaic", "style").toString(), QString("blur"));
        QCOMPARE(setting("text", "color").toString(), QString("#123456"));
        QCOMPARE(next.size(), 1);
        QCOMPARE(arrow_style.size(), 2);
        toolbar->temporary_edit_active = false;
        // Rescaling keeps the toolbar in place and working.
        const QPoint before = toolbar->pos();
        toolbar->apply_scale();
        QVERIFY(toolbar->isVisible());
        QCOMPARE(toolbar->pos(), before);
    }

    // The handle places the toolbar by hand; a double click on it returns it to its place.
    void theToolbarIsDraggedByItsHandleAndReset() {
        auto *window = open_with_selection();
        auto *toolbar = window->toolbar;
        auto *handle = toolbar->drag_handle;
        QVERIFY(handle && handle->isVisible());
        const QPoint home = toolbar->pos();
        const QPoint grip = handle->mapToGlobal(handle->rect().center());
        const auto send = [handle](QEvent::Type type, const QPoint &global, Qt::MouseButtons buttons) {
            QMouseEvent event(type, QPointF(handle->mapFromGlobal(global)), QPointF(global), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
            QApplication::sendEvent(handle, &event);
        };
        send(QEvent::MouseButtonPress, grip, Qt::LeftButton);
        send(QEvent::MouseMove, grip + QPoint(-20, -15), Qt::LeftButton);
        send(QEvent::MouseMove, grip + QPoint(-40, -30), Qt::LeftButton);
        send(QEvent::MouseButtonRelease, grip + QPoint(-40, -30), Qt::NoButton);
        QCOMPARE(toolbar->pos(), home + QPoint(-40, -30));
        QTest::mouseDClick(handle, Qt::LeftButton);
        QCOMPARE(toolbar->pos(), home);
    }

    // "Adjust" in the "..." popup edits the layout in a dialog and rearranges at once.
    void theLayoutDialogOpensFromTheMorePopup() {
        auto *window = open_with_selection();
        auto *toolbar = window->toolbar;
        toolbar->more_btn->click();
        QPushButton *adjust = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (widget->isVisible())
                for (auto *button : widget->findChildren<QPushButton *>())
                    if (button->text() == i18n_tr("Adjust", "Toolbar") && button->isVisible()) adjust = button;
        QVERIFY(adjust);
        bool opened = false;
        QTimer::singleShot(0, this, [&opened] {
            if (auto *dialog = qobject_cast<ToolbarLayoutDialog *>(QApplication::activeModalWidget())) {
                opened = true;
                dialog->accept();
            }
        });
        adjust->click();
        QVERIFY(opened);
        QVERIFY(toolbar->isVisible());
    }

    // The mouse crosses the gap on its way from the toolbar to the "..." popup; the magnifier stays hidden there.
    void theMagnifierStaysHiddenInTheGapToTheMorePopup() {
        auto *window = open_with_selection();
        auto *toolbar = window->toolbar;
        auto *magnifier = window->magnifier_overlay;
        auto *viewport = window->view->viewport();
        toolbar->more_btn->click();
        auto *popup = toolbar->more_popup();
        QVERIFY(popup && popup->isVisible());
        const QRect bar(toolbar->mapToGlobal(QPoint(0, 0)), toolbar->size());
        const QRect box(popup->mapToGlobal(QPoint(0, 0)), popup->size());
        const int gap_y = box.top() > bar.bottom() ? (bar.bottom() + box.top()) / 2 : (box.bottom() + bar.top()) / 2;
        const QPoint gap = viewport->mapFromGlobal(QPoint(box.center().x(), gap_y));
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(120, 100), Qt::NoButton);
        QVERIFY(magnifier->cursor_scene_pos && magnifier->should_render());
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, gap, Qt::NoButton);
        QVERIFY(!magnifier->cursor_scene_pos);
        // Beside the popup is still the canvas.
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, viewport->mapFromGlobal(QPoint(bar.left() - 20, gap_y)), Qt::NoButton);
        QVERIFY(magnifier->cursor_scene_pos);
    }

    // With cross-tool selection on, Ctrl+click takes an item of another tool: the toolbar switches
    // to that tool and shows the item's style.
    void ctrlClickEditsItemsOfOtherTools() {
        config_->set_cross_tool_selection_enabled(true);
        auto *window = open_with_selection();
        const auto draw = [window](QPushButton *tool, const QPoint &from, const QPoint &to) {
            tool->click();
            drag(window, from, to);
        };
        draw(window->toolbar->arrow_btn, QPoint(60, 50), QPoint(140, 70));
        draw(window->toolbar->ellipse_btn, QPoint(60, 90), QPoint(120, 130));
        draw(window->toolbar->pen_btn, QPoint(160, 60), QPoint(230, 90));
        window->toolbar->number_btn->click();
        click(window, Qt::LeftButton, QPoint(200, 160));
        window->toolbar->mosaic_btn->click();
        drag(window, QPoint(140, 140), QPoint(170, 170));
        window->toolbar->rect_btn->click();
        const auto ctrl_click = [window](const QPoint &pos) {
            send_mouse(window, QEvent::MouseButtonPress, Qt::LeftButton, pos, Qt::LeftButton, Qt::ControlModifier);
            send_mouse(window, QEvent::MouseButtonRelease, Qt::LeftButton, pos, Qt::NoButton, Qt::ControlModifier);
            QApplication::processEvents();
        };
        auto *controller = window->view->smart_edit_controller.get();
        // The arrow: the toolbar follows and its colour changes only the arrow.
        ctrl_click(QPoint(100, 60));
        QCOMPARE(window->toolbar->current_tool, std::optional<QString>("arrow"));
        // The switch is real: the arrow tool is current, so the item is an ordinary selection of it
        // and the panel shows its style.
        auto *arrow = dynamic_cast<ArrowItem *>(controller->selected_item());
        QVERIFY(arrow);
        QCOMPARE(window->scene->tool_controller->current_tool_id(), QString("arrow"));
        QVERIFY(!controller->is_cross_tool_selection());
        for (const QPoint &spot : {QPoint(60, 110), QPoint(195, 75), QPoint(200, 160)}) {
            ctrl_click(spot);
            QVERIFY2(controller->selected_item(), qPrintable(QString("%1,%2").arg(spot.x()).arg(spot.y())));
        }
        QCOMPARE(window->toolbar->current_tool, std::optional<QString>("number"));
        // The wheel sizes the selection; Ctrl+wheel fades it.
        auto *number = dynamic_cast<NumberItem *>(controller->selected_item());
        QVERIFY(number);
        const double radius = number->radius;
        QTest::wheelEvent(window->windowHandle(), QPointF(200, 160), QPoint(0, 120));
        QVERIFY(number->radius != radius);
        // The mosaic shows its mode and strength in the panel.
        ctrl_click(QPoint(155, 155));
        QCOMPARE(window->toolbar->current_tool, std::optional<QString>("mosaic"));
    }

    // The arrow panel shows how the selected arrow was drawn, a click on its buttons changes what is drawn
    // next and never the selection, and a style change of a polyline undoes like an arrow's.
    void aSelectedPolylineShowsItsDrawModeAndTakesStyleChanges() {
        auto *window = open_with_selection();
        auto *toolbar = window->toolbar;
        toolbar->arrow_btn->click();
        auto *panel = toolbar->arrow_panel;
        QVERIFY(panel);
        auto *poly = new PolylineItem({{60, 50}, {140, 50}, {140, 120}}, QPen(Qt::red, 4), "single");
        auto *arrow = new ArrowItem(QPointF(60, 150), QPointF(200, 150), QPen(Qt::blue, 4));
        for (auto *item : std::initializer_list<QGraphicsItem *>{poly, arrow}) {
            window->scene->addItem(item);
            window->scene->undo_stack->push(new AddItemCommand(window->scene, ItemReference(dynamic_cast<TrackedItem *>(item))));
        }
        auto *controller = window->view->smart_edit_controller.get();
        const auto saved_mode = [this] { return config_->get_tool_settings("arrow")->get("draw_mode").toString(); };
        QCOMPARE(saved_mode(), QString("single"));
        controller->select_item(poly);
        QCOMPARE(panel->draw_mode(), QString("polyline"));
        controller->select_item(arrow);
        QCOMPARE(panel->draw_mode(), QString("single"));
        controller->select_item(poly);

        // The buttons set the tool's mode; the polyline stays selected and its panel mode follows the click.
        panel->polyline_btn->click();
        QCOMPARE(saved_mode(), QString("polyline"));
        QCOMPARE(controller->selected_item(), poly);
        panel->single_btn->click();
        QCOMPARE(saved_mode(), QString("single"));
        QCOMPARE(controller->selected_item(), poly);
        QVERIFY(controller->layer_editor->is_editing());

        // The style goes through the toolbar's panel, one undo step.
        const int before = window->scene->undo_stack->count();
        emit panel->arrow_style_changed("bar");
        QCOMPARE(poly->arrow_style(), QString("bar"));
        QCOMPARE(window->scene->undo_stack->count() - before, 1);
        window->scene->undo_stack->undo();
        QCOMPARE(poly->arrow_style(), QString("single"));
        QCOMPARE(panel->arrow_style(), QString("single"));
        QCOMPARE(poly->points().size(), qsizetype(3));

        // With nothing selected the panel goes back to the tool's own mode.
        panel->polyline_btn->click();
        controller->select_item(arrow);
        QCOMPARE(panel->draw_mode(), QString("single"));
        controller->clear_selection();
        QCOMPARE(panel->draw_mode(), QString("polyline"));
        QCOMPARE(saved_mode(), QString("polyline"));

        // A temporary edit of another tool's item leaves what is drawn next alone.
        toolbar->set_temporary_edit_active(true);
        QVERIFY(!panel->mode_widget->isEnabled());
        toolbar->set_temporary_edit_active(false);
        QVERIFY(panel->mode_widget->isEnabled());
    }

    // The number panel unfolds its label and pointer part for a number with either, and its controls
    // restyle that number in undoable steps and become the next number's style.
    void numberPanelUnfoldsForLabelsAndRestylesThem() {
        auto *window = open_with_selection();
        window->toolbar->number_btn->click();
        click(window, Qt::LeftButton, QPoint(120, 100));
        NumberItem *number = nullptr;
        for (auto *item : window->scene->items())
            if ((number = dynamic_cast<NumberItem *>(item))) break;
        QVERIFY(number);
        auto *controller = window->view->smart_edit_controller.get();
        controller->select_item(number);
        auto *panel = window->toolbar->number_panel;
        QVERIFY(panel && !panel->label_section_visible());
        const int narrow = panel->sizeHint().width();
        number->begin_label_edit();
        QApplication::processEvents();
        QVERIFY(panel->label_section_visible());
        QVERIFY(panel->width() > narrow);
        auto *stack = window->scene->undo_stack;
        const int before = stack->count();
        panel->label_outline_btn->click();
        QVERIFY(number->label_outline());
        QCOMPARE(stack->count(), before + 1);
        panel->label_size_combo->setCurrentIndex(4);
        QCOMPARE(number->label_size_level(), 4);
        panel->label_arrow_combo->setCurrentIndex(panel->label_arrow_combo->findData("line"));
        QCOMPARE(number->arrow_style(), QString("line"));
        // Undo restores the number and the panel shows it.
        stack->undo();
        QCOMPARE(number->arrow_style(), QString("single"));
        QCOMPARE(panel->label_arrow_combo->currentData().toString(), QString("single"));
        // An empty label ended folds the part away.
        number->label()->clearFocus();
        QApplication::processEvents();
        QVERIFY(!panel->label_section_visible());
        // The choices are the next number's style.
        QVERIFY(config_->get_setting("number", "label_outline").toBool());
        click(window, Qt::LeftButton, QPoint(200, 160));
        click(window, Qt::LeftButton, QPoint(200, 160));
        NumberItem *next = nullptr;
        for (auto *item : window->scene->items())
            if (auto *candidate = dynamic_cast<NumberItem *>(item); candidate && candidate != number) next = candidate;
        QVERIFY(next);
        QVERIFY(next->label_outline());
        QCOMPARE(next->label_size_level(), 4);
        QCOMPARE(next->arrow_style(), QString("line"));
    }

    // ---- Keyboard actions of the capture window ----

    // The magnifier's keys: zoom, cycle the colour format, copy the colour; arrows nudge the pointer.
    void magnifierAndPointerKeys() {
        const auto bindings = load_inapp_bindings();
        const auto press = [&bindings](ScreenshotWindow *window, const QString &key) {
            const auto binding = bindings.value(key);
            QTest::keyClick(window, Qt::Key(binding.first), binding.second);
        };
        auto *window = open();
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(120, 100), Qt::NoButton);
        auto *magnifier = window->magnifier_overlay;
        QVERIFY(magnifier && magnifier->cursor_scene_pos && magnifier->should_render());
        const double zoom = magnifier->get_zoom_factor();
        press(window, "inapp_zoom_in");
        QVERIFY(magnifier->get_zoom_factor() > zoom);
        press(window, "inapp_zoom_out");
        QCOMPARE(magnifier->get_zoom_factor(), zoom);
        QTest::keyClick(window, Qt::Key_Shift);
        QVERIFY(window->session_active());
        QCursor::setPos(300, 300);
        QTest::keyClick(window, Qt::Key_Left);
        QVERIFY(QCursor::pos() != QPoint(300, 300));
        // C copies the colour under the pointer and ends the capture; the marker tells the clipboard history it is a colour.
        QTest::keyClick(window, Qt::Key_C);
        QVERIFY(!window->session_active());
        QVERIFY(wait_for_clipboard_writes(10.0));
        const QMimeData *copied = QApplication::clipboard()->mimeData();
        QVERIFY(copied && !copied->text().isEmpty());
        QVERIFY(copied->hasFormat(QString("application/x-qt-windows-mime;value=\"%1\"").arg(QLatin1String(jb_clipboard_color_marker_format()))));
    }

    // Each zoom step changes the sample size; a level reads as the largest zoom showing it.
    void magnifierZoomStepsAlwaysChangeThePicture() {
        QCOMPARE(config_->get_magnifier_zoom_min(), 2.0);
        QCOMPARE(config_->get_magnifier_zoom_max(), 10.0);
        const QList<QPair<double, int>> levels = {{2.0, 25}, {2.25, 21}, {2.5, 19}, {3.0, 17}, {3.25, 15},
                                                  {4.0, 13}, {4.75, 11}, {6.0, 9}, {8.0, 7}, {10.0, 5}};
        // A zoom saved by an older version opens on its level.
        config_->set_magnifier_zoom(3.5);
        auto *window = open();
        send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(120, 100), Qt::NoButton);
        auto *magnifier = window->magnifier_overlay;
        QCOMPARE(magnifier->get_zoom_factor(), 4.0);
        while (magnifier->get_zoom_factor() > 2.0) magnifier->adjust_zoom(-1);
        for (int i = 0; i < levels.size(); ++i) {
            if (i > 0) magnifier->adjust_zoom(1);
            QCOMPARE(magnifier->get_zoom_factor(), levels[i].first);
            QCOMPARE(magnifier->sample_size(), levels[i].second);
            QCOMPARE(config_->get_magnifier_zoom(), levels[i].first);
        }
        magnifier->adjust_zoom(1);
        QCOMPARE(magnifier->get_zoom_factor(), 10.0);
        for (int i = levels.size() - 2; i >= 0; --i) {
            magnifier->adjust_zoom(-1);
            QCOMPARE(magnifier->get_zoom_factor(), levels[i].first);
        }
        magnifier->adjust_zoom(-1);
        QCOMPARE(magnifier->get_zoom_factor(), 2.0);
        window->cleanup_and_close();
    }

    // With the pointer on the selection's left edge, the cells left of the centre pixel are dimmed
    // and the border lies on the boundary between them; off, the magnified pixels stay as captured.
    void magnifierShowsTheSelectionEdge() {
        const QColor captured(Qt::blue);
        const auto mask = get_theme().mask_color();
        const auto blend = [&](int channel, int over) { return static_cast<int>(python_round(channel + (over - channel) * mask.alphaF())); };
        const QColor dimmed(blend(captured.red(), mask.red()), blend(captured.green(), mask.green()), blend(captured.blue(), mask.blue()));
        const auto close_to = [](const QColor &a, const QColor &b) {
            return std::abs(a.red() - b.red()) <= 2 && std::abs(a.green() - b.green()) <= 2 && std::abs(a.blue() - b.blue()) <= 2;
        };
        for (const bool shown : {true, false}) {
            config_->set_app_setting("magnifier_grid", false);
            config_->set_app_setting("magnifier_selection", shown);
            auto *window = open();
            auto *magnifier = window->magnifier_overlay;
            // No selection yet: the whole capture is masked, the magnifier is not.
            send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(120, 100), Qt::NoButton);
            QVERIFY(magnifier->should_render());
            const int cells = magnifier->sample_size();
            const double cell = static_cast<double>(magnifier->width()) / cells;
            const int row_y = static_cast<int>(MagnifierOverlay::BASE_MAG_HEIGHT * scale_factor() / 2 + 2.5 * cell);
            const auto at_cell = [&](const QImage &image, double column) { return image.pixelColor(static_cast<int>(column * cell), row_y); };
            QVERIFY(close_to(at_cell(magnifier->grab().toImage(), cells / 2 - 2.5), captured));

            drag(window, QPoint(50, 40), QPoint(249, 189));
            const int left = static_cast<int>(window->scene->selection_model->rect().left());
            send_mouse(window, QEvent::MouseMove, Qt::NoButton, QPoint(left, 100), Qt::NoButton);
            QVERIFY(magnifier->should_render());
            const auto image = magnifier->grab().toImage();
            // The centre cell is column `left`, the first one inside.
            QVERIFY(close_to(at_cell(image, cells / 2 + 1.5), captured));
            QVERIFY(close_to(at_cell(image, cells / 2 - 1.5), shown ? dimmed : captured));
            const int boundary = static_cast<int>(python_round(cells / 2 * cell));
            QCOMPARE(image.pixelColor(boundary, row_y) == get_theme().theme_color(), shown);
            QVERIFY(close_to(image.pixelColor(boundary - 1, row_y), shown ? dimmed : captured));
            window->cleanup_and_close();
        }
    }

    // At every zoom and toolbar scale, with or without the grid and right up to the capture's
    // corners, both crosshair lines run through the middle of the pointed pixel's square cell.
    void magnifierCrosshairCrossesTheMiddleOfThePointedPixel() {
        QImage unique(W, H, QImage::Format_RGB32);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) unique.setPixel(x, y, qRgb(x & 0xFF, y & 0xFF, ((x >> 8) << 4) | (y >> 8)));
        const auto restore = qScopeGuard([] { get_ui_scale().set_percent(100); });
        QStringList off;
        for (const int percent : {100, 125, 150}) {
            get_ui_scale().set_percent(percent);
            const QRect mag(0, 0, scaled(MagnifierOverlay::BASE_MAG_WIDTH), scaled(MagnifierOverlay::BASE_MAG_HEIGHT));
            // A 2 px line drawn on a whole pixel covers the pixels either side of that edge.
            const QPointF line(mag.width() / 2, mag.height() / 2);
            for (const bool grid : {false, true}) {
                config_->set_app_setting("magnifier_grid", grid);
                const double zoom_min = config_->get_magnifier_zoom_min(), zoom_max = config_->get_magnifier_zoom_max();
                for (double zoom = zoom_min; zoom <= zoom_max + 1e-9; zoom += 0.25) {
                    config_->set_magnifier_zoom(zoom);
                    auto *window = open();
                    auto *magnifier = window->magnifier_overlay;
                    for (const QPoint pointer : {QPoint(120, 100), QPoint(0, 0), QPoint(W - 1, H - 1)}) {
                        send_mouse(window, QEvent::MouseMove, Qt::NoButton, pointer, Qt::NoButton);
                        QVERIFY(magnifier->should_render());
                        magnifier->set_sample_image(unique, QRectF(0, 0, W, H));
                        const auto image = magnifier->grab().toImage();
                        // The cell's extent from the pixels the crosshair and grid leave visible.
                        const QRgb pointed = unique.pixel(pointer);
                        QRect cell;
                        for (int y = mag.top(); y <= mag.bottom(); ++y)
                            for (int x = mag.left(); x <= mag.right(); ++x)
                                if (image.pixel(x, y) == pointed) cell |= QRect(x, y, 1, 1);
                        const QPointF middle(cell.left() + cell.width() / 2.0, cell.top() + cell.height() / 2.0);
                        const double dx = (line.x() - middle.x()) / cell.width(), dy = (line.y() - middle.y()) / cell.height();
                        if (cell.isEmpty() || std::abs(dx) > 0.1 || std::abs(dy) > 0.1 || std::abs(cell.width() - cell.height()) > 1)
                            off.append(QString("%1% %2x grid=%3 at (%4, %5): cell %6x%7, off by %8 / %9 of a cell")
                                           .arg(percent).arg(zoom).arg(grid).arg(pointer.x()).arg(pointer.y())
                                           .arg(cell.width()).arg(cell.height()).arg(dx, 0, 'f', 2).arg(dy, 0, 'f', 2));
                    }
                }
            }
        }
        QVERIFY2(off.isEmpty(), qPrintable("\n" + off.join('\n')));
    }

    // Confirm, translate and recognize keys act only on a confirmed selection.
    void confirmTranslateAndRecognizeKeys() {
        const auto bindings = load_inapp_bindings();
        const auto press = [&bindings](ScreenshotWindow *window, const QString &key) {
            const auto binding = bindings.value(key);
            QTest::keyClick(window, Qt::Key(binding.first), binding.second);
        };
        auto *window = open();
        press(window, "inapp_confirm");
        QVERIFY(window->session_active());
        window->cleanup_and_close();
        window = open_with_selection();
        press(window, "inapp_confirm");
        QVERIFY(!window->session_active());
        QVERIFY(wait_for_clipboard_writes(10.0));
        window = open_with_selection();
        QSignalSpy recognize(window->toolbar, &Toolbar::text_recognize_clicked);
        press(window, "inapp_text_recognize");
        QCOMPARE(recognize.size(), 1);
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<TextRecognitionWindow *>(widget)) widget->close();
        config_->set_translation_provider("deepl");
        window = open_with_selection();
        QSignalSpy translate(window->toolbar, &Toolbar::screenshot_translate_clicked);
        press(window, "inapp_translate");
        QCOMPARE(translate.size(), 1);
        TranslationManager::cleanup();
    }

    // Ctrl+S opens the save window; Ctrl+Shift+S writes into the save folder with auto-save off, reports the
    // file and asks nothing. Without a confirmed selection neither key is taken.
    void saveKeysSaveWithAndWithoutTheDialog() {
        QCOMPARE(config_->get_inapp_shortcut("inapp_save"), QString("ctrl+s"));
        QCOMPARE(config_->get_inapp_shortcut("inapp_quick_save"), QString("ctrl+shift+s"));
        const auto bindings = load_inapp_bindings();
        const auto press = [&bindings](ScreenshotWindow *window, const QString &key) {
            const auto binding = bindings.value(key);
            QTest::keyClick(window, Qt::Key(binding.first), binding.second);
        };
        auto *window = open();
        press(window, "inapp_save");
        press(window, "inapp_quick_save");
        QVERIFY(window->session_active());
        QVERIFY(saved_files().isEmpty());

        QTemporaryDir out;
        window = open_with_selection();
        {
            SaveDialogAnswerer answer(out.filePath("keyed.png"));
            press(window, "inapp_save");
            QVERIFY(!window->session_active());
            QTRY_VERIFY(answer.answered);
        }
        QTRY_VERIFY(QFileInfo::exists(out.filePath("keyed.png")));
        QVERIFY(saved_files().isEmpty());

        // A held-down key repeats; the repeats do nothing.
        window = open_with_selection();
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier, QString(), true);
        QApplication::sendEvent(window, &repeat);
        QVERIFY(window->session_active());
        QVERIFY(saved_files().isEmpty());

        // Toasts of earlier quick saves may still be fading out.
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<Toast *>(widget)) widget->close();
        press(window, "inapp_quick_save");
        QVERIFY(!window->session_active());
        QCOMPARE(saved_files().size(), 1);
        QCOMPARE(QImage(QDir(dir_.filePath("captures")).filePath(saved_files().first())).size(), QSize(200, 150));
        auto *toast = visible_window<Toast>();
        QVERIFY(toast);
        // Offscreen fonts measure wide, so the tail may be elided; what shows must still start naming the file.
        QString shown = toast->label->text();
        shown.remove(QChar(0x2026));
        const QString full = "Saved: " + saved_files().first();
        QVERIFY2(full.startsWith(shown) && shown.size() > QString("Saved: ").size(), qPrintable(toast->label->text()));
        QVERIFY(!QApplication::activeModalWidget());
    }

    // The quick-save button sits beside save, folded into "..." by default, and saves like the key.
    void quickSaveButtonIsFoldedAndSavesToTheFolder() {
        auto *window = open_with_selection();
        auto *toolbar = window->toolbar;
        QVERIFY(toolbar->save_btn->parentWidget() == toolbar && toolbar->save_btn->isVisible());
        QVERIFY(toolbar->quick_save_btn->parentWidget() != toolbar || toolbar->quick_save_btn->isHidden());
        QCOMPARE(toolbar_layout::SCREENSHOT.default_mode("quick_save"), toolbar_layout::MORE);
        QCOMPARE(toolbar_layout::default_order().indexOf("quick_save"), toolbar_layout::default_order().indexOf("save") + 1);
        QVERIFY(!toolbar->quick_save_btn->icon().isNull());
        toolbar->quick_save_btn->click();
        QVERIFY(!window->session_active());
        QCOMPARE(saved_files().size(), 1);
    }

    // The upload button is folded into "..." by default, beside quick save. With no default target the button and
    // the key only say so: the capture stays.
    void theUploadButtonIsFoldedAndAsksForATargetFirst() {
        namespace tl = toolbar_layout;
        QCOMPARE(tl::SCREENSHOT.default_mode("upload"), tl::MORE);
        QCOMPARE(tl::PIN.default_mode("upload"), tl::MORE);
        QCOMPARE(tl::default_order().indexOf("upload"), tl::default_order().indexOf("quick_save") + 1);
        QCOMPARE(tl::PIN.order.indexOf("upload"), tl::PIN.order.indexOf("quick_save") + 1);
        config_->set_inapp_shortcut("inapp_upload", "ctrl+u");
        const auto close_toasts = [] {
            for (auto *widget : QApplication::topLevelWidgets())
                if (qobject_cast<Toast *>(widget)) widget->close();
        };
        const auto asks = [&] {
            auto *toast = visible_window<Toast>();
            if (!toast) return false;
            // Offscreen fonts measure wide, so the tail may be elided.
            QString shown = toast->label->text();
            shown.remove(QChar(0x2026));
            return QString(i18n_tr("Add an upload target in Settings first", "CloudUpload")).startsWith(shown) && shown.size() > 8;
        };
        auto *window = open_with_selection();
        auto *toolbar = window->toolbar;
        QVERIFY(toolbar->upload_btn->parentWidget() != toolbar || toolbar->upload_btn->isHidden());
        QVERIFY(!toolbar->upload_btn->icon().isNull());
        close_toasts();
        toolbar->upload_btn->click();
        QVERIFY(window->session_active());
        QVERIFY(asks());
        close_toasts();
        const auto binding = load_inapp_bindings().value("inapp_upload");
        QCOMPARE(binding.first, int(Qt::Key_U));
        QTest::keyClick(window, Qt::Key(binding.first), binding.second);
        QVERIFY(window->session_active());
        QVERIFY(asks());
        QVERIFY(saved_files().isEmpty());
        // Without a selection the key is not taken.
        close_toasts();
        window = open();
        QTest::keyClick(window, Qt::Key(binding.first), binding.second);
        QVERIFY(window->session_active());
        QVERIFY(!visible_window<Toast>());
        config_->set_inapp_shortcut("inapp_upload", "");
    }

    // An upload ends the capture and saves it as any capture is saved; the unreachable address makes the upload
    // itself fail, which opens its warning.
    void anUploadClosesTheCaptureAndAutoSavesIt() {
        upload::Target target;
        target.id = "t1";
        target.name = "Closed port";
        target.endpoint = "http://127.0.0.1:1";
        target.region = "us-east-1";
        target.bucket = "b";
        target.access_key_id = "AKID";
        target.secret_access_key = "secret";
        config_->set_upload_targets(upload::serialize_targets({target}));
        config_->set_upload_default_target("t1");
        config_->set_screenshot_save_enabled(true);
        auto *window = open_with_selection();
        window->toolbar->upload_btn->click();
        QVERIFY(!window->session_active());
        QTRY_COMPARE(saved_files().size(), 1);
        QDialog *warning = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((warning = visible_window<QDialog>()), 10000);
        auto *message = qobject_cast<StandardDialog *>(warning);
        QVERIFY(message);
        QVERIFY(message->label->text().contains(i18n_tr("Upload failed: network error", "CloudUpload")));
        // The file is there, so the clipboard is left alone.
        QVERIFY(!message->label->text().contains(i18n_tr("The image was copied to the clipboard.", "CloudUpload")));
        warning->close();
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<Toast *>(widget)) widget->close();
    }

    // With auto-save off nothing else holds the capture, so a failed upload leaves it on the clipboard and says so.
    void aFailedUploadLeavesAnUnsavedCaptureOnTheClipboard() {
        upload::Target target;
        target.id = "t1";
        target.name = "Closed port";
        target.endpoint = "http://127.0.0.1:1";
        target.region = "us-east-1";
        target.bucket = "b";
        target.access_key_id = "AKID";
        target.secret_access_key = "secret";
        config_->set_upload_targets(upload::serialize_targets({target}));
        config_->set_upload_default_target("t1");
        config_->set_screenshot_save_enabled(false);
        auto *window = open_with_selection();
        const QSize selected = window->scene->selection_model->rect().size().toSize();
        clear_clipboard();
        window->toolbar->upload_btn->click();
        QVERIFY(!window->session_active());
        StandardDialog *message = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((message = visible_window<StandardDialog>()), 10000);
        QVERIFY(message->label->text().contains(i18n_tr("The image was copied to the clipboard.", "CloudUpload")));
        QCOMPARE(clipboard_bitmap_size(), selected);
        QVERIFY(saved_files().isEmpty());
        message->close();
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<Toast *>(widget)) widget->close();
    }

    // A host for the external pen latency measurement: with JIETUBA_CANVAS_BENCH=<base path> it opens a
    // capture over the primary screen on a dark image, or with JIETUBA_CANVAS_BENCH_TARGET a pin ("pin"),
    // the GIF drawing layer ("gif") or the screen annotation ("annotation") over a dark backdrop, with a
    // red 6 px pen ready, writes <base>.ready and stays until <base>.quit exists. It runs a real event
    // loop as the application does; JIETUBA_CANVAS_BENCH_LOOP=qwait waits in QTest::qWaitFor instead,
    // which sleeps 10 ms between passes and so adds up to 30 ms to every drag.
    void latencyBenchHold() {
        const QString base = qEnvironmentVariable("JIETUBA_CANVAS_BENCH");
        if (base.isEmpty()) QSKIP("benchmark host only");
        config_->update_settings("pen", {{"color", "#ff0000"}, {"stroke_width", 6}, {"opacity", 1.0}});
        const QRect screen = QGuiApplication::primaryScreen()->geometry();
        const auto dark = [](const QSize &size) {
            QImage image(size, QImage::Format_ARGB32);
            image.fill(QColor(0x30, 0x30, 0x30));
            return image;
        };
        const QString target = qEnvironmentVariable("JIETUBA_CANVAS_BENCH_TARGET", "capture");
        std::unique_ptr<QWidget> backdrop;
        QPointer<PinWindow> pin;
        std::unique_ptr<GifDrawingView> layer;
        std::unique_ptr<ScreenAnnotation> annotation;
        ToolController *tools = nullptr;
        if (target != "capture") {
            // The latency tool takes the rightmost red on its rows across the whole screen.
            backdrop = std::make_unique<QWidget>(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
            QPalette palette;
            palette.setColor(QPalette::Window, QColor(0x30, 0x30, 0x30));
            backdrop->setPalette(palette);
            backdrop->setAutoFillBackground(true);
            backdrop->setGeometry(screen);
            backdrop->show();
        }
        if (target == "pin") {
            pin = new PinWindow(dark(QSize(2100, 400)), screen.topLeft() + QPoint(200, 280), config_);
            QVERIFY(pin->canvas->activate_tool("pen"));
            tools = pin->canvas->tool_controller;
        } else if (target == "gif") {
            layer = std::make_unique<GifDrawingView>(screen, false);
            layer->show();
            layer->activate_tool("pen");
            QVERIFY(!layer->passthrough());
            tools = layer->scene_obj()->tool_controller.get();
        } else if (target == "annotation") {
            annotation = std::make_unique<ScreenAnnotation>();
            annotation->start();
            annotation->select_tool("pen");
            QVERIFY(annotation->view());
            tools = annotation->view()->scene_obj()->tool_controller.get();
        } else {
            window_ = new ScreenshotWindow(config_, dark(screen.size()), QRectF(screen));
            QApplication::processEvents();
            drag(window_, QPoint(100, 100), QPoint(screen.width() - 100, 1000));
            QVERIFY(window_->scene->selection_model->is_confirmed());
            window_->toolbar->select_tool("pen");
            tools = window_->scene->tool_controller.get();
        }
        QCOMPARE(tools->current_tool_id(), QString("pen"));
        QCOMPARE(tools->ctx.color, QColor("#ff0000"));
        QFile ready(base + ".ready");
        QVERIFY(ready.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ready.write(QByteArray::number(static_cast<qulonglong>(QCoreApplication::applicationPid())));
        ready.close();
        const auto quit = [&base] { return QFile::exists(base + ".quit"); };
        if (qEnvironmentVariable("JIETUBA_CANVAS_BENCH_LOOP") == "qwait") {
            QVERIFY(QTest::qWaitFor(quit, 4 * 60 * 60 * 1000));
        } else {
            QEventLoop loop;
            QTimer poll;
            connect(&poll, &QTimer::timeout, &loop, [&] {
                if (quit()) loop.quit();
            });
            poll.start(200);
            loop.exec();
        }
        if (pin) pin->close();
        if (annotation) annotation->stop();
    }
};

QTEST_MAIN(ScreenshotWindowTests)
#include "test_screenshot_window.moc"
