#include "core/constants.h"
#include "core/elevation.h"
#include "core/permissions.h"
#include "core/i18n.h"
#include "gif/key_tracker.h"
#include "gif/record_toolbar.h"
#include "gif/recording_session.h"
#include "gif/recording_settings.h"
#include "gif/video_recorder.h"
#include "settings/tool_settings.h"
#include "ui/toast.h"
#include <QApplication>
#include <QDialog>
#include <QFile>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QScreen>
#include <QSignalSpy>
#include <QSlider>
#include <QTemporaryDir>
#include <QTest>

using namespace jietuba;

namespace {
QString u(const char *text) { return QString::fromUtf8(text); }

using Failed = std::function<void(const QString &, const QString &)>;

// An MP4 toolbar with two microphones that are not real.
struct Fixture {
    explicit Fixture(const RecordingOptions &options = {}) {
        get_tool_settings_manager()->set_recording_format("mp4");
        options.save_to_config(get_tool_settings_manager());
        toolbar = std::make_unique<RecordToolbar>();
        toolbar->list_microphones = [] { return std::vector<Microphone>{{"id-1", "Desk (USB & Co)"}, {"id-2", "Headset"}}; };
        toolbar->probe = [this](const Microphone &one, QObject *, Failed then) {
            probed << one.id;
            failed = std::move(then);
        };
        toolbar->show();
    }
    QPushButton *button(const char *tip) const {
        for (auto *one : toolbar->findChildren<QPushButton *>())
            if (one->toolTip() == u(tip)) return one;
        return nullptr;
    }
    QMenu *open(const char *tip) const {
        QTest::mouseClick(button(tip), Qt::LeftButton);
        return qobject_cast<QMenu *>(QApplication::activePopupWidget());
    }
    static QAction *entry(QMenu *menu, const QString &text) {
        for (auto *action : menu->actions())
            if (action->toolTip() == text) return action;
        return nullptr;
    }
    static QStringList checked(QMenu *menu) {
        QStringList texts;
        for (auto *action : menu->actions())
            if (action->isChecked()) texts << action->toolTip();
        return texts;
    }
    RecordingOptions saved() const { return RecordingOptions::from_config(get_tool_settings_manager()); }
    void record(RecordingPhase phase) const {
        RecordingStatus status;
        status.phase = phase;
        toolbar->show_session(status);
    }
    // The icon as the button shows it now, enabled or not.
    QImage icon(const char *tip) const {
        auto *shown = button(tip);
        return shown->icon().pixmap(shown->iconSize(), shown->isEnabled() ? QIcon::Normal : QIcon::Disabled).toImage();
    }
    std::unique_ptr<RecordToolbar> toolbar;
    QStringList probed;
    Failed failed;
};

void allow(bool allowed) {
    permissions::set_allowed_for_test([allowed](permissions::Kind) { return allowed; });
}

Toast *notice() {
    for (auto *window : QApplication::topLevelWidgets())
        if (auto *toast = qobject_cast<Toast *>(window); toast && toast->isVisible()) return toast;
    return nullptr;
}
}

class RecordToolbarTest : public QObject {
    Q_OBJECT
private slots:
    // Choosing the keys would ask a Mac's user for a permission.
    void initTestCase() { allow(true); }

    void init() { I18nManager::load_language("zh"); }

    // Off until one is chosen; a choice is tried at once and remembered.
    void choosingAMicrophoneTriesAndSavesIt() {
        Fixture test;
        QVERIFY(test.saved().microphone.isEmpty());
        auto *menu = test.open("录制麦克风");
        QVERIFY(menu);
        QCOMPARE(Fixture::checked(menu), QStringList{u("不录麦克风")});
        QVERIFY(!menu->findChild<QSlider *>()->isEnabled());
        const auto off = test.icon("录制麦克风");
        auto *desk = Fixture::entry(menu, "Desk (USB & Co)");
        QVERIFY(desk);
        // An ampersand in the name is no shortcut.
        QVERIFY(desk->text().contains("&&"));
        desk->trigger();
        menu->close();
        QCOMPARE(test.saved().microphone, QString("id-1"));
        QCOMPARE(test.saved().microphone_name, QString("Desk (USB & Co)"));
        QCOMPARE(test.probed, QStringList{"id-1"});
        QVERIFY(test.icon("录制麦克风") != off);
        menu = test.open("录制麦克风");
        QCOMPARE(Fixture::checked(menu), QStringList{"Desk (USB & Co)"});
        QVERIFY(menu->findChild<QSlider *>()->isEnabled());
        Fixture::entry(menu, u("不录麦克风"))->trigger();
        menu->close();
        QVERIFY(test.saved().microphone.isEmpty());
        QCOMPARE(test.probed.size(), 1);
    }

