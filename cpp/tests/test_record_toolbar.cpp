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

    // 100% in the middle, 400% at the end.
    void eachSoundHasItsOwnVolume() {
        RecordingOptions options;
        options.microphone = "default";
        Fixture test(options);
        for (const auto &[tip, volume] : {std::pair{"录制系统声音", &RecordingOptions::system_volume}, {"录制麦克风", &RecordingOptions::microphone_volume}}) {
            auto *menu = test.open(tip);
            auto *slider = menu->findChild<QSlider *>();
            QCOMPARE(slider->value() * 2, slider->maximum());
            for (const auto &[position, percent] : {std::pair{0, 0}, {slider->maximum() / 4, 50}, {slider->maximum(), 400}}) {
                slider->setValue(position);
                QCOMPARE(test.saved().*volume, percent);
                QCOMPARE(slider->parentWidget()->findChildren<QLabel *>().last()->text(), QString("%1%").arg(percent));
            }
            menu->close();
        }
        QCOMPARE(test.saved().system_volume, 400);
    }

    void theIconFollowsTheVoiceAndShowsALostMicrophone() {
        RecordingOptions options;
        options.microphone = "default";
        Fixture test(options);
        const auto idle = test.icon("录制麦克风");
        test.record(RecordingPhase::Recording);
        const auto green = [&test] {
            const auto image = test.icon("录制麦克风");
            int count = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const auto color = image.pixelColor(x, y);
                    if (color.alpha() > 200 && color.green() > color.red() + 60) ++count;
                }
            return count;
        };
        test.toolbar->show_microphone(0.0005, true);
        QCOMPARE(green(), 0);
        test.toolbar->show_microphone(0.02, true);
        const int quiet = green();
        test.toolbar->show_microphone(0.5, true);
        const int loud = green();
        QVERIFY2(quiet > 0 && loud > quiet, qPrintable(QString("%1 %2").arg(quiet).arg(loud)));
        // It falls slowly rather than flickering between two syllables.
        test.toolbar->show_microphone(0, true);
        QVERIFY(green() > 0 && green() < loud);
        test.toolbar->show_microphone(0, false);
        QVERIFY(test.button("麦克风已断开"));
        const auto lost = test.icon("麦克风已断开");
        QVERIFY(lost.pixelColor(lost.width() / 2, lost.height() / 2).red() > 150);
        test.toolbar->show_microphone(0.5, true);
        QVERIFY(!test.button("麦克风已断开"));
        test.record(RecordingPhase::Idle);
        QCOMPARE(test.icon("录制麦克风"), idle);
        // A message that arrives after the end changes nothing.
        test.toolbar->show_microphone(0.5, false);
        QCOMPARE(test.icon("录制麦克风"), idle);
    }

    void aGifHasNoMicrophone() {
        Fixture test;
        QVERIFY(test.button("录制麦克风")->isVisible());
        const_cast<RecordingSettings &>(test.toolbar->settings()).set_format(RecordingFormat::Gif);
        QVERIFY(!test.button("录制麦克风")->isVisible());
    }

    void theFormatIsChosenFromTheMenu() {
        Fixture test;
        auto *format = test.button("录制格式");
        const auto choose = [&](const QString &text) {
            auto *menu = test.open("录制格式");
            QStringList offered;
            for (auto *action : menu->actions()) offered << action->text();
            for (auto *action : menu->actions())
                if (action->text() == text) action->trigger();
            menu->close();
            return offered;
        };
        QCOMPARE(format->text(), "MP4");
        QCOMPARE(choose("WebP"), (QStringList{"GIF", "WebP", "MP4"}));
        QCOMPARE(format->text(), "WebP");
        QVERIFY(format->width() >= format->sizeHint().width());
        // Like a GIF: without sound and the choices of a video.
        for (const char *tip : {"画质", "录制系统声音", "录制麦克风"}) QVERIFY2(!test.button(tip)->isVisible(), tip);
        RecordToolbar next;
        QCOMPARE(next.settings().format(), RecordingFormat::WebP);
        for (const auto *button : next.findChildren<QPushButton *>())
            if (button->toolTip() == u("录制格式")) QCOMPARE(button->text(), "WebP");
    }

    void damagedVolumesFallBackAlone() {
        auto *config = get_tool_settings_manager();
        RecordingOptions().save_to_config(config);
        config->set_video_record_system_volume(401);
        config->set_video_record_microphone_volume(250);
        const auto options = RecordingOptions::from_config(config);
        QCOMPARE(options.system_volume, 100);
        QCOMPARE(options.microphone_volume, 250);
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
        QVERIFY(finished.wait(10000));
        QCOMPARE(state.size(), 1);
        QCOMPARE(state[0], (QVariantList{0.25, false, 1.5}));
        QFile args(folder.filePath("args.txt"));
        QVERIFY(args.open(QIODevice::ReadOnly));
        const QString line = QString::fromLocal8Bit(args.readAll());
        for (const char *part : {"--microphone id-1", "--microphone-name \"Desk mic\"", "--system-volume 50", "--microphone-volume 250"}) QVERIFY2(line.contains(part), qPrintable(line));
    }

    // Needs real fonts, so it runs on the desktop.
    // The camera is off in every new window, and can come and go while recording.
    void aCameraIsChosenFromTheMenu() {
        get_tool_settings_manager()->set_camera_circle(true);
        get_tool_settings_manager()->set_camera_mirror(false);
        Fixture test;
        QList<Camera> chosen;
        connect(test.toolbar.get(), &RecordToolbar::camera_selected, this, [&](const Camera &camera) {
            chosen << camera;
            test.toolbar->show_camera(camera);
        });
        QSignalSpy looks(test.toolbar.get(), &RecordToolbar::camera_look_changed), closed(test.toolbar.get(), &RecordToolbar::menu_closed);
        test.toolbar->list_cameras = [] { return std::vector<Camera>{{"cam-1", "Desk (USB & Co)"}, {"cam-2", "Lid"}}; };
        const auto off = test.icon("摄像头");
        auto *menu = test.open("摄像头");
        QVERIFY(menu);
        QCOMPARE(Fixture::checked(menu), (QStringList{u("不显示摄像头"), u("圆形")}));
        QTest::mouseClick(menu, Qt::LeftButton, {}, menu->actionGeometry(Fixture::entry(menu, "Desk (USB & Co)")).center());
        QCOMPARE(chosen.size(), 1);
        QCOMPARE(chosen.last().id, "cam-1");
        QVERIFY(closed.isEmpty());
        QTRY_COMPARE(closed.size(), 1);
        QVERIFY(test.icon("摄像头") != off);

        test.record(RecordingPhase::Preparing);
        QVERIFY(!test.button("摄像头")->isEnabled());
        test.record(RecordingPhase::Recording);
        menu = test.open("摄像头");
        QCOMPARE(Fixture::checked(menu), (QStringList{"Desk (USB & Co)", u("圆形")}));
        Fixture::entry(menu, u("矩形"))->trigger();
        menu->close();
        menu = test.open("摄像头");
        Fixture::entry(menu, u("镜像"))->trigger();
        menu->close();
        QCOMPARE(looks.size(), 2);
        menu = test.open("摄像头");
        QCOMPARE(Fixture::checked(menu), (QStringList{"Desk (USB & Co)", u("矩形"), u("镜像")}));
        Fixture::entry(menu, u("不显示摄像头"))->trigger();
        menu->close();
        QVERIFY(chosen.last().id.isEmpty());
        QCOMPARE(test.icon("摄像头"), off);

        test.record(RecordingPhase::Idle);
        test.toolbar->list_cameras = [] { return std::vector<Camera>(); };
        menu = test.open("摄像头");
        QVERIFY(!Fixture::entry(menu, u("没有找到摄像头"))->isEnabled());
        menu->close();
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

    void administratorProgramsAreToldOfNextToTheToolbar() {
        Fixture test;
        test.toolbar->tell_admin_in_front();
        QVERIFY(!notice());
        test.record(RecordingPhase::Recording);
        for (const bool below : {true, false}) {
            const QRect area = test.toolbar->screen()->geometry();
            test.toolbar->move(area.center() - test.toolbar->rect().center());
            test.toolbar->set_toolbar_side(below);
            test.toolbar->tell_admin_in_front();
            std::unique_ptr<Toast> shown(notice());
            QVERIFY(shown);
            QVERIFY(shown->label->text().startsWith(u(ON_MAC ? "有程序在使用安全输入，按键录不到\n" : "管理员程序里的按键录不到\n")));
            QVERIFY(below ? shown->y() > test.toolbar->geometry().bottom() : shown->geometry().bottom() < test.toolbar->y());
            shown.reset();
            // At the edge of the screen it takes the other side.
            test.toolbar->move(test.toolbar->x(), below ? area.bottom() - test.toolbar->height() : area.top());
            test.toolbar->tell_admin_in_front();
            shown.reset(notice());
            QVERIFY(shown && area.contains(shown->geometry()) && !shown->geometry().intersects(test.toolbar->geometry()));
        }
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
