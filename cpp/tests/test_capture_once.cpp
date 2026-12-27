// A process started with --capture while no instance ran: one capture, nothing resident, and the
// process ends once nothing of the capture is left. The slots run in order on one application; what has to
// hold when nothing else is open runs in a process of its own.
#include "app/bootstrap.h"
#include "app/quick_capture_controller.h"
#include "core/background_tasks.h"
#include "core/clipboard_utils.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/instance_inbox.h"
#include "core/shortcut_manager.h"
#include "main_app.h"
#include "pin/pin_manager.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "stitch/scroll_toolbar.h"
#include "stitch/scroll_window.h"
#include "ui/fluent_lite/fluent_dialog.h"
#include "ui/screenshot_countdown.h"
#include "app/screenshot_window.h"
#include "ui/toast.h"
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMimeData>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QWindow>
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <vector>
#include <windows.h>

using namespace jietuba;

namespace {
CaptureRequest area_capture(const QString &action, const QRect &region, int delay = 0) {
    CaptureRequest request;
    request.action = action;
    request.area = CaptureRequest::Area::Region;
    request.region = region;
    request.delay = delay;
    return request;
}

template <typename T> QList<T *> visible_windows() {
    QList<T *> found;
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *window = qobject_cast<T *>(widget); window && window->isVisible()) found << window;
    return found;
}

// The newest pin besides those in before.
PinWindow *new_pin(const QList<PinWindow *> &before) {
    for (auto *pin : PinManager::instance()->get_all_pins())
        if (!before.contains(pin)) return pin;
    return nullptr;
}

// The size of the only picture in the folder, once it is written completely.
QSize saved_size(const QTemporaryDir &folder) {
    const auto files = QDir(folder.path()).entryInfoList(QDir::Files);
    return files.size() == 1 ? QImage(files.first().filePath()).size() : QSize();
}

// Without fonts offscreen a long line is elided early; the desktop tests measure the real width.
bool says_not_saved() {
    const auto toasts = visible_windows<Toast>();
    if (toasts.isEmpty()) return false;
    const QString shown = toasts.first()->label->text(), text = i18n_tr("Not saved: cannot create the save folder", "MainApp");
    return shown == text || (shown.endsWith(QChar(0x2026)) && text.startsWith(shown.chopped(1)));
}

// The buttons of the open question about a small pin, once the thread object of its capture is gone.
DialogButtonRow *small_pin_question(MainApp &main_app) {
    const auto *dialog = QApplication::activeModalWidget();
    if (!dialog || !main_app.quick_capture->findChildren<QuickCaptureWorker *>().isEmpty()) return nullptr;
    return dialog->findChild<DialogButtonRow *>();
}

void answer(DialogButtonRow *question, QDialogButtonBox::ButtonRole role) {
    for (auto *button : question->buttons())
        if (question->buttonRole(button) == role) return button->click();
}

