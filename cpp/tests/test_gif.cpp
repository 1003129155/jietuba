#include "camera_video.h"
#include "recycle_bin_stub.h"
#include "capture/capture_service.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/line_item.h"
#include "canvas/scene.h"
#include "gif/camera_bubble.h"
#include "gif/composer.h"
#include "gif/drawing_view.h"
#include "gif/_widgets.h"
#include "gif/cursor_overlay.h"
#include "gif/frame_recorder.h"
#include "gif/gifrecorder.h"
#include "gif/gif_playback.h"
#include "gif/playback_toolbar.h"
#include "gif/record_toolbar.h"
#include "gif/record_window.h"
#include "gif/recording_settings.h"
#include "gif/video_settings.h"
#include "gif/video_recorder.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "tools/controller.h"
#include "canvas/items/arrow_item.h"
#include "canvas/smart_edit_controller.h"
#include "gif/overlay.h"
#include "tools/arrow_settings_panel.h"
#include "tools/paint_settings_panel.h"
#include "tools/shape_settings_panel.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "tools/text_settings_panel.h"
#include "ui/toast.h"
#include "video/camera_worker.h"
#include "video/player_worker.h"
#include "video/worker.h"
#include "ui/color_picker_dialog.h"
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QMenu>
#include <QImageReader>
#include <QPainter>
#include <QPointer>
#include <QScopeGuard>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QClipboard>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QMimeData>
#include <QScreen>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTest>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

using namespace jietuba;

namespace {
RecordingOptions silent_options() {
    RecordingOptions options;
    options.fps = 30;
    options.system_audio = false;
    return options;
}

QStringList real_worker() { return {QStringLiteral(JIETUBA_APP_PATH), "--video-recorder-worker"}; }

// A topmost window with a bar sweeping across it, so every recorded frame differs.
class AnimatedWindow : public QWidget {
public:
    AnimatedWindow() : QWidget(nullptr, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool) {
        setAttribute(Qt::WA_ShowWithoutActivating);
        connect(&timer_, &QTimer::timeout, this, [this] {
            step_ = (step_ + 7) % std::max(1, width());
            repaint();
        });
        timer_.start(30);
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(240, 240, 240));
        painter.fillRect(step_, 0, 24, height(), QColor(30, 90, 200));
    }
private:
    QTimer timer_;
    int step_ = 0;
};

// The visible top-level widget of type T.
template <typename T>
T *visible_top_level() {
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *typed = qobject_cast<T *>(widget); typed && typed->isVisible()) return typed;
    return nullptr;
}

QPushButton *button_with_tooltip(QWidget *parent, const char *tooltip) {
    for (auto *button : parent->findChildren<QPushButton *>())
        if (button->toolTip() == QString::fromUtf8(tooltip) && button->isVisible()) return button;
    return nullptr;
}

QRect centred_rect(const QSize &size) {
    const auto available = QGuiApplication::primaryScreen()->availableGeometry();
    return QRect(available.center() - QPoint(size.width() / 2, size.height() / 2), size);
}

bool is_above(const QWidget *upper, const QWidget *lower) {
    for (HWND at = GetWindow(HWND(lower->winId()), GW_HWNDPREV); at; at = GetWindow(at, GW_HWNDPREV))
        if (at == HWND(upper->winId())) return true;
    return false;
}

// A magenta picture in place of a camera; it is read as fast as it is drawn.
class CameraFile {
public:
    explicit CameraFile(int frames) {
        QImage picture(64, 48, QImage::Format_BGR888);
        picture.fill(Qt::magenta);
        QFile file(path());
        if (file.open(QIODevice::WriteOnly)) file.write(video_of(picture, frames));
    }
    QString path() const { return dir_.filePath("camera.avi"); }
private:
    QTemporaryDir dir_;
};

bool shows_camera(QWidget *bubble) {
    const QColor middle = bubble->grab().toImage().pixelColor(bubble->rect().center());
    return middle.red() > 200 && middle.green() < 60 && middle.blue() > 200;
}

// Clicks a button that pops up a menu and triggers the entry with this text.
// Answers the next save dialog with dir/name, typed like a person would: selectFile is reset when the
// dialog finishes showing. Never left waiting for a person: an unanswered dialog is cancelled.
class SaveDialogAnswer {
public:
    SaveDialogAnswer(const QString &dir, const QString &name) {
        QObject::connect(&answer_, &QTimer::timeout, &answer_, [this, dir, name] {
            auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            auto *edit = dialog ? dialog->findChild<QLineEdit *>("fileNameEdit") : nullptr;
            if (!edit || !dialog->isVisible()) return;
            answer_.stop();
            dialog->setDirectory(dir);
            edit->setText(name);
            static_cast<QDialog *>(dialog)->accept();
        });
        answer_.start(50);
        guard_.setSingleShot(true);
        QObject::connect(&guard_, &QTimer::timeout, &guard_, [] {
            if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) dialog->reject();
        });
        guard_.start(10000);
    }
private:
    QTimer answer_;
    QTimer guard_;
};

bool pick_from_menu(QPushButton *button, const QString &text) {
    if (!button) return false;
    button->click();
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    if (!menu) return false;
    for (auto *action : menu->actions()) {
        // A detail such as the size of a minute follows a tab.
        if (action->text().section('\t', 0, 0) == text) {
            action->trigger();
            menu->close();
            return true;
        }
    }
    menu->close();
    return false;
}

template <typename T>
T *visible_child(QWidget *parent) {
    for (auto *child : parent->findChildren<T *>())
        if (child->isVisible()) return child;
    return nullptr;
}

void send_mouse(QWidget *target, QEvent::Type type, const QPoint &global, Qt::MouseButtons buttons) {
    QMouseEvent event(type, QPointF(target->mapFromGlobal(global)), QPointF(global), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
    QApplication::sendEvent(target, &event);
}

GifDrawingView *drawing_view() {
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *view = qobject_cast<GifDrawingView *>(widget); view && view->isVisible()) return view;
    return nullptr;
}
}

// Records the URLs the application asks the desktop to open.
class UrlCatcher : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void open(const QUrl &url) { urls << url; }
};

class GifTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir settings_dir_;
    QSettings *settings_ = nullptr;
    std::unique_ptr<RecycleBin> bin_;