    void aMicrophoneThatDoesNotOpenIsSwitchedOffAndExplained() {
        Fixture test;
        auto *menu = test.open("录制麦克风");
        Fixture::entry(menu, u("跟随系统默认"))->trigger();
        menu->close();
        QCOMPARE(test.saved().microphone, QString("default"));
        test.failed("microphone_denied", "0x80070005");
        QVERIFY(test.saved().microphone.isEmpty());
        QDialog *dialog = nullptr;
        for (auto *window : QApplication::topLevelWidgets())
            if (auto *one = qobject_cast<QDialog *>(window); one && one->isVisible()) dialog = one;
        QVERIFY(dialog);
        QStringList texts;
        for (auto *label : dialog->findChildren<QLabel *>()) texts << label->text();
        QVERIFY2(texts.join('\n').contains(u(ON_MAC ? "macOS 不允许 jietuba 使用麦克风" : "Windows 不允许使用麦克风")), qPrintable(texts.join('\n')));
        dialog->close();
    }

    // The answer comes from a background thread, so the user may have chosen again.
    void aLateFailureDoesNotTouchTheNextChoice() {
        Fixture test;
        auto *menu = test.open("录制麦克风");
        Fixture::entry(menu, "Desk (USB & Co)")->trigger();
        const auto first = test.failed;
        Fixture::entry(menu, "Headset")->trigger();
        menu->close();
        first("microphone", "");
        QCOMPARE(test.saved().microphone, QString("id-2"));
    }

    void aChosenMicrophoneStaysListedWhenItIsGoneAndIsFoundByName() {
        RecordingOptions options;
        options.microphone = "id-old";
        options.microphone_name = "Unplugged";
        {
            Fixture test(options);
            auto *menu = test.open("录制麦克风");
            QCOMPARE(Fixture::checked(menu), QStringList{"Unplugged"});
            menu->close();
        }
        options.microphone_name = "Headset";
        Fixture test(options);
        auto *menu = test.open("录制麦克风");
        QCOMPARE(Fixture::checked(menu), QStringList{"Headset"});
        // Two fixed entries, two microphones, the separator and the volume.
        QCOMPARE(menu->actions().size(), 6);
        menu->close();
    }