// A window station has a clipboard of its own, so what this process copies never reaches the user's.
bool enter_own_window_station() {
    const auto station = CreateWindowStationW(nullptr, 0, STANDARD_RIGHTS_REQUIRED | WINSTA_ALL_ACCESS, nullptr);
    if (!station || !SetProcessWindowStation(station)) return false;
    const auto desktop = CreateDesktopW(L"default", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    return desktop && SetThreadDesktop(desktop);
}

// The capture with a save folder that cannot be created, below a file.
CaptureRequest unsavable(CaptureRequest request, const QDir &dir) {
    QFile blocker(dir.filePath("blocker"));
    if (blocker.open(QIODevice::WriteOnly)) request.save_folder = QDir::toNativeSeparators(blocker.fileName() + "/shots");
    return request;
}

// How a process started with --alone ends.
enum AloneExit { SEEN = 0, NEVER_ENDED = 2, SEEN_NOTHING = 3, NO_STATION = 4 };

// One request in a process of its own, as the command line starts it while no instance runs. What comes of the
// request is closed once it shows; nothing else is open, so the process then ends by itself.
int run_alone(MainApp &main_app, const QString &mode, const QDir &dir) {
    InstanceRequest request{new_request_id(), PinClipboard{}};
    // What the user does meanwhile, tried until it is done, and what has to come of it.
    std::function<bool()> act = [] { return true; };
    std::function<bool()> seen = says_not_saved;
    if (mode == "long screenshot") {
        request.action = unsavable(area_capture("long_screenshot", QRect(60, 60, 120, 90)), dir);
        act = [] {
            const auto *window = active_scroll_capture();
            if (window) window->toolbar->finish_btn->click();
            return window != nullptr;
        };
    } else if (mode == "small pin declined") {
        request.action = unsavable(area_capture("copy_pin", QRect(0, 0, 20, 20)), dir);
        act = [&main_app] {
            auto *question = small_pin_question(main_app);
            if (question) answer(question, QDialogButtonBox::NoRole);
            return question != nullptr;
        };
    } else {
        // As large as a screenshot, which takes a while to decode.
        QImage picture(1200, 800, QImage::Format_RGB32);
        QRandomGenerator(7).fillRange(reinterpret_cast<quint32 *>(picture.bits()), picture.sizeInBytes() / 4);
        std::function<bool(const PinWindow &)> matches = [size = picture.size()](const PinWindow &pin) { return pin.orig_size() == size; };
        auto *copied = new QMimeData;
        if (mode == "image") {
            copied->setImageData(picture);
        } else if (mode == "picture file") {
            if (picture.save(dir.filePath("picture.png"))) copied->setUrls({QUrl::fromLocalFile(dir.filePath("picture.png"))});
        } else if (mode == "file") {
            if (QFile(dir.filePath("notes.zip")).open(QIODevice::WriteOnly)) copied->setUrls({QUrl::fromLocalFile(dir.filePath("notes.zip"))});
            matches = [](const PinWindow &pin) { return pin.file_card() != nullptr; };
        } else {
            copied->setText(QString("A line of the copied text\n").repeated(200));
            matches = [](const PinWindow &pin) { return pin.text_only(); };
        }
        QGuiApplication::clipboard()->setMimeData(copied);
        seen = [matches] {
            const auto pins = PinManager::instance()->get_all_pins();
            return pins.size() == 1 && pins.first()->isVisible() && matches(*pins.first());
        };
    }
    bool acted = false, came = false;
    int turns = 0;
    QTimer watch;
    QObject::connect(&watch, &QTimer::timeout, &main_app, [&] {
        // A person acts well after the start, which holds the application until the turn after its last step.
        if (!acted && !main_app.starting_up() && ++turns > 10) acted = act();
        if (came || !seen()) return;
        came = true;
        for (auto *window : visible_windows<QWidget>()) window->close();
    });
    watch.start(5);
    QTimer::singleShot(30000, &main_app, [] { QCoreApplication::exit(NEVER_ENDED); });
    main_app.start_once(request);
    const int code = main_app.run();
    return code ? code : came ? SEEN : SEEN_NOTHING;
}
}

class CaptureOnceTests : public QObject {
    Q_OBJECT
public:
    explicit CaptureOnceTests(MainApp *main_app) : main_app_(main_app) {}
private:
    MainApp *main_app_;
    QPointer<PinWindow> pin_;

private slots:
    void theCaptureStartsWithNothingResidentSetUp() {
        QTRY_VERIFY_WITH_TIMEOUT(main_app_->screenshot_window && main_app_->screenshot_window->session_active(), 10000);
        QVERIFY(!main_app_->tray_icon);
        QVERIFY(!main_app_->hotkey_system->has_registered_hotkeys());
        QVERIFY(!main_app_->clipboard_manager);
        QVERIFY(!main_app_->settings_window);
    }