private slots:
    void initTestCase() {
        QVERIFY(settings_dir_.isValid());
        // The settings singleton reads a throwaway file, never the registry.
        settings_ = new QSettings(settings_dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        QCOMPARE(&get_tool_settings_manager(settings_)->settings(), settings_);
        get_tool_settings_manager()->set_screenshot_save_path(settings_dir_.path());
    }
    void cleanupTestCase() { shutdown_hdr_session(); }

    void init() { bin_ = std::make_unique<RecycleBin>(); }

    // A failed test can leave its window open; the next one must not find its toolbar.
    void cleanup() {
        if (auto window = active_gif_window()) window->close_all();
        QTRY_VERIFY_WITH_TIMEOUT(active_gif_window().isNull(), 30000);
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<QDialog *>(widget) && widget->isVisible()) widget->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        // Before the next one: each puts back what it found.
        bin_.reset();
    }

    void startRejectsMissingHelperExistingOutputAndTinyRegion() {
        QTemporaryDir dir;
        VideoRecorder missing(nullptr, {dir.filePath("missing.exe")});
        QSignalSpy missing_failed(&missing, &VideoRecorder::failed);
        QVERIFY(!missing.start(QRect(0, 0, 100, 100), dir.filePath("a.mp4"), silent_options()));
        QCOMPARE(missing_failed.at(0).at(0).toString(), QString("helper_missing"));

        VideoRecorder recorder(nullptr, real_worker());
        QSignalSpy failed(&recorder, &VideoRecorder::failed);
        QFile existing(dir.filePath("exists.mp4"));
        QVERIFY(existing.open(QIODevice::WriteOnly));
        existing.close();
        QVERIFY(!recorder.start(QRect(0, 0, 100, 100), existing.fileName(), silent_options()));
        QCOMPARE(failed.at(0).at(0).toString(), QString("output_exists"));
        QVERIFY(!recorder.start(QRect(0, 0, 3, 3), dir.filePath("tiny.mp4"), silent_options()));
        QCOMPARE(failed.at(1).at(0).toString(), QString("invalid_region"));
        QVERIFY(!recorder.active());
    }

    // Records through the real worker process: ready, pause, resume, stop, complete.
    void workerRecordsPausesAndCompletes() {
        QTemporaryDir dir;
        const QString output = dir.filePath(QString::fromUtf8("录制 测试.mp4"));
        auto &logger = get_logger();
        const auto quiet = qScopeGuard([&logger, level = logger.min_level] {
            logger.close();
            logger.set_level(level);
        });
        logger.setup(true, dir.filePath("logs"));
        logger.set_level(LogLevel::Info);
        // Watched for coverage, a program takes longer to start the first time than the recorder waits.
        QProcess::execute(real_worker().first(), real_worker().mid(1));
        VideoRecorder recorder(nullptr, real_worker());
        QSignalSpy ready(&recorder, &VideoRecorder::ready);
        QSignalSpy paused(&recorder, &VideoRecorder::paused_changed);
        QSignalSpy completed(&recorder, &VideoRecorder::completed);
        QSignalSpy failed(&recorder, &VideoRecorder::failed);
        QSignalSpy finished(&recorder, &VideoRecorder::finished);
        QVERIFY(recorder.start(QRect(40, 40, 322, 242), output, silent_options()));
        QVERIFY(ready.wait(30000) || !failed.isEmpty());
        if (!failed.isEmpty() && failed.at(0).at(0).toString() == "capture") QSKIP("No capture device here.");
        QVERIFY2(failed.isEmpty(), qPrintable(failed.isEmpty() ? QString() : failed.at(0).at(1).toString()));
        QTest::qWait(400);
        QVERIFY(recorder.pause(true));
        QVERIFY(paused.wait(5000));
        QCOMPARE(paused.at(0).at(0).toBool(), true);
        QVERIFY(recorder.pause(false));
        QVERIFY(paused.wait(5000));
        QCOMPARE(paused.at(1).at(0).toBool(), false);
        QTest::qWait(300);
        recorder.stop();
        QVERIFY(finished.wait(30000));
        QVERIFY2(failed.isEmpty(), qPrintable(failed.isEmpty() ? QString() : failed.at(0).at(1).toString()));
        QCOMPARE(completed.size(), 1);
        QCOMPARE(QFileInfo(completed.at(0).at(0).toString()).absoluteFilePath(), QFileInfo(output).absoluteFilePath());
        QVERIFY(QFileInfo(output).size() > 0);
        QVERIFY(!recorder.active());
        // What the recorder process reported ends up in the log.
        const QString reported = recorder.stderr_tail().trimmed().section('\n', 0, 0).trimmed();
#ifdef _WIN32
        QVERIFY(!reported.isEmpty());
#endif
        QFile log(logger.log_file_path());
        QVERIFY(log.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(log.readAll()).contains(reported));
    }

    // The settings panels are windows of their own, without a parent; they go with the toolbar.
    void settingsPanelsGoWithTheToolbar() {
        QList<QPointer<QWidget>> panels;
        {
            RecordToolbar toolbar;
            for (QWidget *panel : std::initializer_list<QWidget *>{toolbar.paint_panel, toolbar.shape_panel, toolbar.arrow_panel, toolbar.text_panel})
                panels.append(panel);
        }
        QCOMPARE(panels.size(), 4);
        for (const auto &panel : panels) QVERIFY(!panel);
    }

    // Only windows over the recording area are left out, and only with the setting on; moving
    // the toolbar or changing the area decides again.
    void toolbarWindowsLeaveCapturesOnlyOverTheRecordingArea() {
        auto *config = get_tool_settings_manager();
        const bool saved = config->get_recording_hide_toolbar_in_captures();
        const auto restore = qScopeGuard([config, saved] { config->set_recording_hide_toolbar_in_captures(saved); });
        const auto affinity = [](QWidget *window) {
            DWORD value = 0xFFFF;
            GetWindowDisplayAffinity(reinterpret_cast<HWND>(window->winId()), &value);
            return value;
        };
        const DWORD left_out = WDA_EXCLUDEFROMCAPTURE, captured = WDA_NONE;
        const QRect screen = QGuiApplication::primaryScreen()->availableGeometry();
        const QRect small_area(screen.center(), QSize(200, 150));
        config->set_recording_hide_toolbar_in_captures(true);
        {
            RecordToolbar toolbar;
            toolbar.move(screen.topLeft() + QPoint(40, 40));
            toolbar.set_record_rect(small_area);
            toolbar.show();
            QVERIFY(QTest::qWaitForWindowExposed(&toolbar));
            QCOMPARE(affinity(&toolbar), captured);
            toolbar.move(small_area.topLeft());
            QCOMPARE(affinity(&toolbar), left_out);
            toolbar.move(screen.topLeft() + QPoint(40, 40));
            QCOMPARE(affinity(&toolbar), captured);
            // A full-screen area covers the toolbar where it is.
            toolbar.set_record_rect(screen);
            QCOMPARE(affinity(&toolbar), left_out);
            toolbar.paint_panel->move(screen.topLeft() + QPoint(40, 120));
            toolbar.paint_panel->show();
            QCOMPARE(affinity(toolbar.paint_panel), left_out);
            QMenu menu;
            menu.addAction("x");
            popup_menu(&menu, &toolbar);
            QCOMPARE(affinity(&menu), left_out);
            menu.close();
        }
        config->set_recording_hide_toolbar_in_captures(false);
        RecordToolbar toolbar;
        toolbar.set_record_rect(screen);
        toolbar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&toolbar));
        QCOMPARE(affinity(&toolbar), captured);
        QMenu menu;
        menu.addAction("x");
        popup_menu(&menu, &toolbar);
        QCOMPARE(affinity(&menu), captured);
        menu.close();
    }

    // The window hands its capture session back when closed, and clears the global pointer.
    void recordWindowClosesAndClearsItself() {
        get_tool_settings_manager()->set_app_setting("recording_format", "gif");
        auto *window = new GifRecordWindow(QRect(60, 60, 240, 160));
        active_gif_window() = window;
        QVERIFY(window->overlay_visible());
        QVERIFY(!window->video_busy());
        QSignalSpy closed(window, &GifRecordWindow::closed);
        QSignalSpy destroyed(window, &QObject::destroyed);
        window->close_all();
        QCOMPARE(closed.size(), 1);
        QVERIFY(active_gif_window().isNull());
        QVERIFY(destroyed.wait(5000));
        // The session comes back in the background; captures work again once it has.
        QString last_error;
        const auto session_back = [&last_error] {
            try {
                return grab_region_hdr(QRect(0, 0, 32, 32)).size() == QSize(32, 32);
            } catch (const std::exception &e) {
                last_error = QString::fromUtf8(e.what());
                return false;
            }
        };
        QTRY_VERIFY2_WITH_TIMEOUT(session_back(), qPrintable(last_error), 10000);
    }

    // The background stop outlives the recorder: the window may close and delete it meanwhile.
    void backgroundStopOutlivesTheRecorder() {
        auto *recorder = new FrameRecorder;
        recorder->set_fps(15);
        recorder->set_rect(QRect(100, 100, 202, 122));
        recorder->start();
        QTest::qWait(300);
        const auto store = recorder->store();
        QVERIFY(store);
        recorder->stop_async();
        const auto released = recorder->release();
        delete recorder;
        if (released.valid()) released.wait();
        QTRY_COMPARE_WITH_TIMEOUT(store->state(), gifrecorder::STATE_STOPPED, 5000);
        QVERIFY(store->frame_count() > 0);
    }

    // The whole GIF path: record a moving picture, stop into playback, export and copy.
    void recordingEndsInPlaybackAndExportsAGif() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "gif");
        config->set_app_setting("recording_delay", 0);
        const auto available = QGuiApplication::primaryScreen()->availableGeometry();
        const QRect rect(available.center() - QPoint(160, 100), QSize(320, 200));
        AnimatedWindow page;
        page.setGeometry(rect);
        page.show();
        QTest::qWait(100);
        auto *window = new GifRecordWindow(rect);
        active_gif_window() = window;
        QSignalSpy closed(window, &GifRecordWindow::closed);
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        auto *record = button_with_tooltip(toolbar, "开始录制");
        QVERIFY(record);
        record->click();
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "停止录制"), 3000);
        QTest::qWait(1000);
        button_with_tooltip(toolbar, "停止录制")->click();
        PlaybackToolbar *playback = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((playback = visible_top_level<PlaybackToolbar>()), 10000);
        const auto [first, last] = playback->get_trim_range();
        QCOMPARE(first, 0);
        QVERIFY2(last >= 5, qPrintable(QString::number(last)));
        const auto before = QDir(settings_dir_.path()).entryList({"*.gif"});
        auto *copy = button_with_tooltip(playback, "复制到剪贴板");
        QVERIFY(copy);
        // A regular file in place of the output directory makes the first export fail.
        {
            QTemporaryFile blocked(settings_dir_.filePath("blocked-XXXXXX"));
            QVERIFY(blocked.open());
            const auto restore = qScopeGuard([&] { config->set_screenshot_save_path(settings_dir_.path()); });
            config->set_screenshot_save_path(blocked.fileName());
            copy->click();
            QVERIFY(window->video_busy());
            QVERIFY(!copy->isEnabled() && button_with_tooltip(playback, "取消保存"));
            QTRY_VERIFY_WITH_TIMEOUT(!window->video_busy(), 30000);
            QCOMPARE(closed.size(), 0);
            QVERIFY(copy->isEnabled() && !button_with_tooltip(playback, "取消保存"));
        }
        // No event processing between these calls: the encoder's completion is still queued.
        copy->click();
        QVERIFY(window->video_busy());
        QVERIFY(!copy->isEnabled());
        playback->copy_requested();
        playback->rerecord();
        int composers = 0;
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<ComposerProgressDialog *>(widget) && widget->isVisible()) ++composers;
        QCOMPARE(composers, 1);
        QVERIFY(playback->isVisible());
        window->close_all();
        QCOMPARE(closed.size(), 0);
        QCOMPARE(active_gif_window().data(), window);
        QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, 30000);
        const auto after = QDir(settings_dir_.path()).entryList({"*.gif"});
        QCOMPARE(after.size(), before.size() + 1);
        QString gif;
        for (const auto &name : after)
            if (!before.contains(name)) gif = QDir(settings_dir_.path()).filePath(name);
        QImageReader reader(gif);
        QVERIFY2(reader.canRead(), qPrintable(reader.errorString()));
        // The recorder insets 1 px on every side to leave the selection border out.
        QCOMPARE(reader.size(), rect.size() - QSize(2, 2));
        QVERIFY2(reader.imageCount() >= 5, qPrintable(QString::number(reader.imageCount())));
        // Frames differ: the bar moved while recording.
        const auto frame_a = reader.read();
        // The GIF reader has no jumpToImage; neighbouring frames can be equal.
        QImage frame_b;
        for (int left = reader.imageCount() - 1; left > 0; --left) frame_b = reader.read();
        QVERIFY(!frame_b.isNull());
        QVERIFY(frame_a != frame_b);
        // The clipboard holds the file and its GIF bytes.
        const auto *mime = QApplication::clipboard()->mimeData();
        QVERIFY(mime->hasFormat("image/gif") || mime->hasUrls());
        QTRY_VERIFY(active_gif_window().isNull());
    }

    // Drawing over the recording area goes through the toolbar's tools and undo.
    void drawingToolsDrawOnTheRecordingLayer() {
        get_tool_settings_manager()->set_app_setting("recording_format", "gif");
        const auto available = QGuiApplication::primaryScreen()->availableGeometry();
        const QRect rect(available.center() - QPoint(160, 100), QSize(320, 200));
        auto *window = new GifRecordWindow(rect);
        active_gif_window() = window;
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        GifDrawingView *view = nullptr;
        for (auto *widget : QApplication::allWidgets())
            if (auto *found = qobject_cast<GifDrawingView *>(widget)) view = found;
        QVERIFY(view);
        auto *rect_button = button_with_tooltip(toolbar, "矩形");
        QVERIFY(rect_button);
        rect_button->click();
        QVERIFY(rect_button->isChecked());
        QCOMPARE(view->canvas_scene->tool_controller->current_tool_id(), QString("rect"));
        const auto rects = [&] {
            int count = 0;
            for (auto *item : view->canvas_scene->items()) count += dynamic_cast<RectItem *>(item) != nullptr;
            return count;
        };
        auto *viewport = view->viewport();
        const auto send = [&](QEvent::Type type, const QPoint &pos, Qt::MouseButtons buttons) {
            QMouseEvent event(type, QPointF(pos), QPointF(viewport->mapToGlobal(pos)), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
            QApplication::sendEvent(viewport, &event);
        };
        send(QEvent::MouseButtonPress, QPoint(40, 40), Qt::LeftButton);
        send(QEvent::MouseMove, QPoint(90, 80), Qt::LeftButton);
        send(QEvent::MouseMove, QPoint(140, 120), Qt::LeftButton);
        send(QEvent::MouseButtonRelease, QPoint(140, 120), Qt::NoButton);
        QCOMPARE(rects(), 1);
        button_with_tooltip(toolbar, "撤销")->click();
        QCOMPARE(rects(), 0);
        button_with_tooltip(toolbar, "重做")->click();
        QCOMPARE(rects(), 1);
        // Undo while typing takes back the text and leaves the rectangle.
        button_with_tooltip(toolbar, "文字")->click();
        send(QEvent::MouseButtonPress, QPoint(200, 50), Qt::LeftButton);
        send(QEvent::MouseButtonRelease, QPoint(200, 50), Qt::NoButton);
        QTRY_VERIFY(view->get_active_text_item());
        auto *text = view->get_active_text_item();
        QTest::keyClicks(view, "hi");
        button_with_tooltip(toolbar, "撤销")->click();
        QVERIFY(!text->scene());
        QCOMPARE(rects(), 1);
        rect_button->click();
        // Clicking the active tool again leaves drawing; the layer lets clicks through again.
        rect_button->click();
        QVERIFY(!rect_button->isChecked());
        QCOMPARE(view->canvas_scene->tool_controller->current_tool_id(), QString("cursor"));
        QSignalSpy closed(window, &GifRecordWindow::closed);
        button_with_tooltip(toolbar, "关闭")->click();
        QCOMPARE(closed.size(), 1);
        QTRY_VERIFY(active_gif_window().isNull());
    }

    // An MP4 goes on to its playback, still where it was recorded; only what is saved stays.
    void mp4IsPlayedBackAfterRecording() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "mp4");
        config->set_app_setting("recording_delay", 0);
        silent_options().save_to_config(config);
        QTemporaryDir out;
        config->set_recording_save_location("custom");
        config->set_recording_save_path(out.path());
        const auto restore = qScopeGuard([config] {
            config->set_recording_save_location("screenshot");
            config->set_recording_save_path(QString());
            config->set_app_setting("recording_format", "gif");
        });
        const QRect rect = centred_rect(QSize(320, 200));
        AnimatedWindow page;
        page.setGeometry(rect);
        page.show();
        auto *window = new GifRecordWindow(rect);
        active_gif_window() = window;
        QSignalSpy closed(window, &GifRecordWindow::closed);
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        const auto record = [&]() -> PlaybackToolbar * {
            button_with_tooltip(toolbar, "开始录制")->click();
            if (!QTest::qWaitFor([&] { return button_with_tooltip(toolbar, "暂停录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(); }, 30000)) return nullptr;
            QTest::qWait(700);
            button_with_tooltip(toolbar, "停止录制")->click();
            return QTest::qWaitFor([] { return visible_top_level<PlaybackToolbar>() != nullptr; }, 30000) ? visible_top_level<PlaybackToolbar>() : nullptr;
        };
        const auto videos = [&out] { return QDir(out.path()).entryList({"*.mp4"}, QDir::Files); };
        auto *playback = record();
        QVERIFY(playback);
        QTRY_VERIFY(!toolbar->isVisible());
        QVERIFY(playback->isVisible());
        QVERIFY(!window->video_busy());
        QCOMPARE(videos().size(), 1);
        QVERIFY(playback->y() > rect.bottom() || playback->y() + playback->height() <= rect.top());
        QVERIFY(playback->get_trim_range().second > 300);
        // Nothing is said to be saved before it is.
        QVERIFY(!visible_top_level<Toast>());

        answer_question(false);
        button_with_tooltip(playback, "重新录制")->click();
        QCOMPARE(visible_top_level<PlaybackToolbar>(), playback);
        answer_question(false);
        button_with_tooltip(playback, "关闭")->click();
        QCOMPARE(closed.size(), 0);
        QCOMPARE(videos().size(), 1);
        answer_question(true);
        button_with_tooltip(playback, "重新录制")->click();
        QVERIFY(toolbar->isVisible());
        QVERIFY(button_with_tooltip(toolbar, "开始录制")->isEnabled());
        QTRY_VERIFY(!visible_top_level<PlaybackToolbar>());
        QTRY_COMPARE_WITH_TIMEOUT(videos().size(), 0, 10000);
        QCOMPARE(bin_->taken().size(), 1);
        QVERIFY((playback = record()));
        // Left before the toolbars have changed places, the playback goes and the recording toolbar stays.
        QVERIFY(toolbar->isVisible());
        answer_question(true);
        button_with_tooltip(playback, "重新录制")->click();
        button_with_tooltip(toolbar, "开始录制")->click();
        QTRY_VERIFY(!visible_top_level<PlaybackToolbar>());
        QVERIFY(toolbar->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "暂停录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 30000);
        QTest::qWait(400);
        QVERIFY(toolbar->isVisible());
        button_with_tooltip(toolbar, "停止录制")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window->video_busy(), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(bin_->taken().size(), 2, 10000);
        // Closing right after the end of a recording must not leave a playback behind. The user did not ask for it, so the
        // file stays.
        window->close_all();
        QCOMPARE(closed.size(), 1);
        QTest::qWait(1000);
        QVERIFY(!visible_top_level<PlaybackToolbar>());
        QCOMPARE(videos().size(), 1);
        QTRY_VERIFY(active_gif_window().isNull());
    }

    void aSavedVideoClosesTheWindowAndStays_data() {
        QTest::addColumn<QString>("action");
        QTest::addColumn<bool>("ask");
        QTest::newRow("saved") << QString::fromUtf8("保存") << false;
        QTest::newRow("folder opened") << QString::fromUtf8("打开文件夹") << false;
        QTest::newRow("saved to a place picked then") << QString::fromUtf8("保存") << true;
        QTest::newRow("thrown away") << QString::fromUtf8("关闭") << false;
    }
    void aSavedVideoClosesTheWindowAndStays() {
        QFETCH(const QString, action);
        QFETCH(const bool, ask);
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "mp4");
        config->set_app_setting("recording_delay", 0);
        silent_options().save_to_config(config);
        QTemporaryDir out;
        if (ask) {
            config->set_recording_save_location("ask");
            config->set_recording_last_dir(out.path());
        } else {
            config->set_recording_save_location("custom");
            config->set_recording_save_path(out.path());
        }
        const auto restore = qScopeGuard([config] {
            config->set_recording_save_location("screenshot");
            config->set_recording_save_path(QString());
            config->set_app_setting("recording_format", "gif");
        });
        auto *window = new GifRecordWindow(centred_rect(QSize(320, 200)));
        active_gif_window() = window;
        QSignalSpy closed(window, &GifRecordWindow::closed);
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        button_with_tooltip(toolbar, "开始录制")->click();
        // The place is asked for afterwards.
        QVERIFY(!toolbar->findChild<QFileDialog *>());
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "暂停录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 30000);
        QTest::qWait(500);
        button_with_tooltip(toolbar, "停止录制")->click();
        PlaybackToolbar *playback = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((playback = visible_top_level<PlaybackToolbar>()), 30000);
        const auto videos = [&out] { return QDir(out.path()).entryList({"*.mp4"}, QDir::Files); };
        QCOMPARE(videos().size(), 1);
        const bool kept = action != QString::fromUtf8("关闭");
        if (!kept) answer_question(true);
        UrlCatcher catcher;
        QDesktopServices::setUrlHandler("file", &catcher, "open");
        const auto unset = qScopeGuard([] { QDesktopServices::unsetUrlHandler("file"); });
        button_with_tooltip(playback, action.toUtf8().constData())->click();
        if (ask) {
            auto *dialog = playback->findChild<QFileDialog *>();
            QVERIFY(dialog && dialog->isVisible());
            QVERIFY(QFileInfo(dialog->selectedFiles().value(0)).fileName().startsWith("recording_"));
            dialog->selectFile(out.filePath("picked.mp4"));
            static_cast<QDialog *>(dialog)->accept();
        }
        QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, 10000);
        QTRY_VERIFY(active_gif_window().isNull());
        QTRY_COMPARE_WITH_TIMEOUT(bin_->taken().size(), kept ? 0 : 1, 10000);
        QCOMPARE(videos().size(), kept ? 1 : 0);
        if (ask) QCOMPARE(videos(), QStringList{"picked.mp4"});
        QCOMPARE(catcher.urls.size(), action == QString::fromUtf8("打开文件夹") ? 1 : 0);
    }

    // Asked whether to throw it away, the recording rests; it goes into the recycle bin once its file is written. Where the
    // program closes the window, the file stays.
    void closingDuringMp4FinishesTheFile_data() {
        QTest::addColumn<bool>("clicked");
        QTest::newRow("by the user") << true;
        QTest::newRow("by the program") << false;
    }
    void closingDuringMp4FinishesTheFile() {
        QFETCH(const bool, clicked);
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "mp4");
        config->set_app_setting("recording_delay", 0);
        silent_options().save_to_config(config);
        QTemporaryDir out;
        config->set_recording_save_location("custom");
        config->set_recording_save_path(out.path());
        const auto restore = qScopeGuard([config] {
            config->set_recording_save_location("screenshot");
            config->set_recording_save_path(QString());
        });
        auto *window = new GifRecordWindow(centred_rect(QSize(320, 200)));
        active_gif_window() = window;
        QSignalSpy closed(window, &GifRecordWindow::closed);
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        button_with_tooltip(toolbar, "开始录制")->click();
        QVERIFY(!toolbar->findChild<QFileDialog *>());
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "暂停录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 30000);
        QTest::qWait(400);
        if (clicked) {
            answer_question(false);
            button_with_tooltip(toolbar, "关闭")->click();
            QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "暂停录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 5000);
            QTest::qWait(200);
            answer_question(true);
            button_with_tooltip(toolbar, "关闭")->click();
            QVERIFY(!toolbar->isVisible());
        } else {
            window->close_all();
        }
        // The window stays until the worker has written the file.
        QCOMPARE(closed.size(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, 30000);
        config->set_app_setting("recording_format", "gif");
        const auto videos = QDir(out.path()).entryList({"*.mp4"}, QDir::Files);
        if (clicked) {
            QTRY_COMPARE_WITH_TIMEOUT(bin_->taken().size(), 1, 10000);
            QCOMPARE(QDir(out.path()).entryList({"*.mp4"}, QDir::Files).size(), 0);
            QVERIFY(QFileInfo(bin_->path(bin_->taken().first())).size() > 0);
            return;
        }
        QCOMPARE(videos.size(), 1);
        QVERIFY(videos.first().startsWith("recording_"));
        QVERIFY(QFileInfo(QDir(out.path()).filePath(videos.first())).size() > 0);
        QTRY_VERIFY(active_gif_window().isNull());
    }

    // Closing while the capture thread is still stopping must not crash: the continuation runs
    // later, finds no recorder, and playback never opens.
    void closingWhileTheRecordingStopsIsSafe() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "gif");
        config->set_app_setting("recording_delay", 0);
        const QRect rect = centred_rect(QSize(320, 200));
        AnimatedWindow page;
        page.setGeometry(rect);
        page.show();
        auto *window = new GifRecordWindow(rect);
        active_gif_window() = window;
        QSignalSpy closed(window, &GifRecordWindow::closed);
        QSignalSpy destroyed(window, &QObject::destroyed);
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        button_with_tooltip(toolbar, "开始录制")->click();
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "停止录制"), 3000);
        QTest::qWait(600);
        button_with_tooltip(toolbar, "停止录制")->click();
        // Straight away, before the frames have been synced back from the capture thread.
        window->close_all();
        QCOMPARE(closed.size(), 1);
        QVERIFY(destroyed.wait(5000));
        QVERIFY(active_gif_window().isNull());
        // A stop that lands after the window is gone must not open playback.
        QTest::qWait(1000);
        QVERIFY(!visible_top_level<PlaybackToolbar>());
    }

    // Told once, when the recording is over.
    void aMicrophoneLostWhileRecordingIsReportedAfterwards() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "mp4");
        config->set_app_setting("recording_delay", 0);
        silent_options().save_to_config(config);
        const auto restore = qScopeGuard([config] { config->set_app_setting("recording_format", "gif"); });
        auto *window = new GifRecordWindow(centred_rect(QSize(320, 200)));
        active_gif_window() = window;
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        const auto warnings = [] {
            QStringList texts;
            for (auto *widget : QApplication::topLevelWidgets())
                if (qobject_cast<QDialog *>(widget) && widget->isVisible())
                    for (auto *label : widget->findChildren<QLabel *>())
                        if (label->text().contains(QString::fromUtf8("秒没录到"))) texts << label->text();
            return texts;
        };
        button_with_tooltip(toolbar, "开始录制")->click();
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "停止录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 10000);
        auto *recorder = window->findChild<VideoRecorder *>();
        QVERIFY(recorder);
        emit recorder->microphone_changed(0, false, 3.4);
        QVERIFY(button_with_tooltip(toolbar, "麦克风已断开"));
        QTest::qWait(500);
        QVERIFY(warnings().isEmpty());
        button_with_tooltip(toolbar, "停止录制")->click();
        QTRY_COMPARE_WITH_TIMEOUT(warnings(), QStringList{QString::fromUtf8("录制中麦克风断开过，有 3 秒没录到。")}, 15000);
        QTest::qWait(300);
        QCOMPARE(warnings().size(), 1);
    }

    // It is recorded with the screen, is off while the recording is played, and comes back for the next one.
    void theCameraIsInTheRecording() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "gif");
        config->set_app_setting("recording_delay", 0);
        config->set_camera_size(0.5);
        const auto restore = qScopeGuard([config] { config->set_camera_size(0.22); });
        const CameraFile file(3000);
        const QRect rect = centred_rect(QSize(320, 200));
        AnimatedWindow page;
        page.setGeometry(rect);
        page.show();
        auto *window = new GifRecordWindow(rect);
        active_gif_window() = window;
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        emit toolbar->camera_selected({file.path(), "Camera"});
        auto *bubble = visible_top_level<CameraBubble>();
        QVERIFY(bubble);
        // Over the drawing layer, also once a tool has brought that forward, and under the toolbar.
        button_with_tooltip(toolbar, "矩形")->click();
        QVERIFY(is_above(bubble, drawing_view()));
        QVERIFY(is_above(toolbar, bubble));
        QTRY_VERIFY(shows_camera(bubble));
        const QPoint middle = bubble->geometry().center() - recorded_rect(rect).topLeft();
        button_with_tooltip(toolbar, "开始录制")->click();
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "暂停录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 5000);
        QTest::qWait(500);
        button_with_tooltip(toolbar, "停止录制")->click();
        PlaybackToolbar *playback = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((playback = visible_top_level<PlaybackToolbar>()), 10000);
        QTRY_VERIFY(!bubble->isVisible());
        QVERIFY(!bubble->on());
        auto *recorder = window->findChild<FrameRecorder *>();
        const auto rgb = recorder->store()->get_frame_rgb(int(recorder->frames().size()) - 1);
        const auto *pixel = reinterpret_cast<const uchar *>(rgb.constData()) + (qsizetype(middle.y()) * recorder->store()->width() + middle.x()) * 3;
        QVERIFY2(pixel[0] > 200 && pixel[1] < 60 && pixel[2] > 200, qPrintable(QString("%1 %2 %3").arg(pixel[0]).arg(pixel[1]).arg(pixel[2])));
        answer_question(true);
        button_with_tooltip(playback, "重新录制")->click();
        QVERIFY(bubble->isVisible());
        QTRY_VERIFY(shows_camera(bubble));
        emit toolbar->camera_selected({});
        QVERIFY(!bubble->isVisible());
        window->close_all();
        QTRY_VERIFY(active_gif_window().isNull());
    }

    void aCameraLostWhileRecordingIsReportedAfterwards() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "gif");
        config->set_app_setting("recording_delay", 0);
        const CameraFile file(400);
        auto *window = new GifRecordWindow(centred_rect(QSize(320, 200)));
        active_gif_window() = window;
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        const auto warned = [](const char *part) {
            for (auto *widget : QApplication::topLevelWidgets())
                if (qobject_cast<QDialog *>(widget) && widget->isVisible())
                    for (auto *label : widget->findChildren<QLabel *>())
                        if (label->text().contains(QString::fromUtf8(part))) return true;
            return false;
        };
        button_with_tooltip(toolbar, "开始录制")->click();
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "暂停录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 5000);
        emit toolbar->camera_selected({file.path(), "Camera"});
        auto *bubble = visible_top_level<CameraBubble>();
        QVERIFY(bubble);
        QTRY_VERIFY_WITH_TIMEOUT(!bubble->isVisible(), 15000);
        QVERIFY(button_with_tooltip(toolbar, "停止录制"));
        QTest::qWait(200);
        QVERIFY(!warned("摄像头"));
        button_with_tooltip(toolbar, "停止录制")->click();
        QTRY_VERIFY_WITH_TIMEOUT(warned("录制中摄像头断开了"), 10000);
        QVERIFY(!bubble->isVisible());
        window->close_all();
        QTRY_VERIFY(active_gif_window().isNull());
    }

    // Closing with the save dialog open drops it and closes at once; the video stays where it was recorded.
    void closingWithTheSaveDialogOpenCloses() {
        auto *config = get_tool_settings_manager();
        QTemporaryDir out;
        config->set_recording_save_location("ask");
        config->set_recording_last_dir(out.path());
        config->set_app_setting("recording_format", "mp4");
        config->set_app_setting("recording_delay", 0);
        silent_options().save_to_config(config);
        const auto restore = qScopeGuard([config] {
            config->set_recording_save_location("screenshot");
            config->set_app_setting("recording_format", "gif");
        });
        auto *window = new GifRecordWindow(centred_rect(QSize(240, 160)));
        active_gif_window() = window;
        QSignalSpy closed(window, &GifRecordWindow::closed);
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        button_with_tooltip(toolbar, "开始录制")->click();
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "暂停录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 30000);
        QTest::qWait(300);
        button_with_tooltip(toolbar, "停止录制")->click();
        PlaybackToolbar *playback = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((playback = visible_top_level<PlaybackToolbar>()), 30000);
        button_with_tooltip(playback, "保存")->click();
        QPointer<QFileDialog> dialog = playback->findChild<QFileDialog *>();
        QVERIFY(dialog && dialog->isVisible());
        window->close_all();
        QCOMPARE(closed.size(), 1);
        QVERIFY(!dialog || !dialog->isVisible());
        QTRY_VERIFY(active_gif_window().isNull());
        QCOMPARE(QDir(out.path()).entryList({"*.mp4"}, QDir::Files).size(), 1);
    }

    // Resizing the frame and dragging the handle move the area, the layers and the toolbar.
    void theAreaResizesAndMovesWithItsToolbar() {
        get_tool_settings_manager()->set_app_setting("recording_format", "gif");
        const QRect rect = centred_rect(QSize(300, 180));
        auto *window = new GifRecordWindow(rect);
        active_gif_window() = window;
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        CaptureOverlay *overlay = visible_top_level<CaptureOverlay>();
        QVERIFY(overlay);
        // The toolbar sits below the area first.
        QVERIFY(toolbar->geometry().top() > rect.bottom());
        // Dragging the right edge widens the area.
        const QPoint edge = overlay->mapToGlobal(QPoint(overlay->width() - 2, overlay->height() / 2));
        send_mouse(overlay, QEvent::MouseButtonPress, edge, Qt::LeftButton);
        send_mouse(overlay, QEvent::MouseMove, edge + QPoint(20, 0), Qt::LeftButton);
        send_mouse(overlay, QEvent::MouseMove, edge + QPoint(40, 0), Qt::LeftButton);
        send_mouse(overlay, QEvent::MouseButtonRelease, edge + QPoint(40, 0), Qt::NoButton);
        QCOMPARE(overlay->capture_rect(), rect.adjusted(0, 0, 40, 0));
        QCOMPARE(drawing_view()->geometry(), rect.adjusted(0, 0, 40, 0));
        // The handle moves the area and the toolbar together.
        QLabel *handle = nullptr;
        for (auto *label : toolbar->findChildren<QLabel *>())
            if (label->cursor().shape() == Qt::SizeAllCursor && label->isVisible()) handle = label;
        QVERIFY(handle);
        const QPoint toolbar_before = toolbar->pos();
        const QPoint grip = handle->mapToGlobal(handle->rect().center());
        send_mouse(handle, QEvent::MouseButtonPress, grip, Qt::LeftButton);
        send_mouse(handle, QEvent::MouseMove, grip + QPoint(15, -10), Qt::LeftButton);
        send_mouse(handle, QEvent::MouseMove, grip + QPoint(30, -20), Qt::LeftButton);
        QCOMPARE(overlay->capture_rect(), rect.adjusted(0, 0, 40, 0).translated(30, -20));
        QCOMPARE(toolbar->pos(), toolbar_before + QPoint(30, -20));
        send_mouse(handle, QEvent::MouseButtonRelease, grip + QPoint(30, -20), Qt::NoButton);
        QVERIFY(toolbar->geometry().top() > overlay->capture_rect().bottom());
        window->close_all();
        QTRY_VERIFY(active_gif_window().isNull());
    }

    // With the area over the whole screen the drawing layer lies under the toolbar and its panel, also once clicked.
    void theToolbarStaysAboveTheLayerWhileDrawing() {
        get_tool_settings_manager()->set_app_setting("recording_format", "gif");
        auto *window = new GifRecordWindow(QGuiApplication::primaryScreen()->geometry());
        active_gif_window() = window;
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        auto *view = drawing_view();
        QVERIFY(view);
        const auto above = is_above;
        QVERIFY(above(toolbar, view));
        button_with_tooltip(toolbar, "矩形")->click();
        QVERIFY(!view->passthrough());
        QVERIFY(above(toolbar, view));
        QVERIFY(above(toolbar->shape_panel, view));
        // As the system does on a click.
        SetWindowPos(HWND(view->winId()), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        send_mouse(view->viewport(), QEvent::MouseButtonPress, view->viewport()->mapToGlobal(QPoint(40, 40)), Qt::LeftButton);
        send_mouse(view->viewport(), QEvent::MouseButtonRelease, view->viewport()->mapToGlobal(QPoint(40, 40)), Qt::NoButton);
        QVERIFY(above(toolbar, view));
        QVERIFY(above(toolbar->shape_panel, view));
        window->close_all();
        QTRY_VERIFY(active_gif_window().isNull());
    }

    // The toolbar, its quality menu and the dialog for a bitrate show their texts whole in every language.
    void theQualityTextsFitEveryLanguage() {
        auto *config = get_tool_settings_manager();
        const int window_scale = get_dialog_scale().percent(), panel_scale = get_ui_scale().percent();
        config->set_app_setting("recording_format", "mp4");
        const auto restore = qScopeGuard([&] {
            // The other tests look the buttons up by their Chinese texts.
            I18nManager::load_language("zh");
            get_dialog_scale().set_percent(window_scale);
            get_ui_scale().set_percent(panel_scale);
            silent_options().save_to_config(config);
            config->set_app_setting("recording_format", "gif");
        });
        QStringList problems;
        for (const int percent : {100, 200}) {
            get_dialog_scale().set_percent(percent);
            get_ui_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                const QString where = QString("%1 at %2%: ").arg(code).arg(percent);
                const auto check = [&](const QWidget *widget, const QString &text) {
                    if (widget->width() < widget->sizeHint().width()) problems << where + QString("\"%1\" needs %2, has %3").arg(text).arg(widget->sizeHint().width()).arg(widget->width());
                };
                silent_options().save_to_config(config);
                RecordToolbar toolbar;
                toolbar.set_record_rect(QRect(0, 0, 3842, 2162));
                toolbar.show();
                auto *quality = button_with_tooltip(&toolbar, i18n_tr("画质", "GifRecordToolbar").toUtf8().constData());
                QVERIFY(quality);
                QMenu *menu = nullptr;
                for (int level = 0; level < 3; ++level) {
                    quality->click();
                    menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                    QVERIFY(menu);
                    check(menu, "the menu");
                    auto *action = menu->actions().at(level);
                    const QString text = action->text();
                    if (text.contains("{size}")) problems << where + text;
                    action->trigger();
                    menu->close();
                    QCOMPARE(quality->text(), text.section('\t', 0, 0));
                    for (const auto *button : toolbar.findChildren<ClickMenuButton *>()) check(button, button->text());
                }
                quality->click();
                menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                QVERIFY(menu);
                menu->actions().last()->trigger();
                menu->close();
                auto *dialog = visible_child<StandardDialog>(&toolbar);
                QVERIFY(dialog);
                QApplication::processEvents();
                check(dialog->title_label, dialog->title_label->text());
                for (const auto *button : dialog->findChildren<QPushButton *>())
                    if (button->isVisible()) check(button, button->text());
                check(dialog->findChild<QDoubleSpinBox *>(), "the number");
                dialog->reject();
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // The MP4 options: the quality and frame rate menus, a number of one's own for either, and the audio and cursor switches.
    void videoOptionsAreSavedFromTheToolbar() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "mp4");
        silent_options().save_to_config(config);
        RecordToolbar toolbar;
        toolbar.show();
        const auto verify_stacking = [&toolbar](QDialog *dialog) {
            const auto owner = reinterpret_cast<HWND>(toolbar.winId());
            const auto child = reinterpret_cast<HWND>(dialog->winId());
            QCOMPARE(GetWindow(child, GW_OWNER), owner);
            auto above = GetWindow(owner, GW_HWNDPREV);
            while (above && above != child) above = GetWindow(above, GW_HWNDPREV);
            QCOMPARE(above, child);
        };
        const auto type_number = [&](const char *text) {
            auto *dialog = visible_child<StandardDialog>(&toolbar);
            QVERIFY(dialog);
            verify_stacking(dialog);
            dialog->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(dialog));
            // The number is selected, so typing replaces it; Enter confirms.
            auto *box = dialog->findChild<QDoubleSpinBox *>();
            QTRY_VERIFY(box->hasFocus());
            QTest::keyClicks(box, text);
            QTest::keyClick(box, Qt::Key_Return);
            QVERIFY(!dialog->isVisible());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QCOMPARE(toolbar.findChildren<QDialog *>().size(), 0);
        };
        auto *quality = button_with_tooltip(&toolbar, "画质");
        QVERIFY(quality);
        QCOMPARE(quality->text(), QString::fromUtf8("高画质"));
        QVERIFY(pick_from_menu(quality, QString::fromUtf8("最高画质")));
        QCOMPARE(quality->text(), QString::fromUtf8("最高画质"));
        QCOMPARE(config->get_video_record_quality(), QString("highest"));
        QVERIFY(pick_from_menu(quality, QString::fromUtf8("自定义码率…")));
        type_number("6.5");
        QCOMPARE(quality->text(), QString("6.5 Mbps"));
        QCOMPARE(config->get_video_record_quality(), QString("custom"));
        QCOMPARE(config->get_video_record_bitrate(), 6500000);
        // The quick switches.
        QVERIFY(pick_from_menu(button_with_tooltip(&toolbar, "录制系统声音"), QString::fromUtf8("录制系统声音")));
        QVERIFY(config->get_app_setting("video_record_system_audio").toBool());
        button_with_tooltip(&toolbar, "录制鼠标指针")->click();
        QVERIFY(!config->get_app_setting("video_record_cursor").toBool());
        // Frame rate from the menu, then a custom one.
        ClickMenuButton *fps = nullptr;
        for (auto *button : toolbar.findChildren<ClickMenuButton *>())
            if (button->text().endsWith("fps")) fps = button;
        QVERIFY(fps);
        QCOMPARE(fps->text(), QString("30 fps"));
        QVERIFY(pick_from_menu(fps, "60 fps"));
        QCOMPARE(config->get_app_setting("video_record_fps").toInt(), 60);
        QVERIFY(pick_from_menu(fps, QString::fromUtf8("自定义帧率…")));
        type_number("37");
        QCOMPARE(config->get_app_setting("video_record_fps").toInt(), 37);
        QCOMPARE(fps->text(), QString("37 fps"));
        QCOMPARE(toolbar.settings().fps(), 37);
        // A cancelled custom rate keeps the current one.
        QVERIFY(pick_from_menu(fps, QString::fromUtf8("自定义帧率…")));
        auto *cancelled = visible_child<StandardDialog>(&toolbar);
        QVERIFY(cancelled);
        QTest::keyClick(cancelled, Qt::Key_Escape);
        QCOMPARE(fps->text(), QString("37 fps"));
        // GIF has its own frame rates.
        QVERIFY(pick_from_menu(button_with_tooltip(&toolbar, "录制格式"), "GIF"));
        QVERIFY(!button_with_tooltip(&toolbar, "画质"));
        QVERIFY(pick_from_menu(fps, "10 fps"));
        QCOMPARE(config->get_gif_fps(), 10);
        QCOMPARE(toolbar.settings().fps(), 10);
        silent_options().save_to_config(config);
        config->set_app_setting("recording_format", "gif");
    }

    // Playback through its toolbar: seeking, trimming, speed, play to the end, pause, the
    // cursor switch, and saving the trimmed range.
    void playbackSeeksTrimsPlaysAndSaves() {
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "gif");
        config->set_app_setting("recording_delay", 0);
        const QRect rect = centred_rect(QSize(320, 200));
        AnimatedWindow page;
        page.setGeometry(rect);
        page.show();
        auto *window = new GifRecordWindow(rect);
        active_gif_window() = window;
        QSignalSpy closed(window, &GifRecordWindow::closed);
        RecordToolbar *toolbar = nullptr;
        QTRY_VERIFY((toolbar = visible_top_level<RecordToolbar>()));
        button_with_tooltip(toolbar, "开始录制")->click();
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(toolbar, "停止录制") && button_with_tooltip(toolbar, "暂停录制")->isEnabled(), 3000);
        QTest::qWait(2300);
        button_with_tooltip(toolbar, "停止录制")->click();
        PlaybackToolbar *playback = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((playback = visible_top_level<PlaybackToolbar>()), 10000);
        auto *slider = playback->slider();
        const int last = slider->trim_end();
        QVERIFY2(last >= 10, qPrintable(QString::number(last)));
        QLabel *time = nullptr;
        for (auto *label : playback->findChildren<QLabel *>())
            if (label->text().contains(" / ")) time = label;
        QVERIFY(time);
        const QString at_start = time->text();

        // A click on the empty track seeks there; the time shows whole seconds.
        QTest::mouseClick(slider, Qt::LeftButton, Qt::NoModifier, QPoint(slider->width() * 9 / 10, slider->height() / 2));
        QTRY_VERIFY(time->text() != at_start);
        // Dragging the start handle trims the beginning.
        const int margin = slider->height() > 0 ? scaled(RangeSlider::BASE_HANDLE_W) : 0;
        QTest::mousePress(slider, Qt::LeftButton, Qt::NoModifier, QPoint(margin, slider->height() / 2));
        QTest::mouseMove(slider, QPoint(slider->width() / 5, slider->height() / 2));
        QTest::mouseMove(slider, QPoint(slider->width() / 4, slider->height() / 2));
        QTest::mouseRelease(slider, Qt::LeftButton, Qt::NoModifier, QPoint(slider->width() / 4, slider->height() / 2));
        QVERIFY2(slider->trim_start() > 0, qPrintable(QString::number(slider->trim_start())));
        const auto [trim_start, trim_end] = playback->get_trim_range();

        // Faster playback runs to the end of the range and stops there.
        ClickMenuButton *speed = nullptr;
        for (auto *button : playback->findChildren<ClickMenuButton *>())
            if (button->text().endsWith('x')) speed = button;
        QVERIFY(speed);
        QVERIFY(pick_from_menu(speed, "2.0x"));
        button_with_tooltip(playback, "播放")->click();
        QVERIFY(button_with_tooltip(playback, "暂停"));
        QTRY_VERIFY_WITH_TIMEOUT(button_with_tooltip(playback, "播放"), 10000);
        // Pausing part-way keeps the position.
        button_with_tooltip(playback, "播放")->click();
        QTest::qWait(150);
        button_with_tooltip(playback, "暂停")->click();
        QVERIFY(button_with_tooltip(playback, "播放"));
        const QString paused = time->text();
        QTest::qWait(300);
        QCOMPARE(time->text(), paused);
        // The cursor overlay switches off and on.
        auto *cursor = button_with_tooltip(playback, "显示鼠标光标");
        cursor->click();
        QVERIFY(!cursor->isChecked());
        cursor->click();
        QVERIFY(cursor->isChecked());

        // Saving asks for a file, writes the trimmed frames and closes.
        get_tool_settings_manager()->set_recording_save_location("ask");
        const auto restore_location = qScopeGuard([] { get_tool_settings_manager()->set_recording_save_location("screenshot"); });
        QTemporaryDir out;
        const QString target = out.filePath("saved.gif");
        SaveDialogAnswer answer(out.path(), "saved.gif");
        button_with_tooltip(playback, "保存")->click();
        QVERIFY(window->video_busy());
        QVERIFY(!button_with_tooltip(playback, "播放")->isEnabled());
        QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, 30000);
        QImageReader reader(target);
        QVERIFY2(reader.canRead(), qPrintable(reader.errorString()));
        QVERIFY2(std::abs(reader.imageCount() - (trim_end - trim_start + 1)) <= 1, qPrintable(QString("%1 vs %2").arg(reader.imageCount()).arg(trim_end - trim_start + 1)));
        QTRY_VERIFY(active_gif_window().isNull());
    }
};

int main(int argc, char **argv) {
    // The MP4 worker the recording window starts is this executable, as it is the application.
    const std::string first = argc > 1 ? argv[1] : "";
    if (first == "--video-recorder-worker" || first == "--video-player-worker" || first == "--camera-worker") {
        if (first == "--video-player-worker" && qEnvironmentVariableIsSet("JIETUBA_TEST_NO_PLAYER")) return 3;
        std::vector<std::string> args;
        int count = 0;
        if (LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
            for (int i = 2; i < count; ++i) args.push_back(QString::fromWCharArray(wide[i]).toStdString());
            LocalFree(wide);
        }
        if (first == "--camera-worker") return video::camera_main(args);
        return first == "--video-player-worker" ? video::player_main(args) : video::worker_main(args);
    }
    // Qt's own file dialog can be driven from the test; the native one runs its own loop.
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    GifTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "test_gif.moc"