    // A stand-in worker that writes down its arguments and reports the microphone.
    void theRecorderPassesTheMicrophoneOnAndReadsItsState() {
        QTemporaryDir folder;
        const auto write = [&folder](const char *name, const QByteArray &text) {
            QFile file(folder.filePath(name));
            if (file.open(QIODevice::WriteOnly)) file.write(text);
        };
        write("events.txt", "{\"protocol\":1,\"event\":\"ready\",\"data\":{}}\n"
                            "{\"protocol\":1,\"event\":\"microphone\",\"data\":{\"level\":0.25,\"connected\":false,\"lost_ms\":1500}}\n");
#ifdef Q_OS_WIN
        const char *program = "worker.bat";
        write(program, "@echo %* > \"%~dp0args.txt\"\r\n@type \"%~dp0events.txt\"\r\n");
#else
        const char *program = "worker.sh";
        // Quotes what has a space in it, as the other one does.
        write(program, "#!/bin/sh\ncd \"$(dirname \"$0\")\"\nfor arg; do case \"$arg\" in *' '*) printf '\"%s\" ' \"$arg\";; *) printf '%s ' \"$arg\";; esac; done > args.txt\ncat events.txt\n");
        QVERIFY(QFile::setPermissions(folder.filePath(program), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
#endif
        VideoRecorder recorder(nullptr, {folder.filePath(program)});
        QSignalSpy state(&recorder, &VideoRecorder::microphone_changed), finished(&recorder, &VideoRecorder::finished);
        RecordingOptions options;
        options.microphone = "id-1";
        options.microphone_name = "Desk mic";
        options.system_volume = 50;
        options.microphone_volume = 250;
        QVERIFY(recorder.start(QRect(0, 0, 102, 102), folder.filePath("a.mp4"), options));
        QVERIFY(finished.wait(30000));
        QCOMPARE(state.size(), 1);
        QCOMPARE(state[0], (QVariantList{0.25, false, 1.5}));
        QFile args(folder.filePath("args.txt"));
        QVERIFY(args.open(QIODevice::ReadOnly));
        const QString line = QString::fromLocal8Bit(args.readAll());
        for (const char *part : {"--microphone id-1", "--microphone-name \"Desk mic\"", "--system-volume 50", "--microphone-volume 250"}) QVERIFY2(line.contains(part), qPrintable(line));
    }

    // Off until chosen, for both formats; a recording keeps the choice it began with.
    void theKeysToShowAreChosenFromTheMenu() {
        Fixture test;
        QCOMPARE(test.toolbar->settings().keys(), KeyDisplay::Off);
        const auto off = test.icon("按键显示");
        auto *menu = test.open("按键显示");
        QVERIFY(menu);
        QCOMPARE(Fixture::checked(menu), QStringList{u("不显示按键")});
        Fixture::entry(menu, u("只显示快捷键"))->trigger();
        menu->close();
        QCOMPARE(test.toolbar->settings().keys(), KeyDisplay::Shortcuts);
        QVERIFY(test.icon("按键显示") != off);
        test.record(RecordingPhase::Recording);
        QVERIFY(!test.button("按键显示")->isEnabled());
        test.record(RecordingPhase::Idle);

        get_tool_settings_manager()->set_recording_format("gif");
        RecordToolbar next;
        QCOMPARE(next.settings().keys(), KeyDisplay::Shortcuts);
        for (auto *button : next.findChildren<QPushButton *>())
            if (button->toolTip() == u("按键显示")) QVERIFY(!button->isHidden());
        menu = test.open("按键显示");
        QCOMPARE(Fixture::checked(menu), QStringList{u("只显示快捷键")});
        Fixture::entry(menu, u("显示全部按键，包括输入的文字"))->trigger();
        menu->close();
        QCOMPARE(RecordingSettings().keys(), KeyDisplay::All);
        get_tool_settings_manager()->set_recording_keys("something else");
        QCOMPARE(RecordingSettings().keys(), KeyDisplay::Off);
    }

    // The setting is only there for an account that can elevate.
    void theNoticeAboutAdministratorProgramsTellsWhatHelps() {
        const auto restore = qScopeGuard([] {
            elevation::set_environment_for_test({}, {}, {});
            allow(true);
        });
        Fixture test;
        test.record(RecordingPhase::Recording);
        if (ON_MAC) {
            const std::pair<bool, const char *> states[] = {{true, "有程序在使用安全输入，按键录不到\n输入密码时，系统不让其他程序看到按键"},
                                                            {false, "没有辅助功能权限，按键录不到\n录完到系统设置的「隐私与安全性 > 辅助功能」里打开 jietuba"}};
            for (const auto &[allowed, text] : states) {
                allow(allowed);
                test.toolbar->tell_admin_in_front();
                const std::unique_ptr<Toast> shown(notice());
                QVERIFY(shown);
                QCOMPARE(shown->label->text(), u(text));
            }
            return;
        }
        const std::pair<QString, const char *> cases[] = {{elevation::CAN_ELEVATE, "录完可到设置里开启「开机自启」下的「以管理员身份运行」"}, {elevation::STANDARD, "录完以管理员身份重新打开本程序，就能录到"}};
        for (const auto &[state, help] : cases) {
            elevation::set_environment_for_test({}, state, {});
            test.toolbar->tell_admin_in_front();
            const std::unique_ptr<Toast> shown(notice());
            QVERIFY(shown);
            QCOMPARE(shown->label->text().section('\n', 1), u(help));
        }
    }

    void theNoticeAboutAdministratorProgramsFitsEveryLanguage() {
        if (QGuiApplication::platformName() == "offscreen") QSKIP("no fonts");
        const auto restore = qScopeGuard([] {
            I18nManager::load_language("zh");
            elevation::set_environment_for_test({}, {}, {});
            allow(true);
        });
        for (const char *language : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
            I18nManager::load_language(language);
            Fixture test;
            test.record(RecordingPhase::Recording);
            for (const auto &state : {elevation::CAN_ELEVATE, elevation::STANDARD}) {
                elevation::set_environment_for_test({}, state, {});
                allow(state == elevation::STANDARD);
                test.toolbar->tell_admin_in_front();
                const std::unique_ptr<Toast> shown(notice());
                QVERIFY(shown && !shown->label->text().contains('{'));
                QCOMPARE(shown->label->text().count('\n'), 1);
                // No wider than a 1366 pixel screen even with windows at 150%.
                QVERIFY2(shown->label->width() >= shown->label->sizeHint().width() && shown->width() * 3 / 2 <= 1366, qPrintable(QString("%1: %2").arg(language).arg(shown->width())));
            }
        }
    }

    void theVolumeLineFitsEveryLanguage() {
        if (QGuiApplication::platformName() == "offscreen") QSKIP("no fonts");
        const auto restore = qScopeGuard([] { I18nManager::load_language("zh"); });
        for (const char *language : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
            I18nManager::load_language(language);
            RecordingOptions options;
            options.microphone_volume = 400;
            Fixture test(options);
            auto *menu = test.open(i18n_tr("录制麦克风", "GifRecordToolbar").toUtf8().constData());
            QVERIFY2(menu, language);
            for (auto *label : menu->findChildren<QLabel *>()) QVERIFY2(label->width() >= label->sizeHint().width(), qPrintable(QString("%1: %2").arg(language, label->text())));
            menu->close();
        }
    }
};

QTEST_MAIN(RecordToolbarTest)
#include "test_record_toolbar.moc"