    void programsOpenedFromHereGetTheUsersQtVariables() {
        const auto environment = QProcessEnvironment::systemEnvironment();
        QCOMPARE(environment.value("QT_SCALE_FACTOR"), QString("1.25"));
        QVERIFY(!environment.contains("QT_ENABLE_HIGHDPI_SCALING"));
        QVERIFY(!environment.contains("QT_LOGGING_RULES"));
        // This program itself stays unscaled.
        QCOMPARE(qApp->devicePixelRatio(), 1.0);
    }

    // An update from a version that keeps its variables starts this one with all of them.
    void theVariablesOfTheInstanceThatStartedThisOneAreNotTheUsers() {
        const auto restore = qScopeGuard([] { qputenv("QT_SCALE_FACTOR", "1.25"); });
        qputenv("QT_ENABLE_HIGHDPI_SCALING", "0");
        qputenv("QT_SCALE_FACTOR", "1");
        qputenv("QT_LOGGING_RULES", "qt.qpa.window=false");
        setup_environment();
        restore_environment();
        for (const char *name : {"QT_ENABLE_HIGHDPI_SCALING", "QT_SCALE_FACTOR", "QT_LOGGING_RULES"}) QVERIFY2(!qEnvironmentVariableIsSet(name), name);
        // One of them alone is the user's.
        qputenv("QT_ENABLE_HIGHDPI_SCALING", "0");
        setup_environment();
        restore_environment();
        QCOMPARE(qgetenv("QT_ENABLE_HIGHDPI_SCALING"), QByteArray("0"));
        QVERIFY(!qEnvironmentVariableIsSet("QT_SCALE_FACTOR"));
        qunsetenv("QT_ENABLE_HIGHDPI_SCALING");
    }

    // It keeps the process (the last test).
    void aPinOutlivesTheCapture() {
        QImage image(QSize(120, 80), QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        pin_ = PinManager::instance()->create_pin(image, QPoint(40, 40), main_app_->config_manager);
        QVERIFY(pin_ && pin_->isVisible());
        main_app_->screenshot_window->cleanup_and_close();
        QTRY_VERIFY(!main_app_->screenshot_window);
        QVERIFY(pin_ && pin_->isVisible());
    }

    // Another --capture while this process runs finds its window and captures here.
    void aCaptureAskedForMeanwhileStartsInThisProcess() {
        const QString name = "capture-once-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        InstanceInbox inbox(name);
        main_app_->accept_requests(inbox);
        QCOMPARE(send_request(name, {new_request_id(), CaptureRequest{}}, 2000), SendResult::Delivered);
        QTRY_VERIFY_WITH_TIMEOUT(main_app_->screenshot_window && main_app_->screenshot_window->session_active(), 10000);
        main_app_->screenshot_window->cleanup_and_close();
        QTRY_VERIFY(!main_app_->screenshot_window);
        // With options, here the screen under the cursor straight into a pin.
        CaptureRequest full;
        full.action = "pin";
        full.area = CaptureRequest::Area::Full;
        const auto before = PinManager::instance()->get_all_pins();
        QCOMPARE(send_request(name, {new_request_id(), full}, 2000), SendResult::Delivered);
        QTRY_VERIFY_WITH_TIMEOUT(new_pin(before), 10000);
        QVERIFY(!main_app_->screenshot_window);
        auto *screen = QGuiApplication::screenAt(QCursor::pos());
        QVERIFY(screen);
        QCOMPARE(new_pin(before)->orig_size(), screen->geometry().size());
        new_pin(before)->close();
    }

    // --region: taken at once and handed to the action, with no capture window.
    void anAreaIsPinnedWithoutTheCaptureWindow() {
        const auto before = PinManager::instance()->get_all_pins();
        main_app_->start_capture(area_capture("pin", QRect(20, 30, 120, 80)));
        QVERIFY(!main_app_->screenshot_window);
        QTRY_VERIFY_WITH_TIMEOUT(new_pin(before), 10000);
        QCOMPARE(new_pin(before)->orig_size(), QSize(120, 80));
        QVERIFY(!main_app_->screenshot_window);
        new_pin(before)->close();
    }

    void aCountdownComesBeforeTheArea() {
        const auto before = PinManager::instance()->get_all_pins();
        main_app_->start_capture(area_capture("pin", QRect(0, 0, 60, 40), 1));
        const auto countdowns = visible_windows<ScreenshotCountdown>();
        QCOMPARE(countdowns.size(), 1);
        QCOMPARE(countdowns.first()->text(), QString("1"));
        QTest::qWait(300);
        QVERIFY(!new_pin(before));
        QTRY_VERIFY_WITH_TIMEOUT(new_pin(before), 5000);
        QVERIFY(visible_windows<ScreenshotCountdown>().isEmpty());
        new_pin(before)->close();
    }

    // --save: every capture of this process is saved there, auto-save on or not, and the setting stays.
    void theFolderGivenTakesTheCapturesAndIsNotStored() {
        auto *config = main_app_->config_manager;
        const QString stored = config->settings().value("app/screenshot_save_path").toString();
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        config->set_save_folder_override(QDir::toNativeSeparators(folder.path()));
        const auto restore = qScopeGuard([config] { config->set_save_folder_override({}); });
        QVERIFY(!config->get_screenshot_save_enabled());
        main_app_->start_capture(area_capture("quick_save", QRect(10, 10, 90, 70)));
        QTRY_COMPARE_WITH_TIMEOUT(saved_size(folder), QSize(90, 70), 10000);
        // A save that worked says nothing, as the other exits that save without a window.
        QVERIFY(visible_windows<Toast>().isEmpty());
        // Without copying, the exits that auto-save write there too.
        QImage image(QSize(30, 20), QImage::Format_RGB32);
        image.fill(Qt::darkRed);
        const auto delivery = deliver_screenshot(image, config, false);
        QVERIFY(delivery && delivery->join(10.0));
        QCOMPARE(QDir(folder.path()).entryList(QDir::Files).size(), 2);
        QCOMPARE(config->settings().value("app/screenshot_save_path").toString(), stored);
        for (auto *toast : visible_windows<Toast>()) toast->close();
    }

    // A quick save that writes nothing says why in the same corner, and asks nothing.
    void aQuickSaveThatFailsSaysWhyWithoutADialog() {
        auto *config = main_app_->config_manager;
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QFile blocker(folder.filePath("blocker"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        config->set_save_folder_override(QDir::toNativeSeparators(blocker.fileName() + "/shots"));
        const auto restore = qScopeGuard([config] { config->set_save_folder_override({}); });
        main_app_->start_capture(area_capture("quick_save", QRect(10, 10, 90, 70)));
        QTRY_VERIFY_WITH_TIMEOUT(says_not_saved(), 10000);
        QCOMPARE(visible_windows<Toast>().size(), 1);
        QVERIFY(!QApplication::activeModalWidget());
        QCOMPARE(QDir(folder.path()).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot), QStringList{"blocker"});
        for (auto *toast : visible_windows<Toast>()) toast->close();
    }

    // The quick save with the last watermark added keeps the capture without it beside, as auto-save does.
    void aWatermarkedQuickSaveKeepsTheOriginalBeside() {
        auto *config = main_app_->config_manager;
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        config->set_save_folder_override(QDir::toNativeSeparators(folder.path()));
        config->set_screenshot_watermark_text("draft");
        config->set_screenshot_watermark_auto(true);
        config->set_screenshot_watermark_last_on(true);
        config->set_screenshot_save_original_enabled(true);
        const auto restore = qScopeGuard([config] {
            config->set_save_folder_override({});
            config->set_screenshot_watermark_auto(false);
            config->set_screenshot_save_original_enabled(false);
        });
        main_app_->start_capture(area_capture("quick_save", QRect(10, 10, 90, 70)));
        // The original's name is taken before a background thread writes it, so wait for both to read whole.
        const auto both_written = [&folder] {
            const auto names = QDir(folder.path()).entryList(QDir::Files);
            return names.size() == 2 && std::all_of(names.begin(), names.end(), [&folder](const QString &name) {
                return QImage(QDir(folder.path()).filePath(name)).size() == QSize(90, 70);
            });
        };
        QTRY_VERIFY_WITH_TIMEOUT(both_written(), 10000);
        QCOMPARE(QDir(folder.path()).entryList(QDir::Files).filter("_original").size(), 1);
        for (auto *toast : visible_windows<Toast>()) toast->close();
    }

    // --pin-clipboard, here with this process's own clipboard.
    void theClipboardIsPinned() {
        QImage image(QSize(64, 48), QImage::Format_RGB32);
        image.fill(Qt::darkGreen);
        QGuiApplication::clipboard()->setImage(image);
        const auto clear = qScopeGuard([] { QGuiApplication::clipboard()->clear(); });
        const auto before = PinManager::instance()->get_all_pins();
        main_app_->run_request({new_request_id(), PinClipboard{}});
        QTRY_VERIFY_WITH_TIMEOUT(new_pin(before), 5000);
        QCOMPARE(new_pin(before)->orig_size(), QSize(64, 48));
        new_pin(before)->close();
    }

    // The question about a small pin runs the event loop, in which the capture's thread object goes. What follows
    // the answer does not read it: the pin is saved as its switch says while others use that memory.
    void aSmallAreaIsSavedOnceItsQuestionIsAnswered() {
        auto *config = main_app_->config_manager;
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const QString stored = config->get_screenshot_save_path();
        config->set_screenshot_save_path(folder.path());
        config->set_screenshot_pin_save_enabled(true);
        const auto restore = qScopeGuard([config, stored] {
            config->set_screenshot_save_path(stored);
            config->set_screenshot_pin_save_enabled(false);
        });
        const auto before = PinManager::instance()->get_all_pins();
        std::vector<std::unique_ptr<std::array<uchar, sizeof(QuickCaptureWorker)>>> others;
        QTimer watch;
        connect(&watch, &QTimer::timeout, this, [this, &watch, &others] {
            auto *question = small_pin_question(*main_app_);
            if (!question) return;
            watch.stop();
            for (int index = 0; index < 4096; ++index) {
                others.push_back(std::make_unique<std::array<uchar, sizeof(QuickCaptureWorker)>>());
                others.back()->fill(0xff);
            }
            answer(question, QDialogButtonBox::YesRole);
        });
        watch.start(5);
        main_app_->start_capture(area_capture("pin", QRect(10, 10, 20, 20)));
        QTRY_VERIFY_WITH_TIMEOUT(new_pin(before), 10000);
        QVERIFY(!others.empty());
        QTRY_COMPARE_WITH_TIMEOUT(saved_size(folder), QSize(20, 20), 10000);
        new_pin(before)->close();
    }

    // The slots above run beside an open pin, which holds the application. Alone in its process a request has only
    // its own work to do that.
    void aRequestAloneInItsProcessIsSeenThrough_data() {
        QTest::addColumn<QString>("mode");
        for (const char *mode : {"image", "text", "file", "picture file", "long screenshot", "small pin declined"}) QTest::newRow(mode) << QString(mode);
    }
    void aRequestAloneInItsProcessIsSeenThrough() {
        QFETCH(QString, mode);
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("QT_QPA_PLATFORM", "offscreen");
        QProcess process;
        process.setProcessEnvironment(environment);
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(QCoreApplication::applicationFilePath(), {"--alone", mode});
        QVERIFY(process.waitForFinished(60000));
        if (process.exitCode() != SEEN) qWarning().noquote() << process.readAll();
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), int(SEEN));
    }

    // Last: the application leaves its event loop once nothing holds it, and not before. Held in turn by the pin
    // the capture left, a save still running in the background, a system dialog, such as the classic save
    // window (a modal window that is never shown itself), a long screenshot and the save window it opens.
    void theProcessEndsWhenTheLastHolderLetsGo() {
        QVERIFY(pin_ && pin_->isVisible());
        const auto saving = std::make_shared<QSemaphore>();
        const auto release_save = qScopeGuard([saving] { saving->release(); });
        auto *dialog = new QDialog;
        dialog->setAttribute(Qt::WA_DontShowOnScreen);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowModality(Qt::ApplicationModal);
        // Each step runs only while the process has not ended.
        QStringList held;
        QElapsedTimer elapsed;
        QTimer::singleShot(300, main_app_, [this, &held, saving] {
            held << "pin";
            background_tasks::start_thread([saving] { saving->acquire(); }, "TestSave");
            pin_->close();
        });
        QTimer::singleShot(1000, main_app_, [&held, dialog, saving] {
            held << "save";
            dialog->show();
            saving->release();
        });
        QTimer::singleShot(1700, main_app_, [this, &held, dialog] {
            held << "dialog";
            QVERIFY(!dialog->windowHandle()->isVisible());
            QVERIFY(start_scroll_capture(QRect(60, 60, 120, 90), main_app_->config_manager));
            dialog->close();
        });
        // The save window may take a while to open.
        QTimer save_window;
        connect(&save_window, &QTimer::timeout, main_app_, [&held, &elapsed, &save_window] {
            auto *window = QApplication::activeModalWidget();
            if (!window) return;
            save_window.stop();
            held << "save window";
            elapsed.start();
            window->close();
        });
        QTimer::singleShot(2400, main_app_, [&held, &save_window] {
            held << "long screenshot";
            QVERIFY(active_scroll_capture());
            save_window.start(700);
            emit active_scroll_capture()->toolbar->save_clicked();
        });
        // A process that stays is ended with another code.
        QTimer::singleShot(30000, main_app_, [] { QCoreApplication::exit(2); });
        QCOMPARE(main_app_->run(), 0);
        QCOMPARE(held, QStringList({"pin", "save", "dialog", "long screenshot", "save window"}));
        QVERIFY2(elapsed.elapsed() < 5000, qPrintable(QString::number(elapsed.elapsed())));
    }
};

int main(int argc, char **argv) {
    const bool alone = argc == 3 && qstrcmp(argv[1], "--alone") == 0;
    if (alone && !enter_own_window_station()) return NO_STATION;
    // Pins are prepared on threads of low priority, which other programs could keep waiting for a minute.
    if (alone) SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    // As run() starts it, for a user who has a scale set for every Qt program and nothing else.
    qunsetenv("QT_ENABLE_HIGHDPI_SCALING");
    qunsetenv("QT_LOGGING_RULES");
    qputenv("QT_SCALE_FACTOR", "1.25");
    setup_environment();
    QTemporaryDir dir;
    if (!dir.isValid()) return 1;
    // Settings and logs live in a throwaway folder, never the registry or the real log folder.
    QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
    auto *config = get_tool_settings_manager(&settings);
    config->set_log_dir(dir.filePath("logs"));
    config->set_log_level("DEBUG");
    config->mark_as_run();
    config->set_app_setting("language", "en");
    config->set_app_setting("ocr_enabled", false);
    config->set_screenshot_save_path(dir.filePath("captures"));
    config->set_screenshot_save_enabled(false);
    config->set_smart_selection(false);
    config->set_smart_selection_mode("off");
    config->set_clipboard_db_path(QDir::toNativeSeparators(dir.filePath("clipboard/clipboard.db")));
    // Would register if this were a resident start.
    config->set_hotkey("ctrl+alt+shift+f9");
    MainApp main_app(argc, argv);
    int result = 0;
    if (alone) {
        result = run_alone(main_app, argv[2], QDir(dir.path()));
    } else {
        main_app.start_once({new_request_id(), CaptureRequest{}});
        CaptureOnceTests tests(&main_app);
        result = QTest::qExec(&tests, argc, argv);
    }
    // The temporary folder holds the log; it can only go once the log is closed.
    get_logger().close();
    return result;
}

#include "test_capture_once.moc"
