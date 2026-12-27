// The pressed keys of a recording: which are taken down, what is shown of them and how it is drawn.
#include "gif/admin_front_watch.h"
#include "gif/composer.h"
#include "gif/frame_recorder.h"
#include "gif/gif_playback.h"
#include "gif/key_effects.h"
#include "gif/key_tracker.h"
#include "gif/playback_toolbar.h"
#include "core/elevation.h"
#include "core/i18n.h"
#include "core/native.h"
#include "settings/tool_settings.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QImageReader>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <atomic>
#include <semaphore>
#include <set>

using namespace jietuba;

namespace {
constexpr quint32 BACKSPACE = 0x08, TAB = 0x09, ENTER = 0x0D, CAPS = 0x14, ESC = 0x1B, SPACE = 0x20, RIGHT = 0x27, WIN = 0x5B, F5 = 0x74, SHIFT = 0xA0, CTRL = 0xA2, ALT = 0xA4, ALT_GR = 0xA5, DEAD = 0xDC;

// A keyboard as the hook tells of it: a press comes with the modifiers held before it.
struct Keyboard {
    explicit Keyboard(KeyDisplay wanted) {
        tracker.reset(wanted);
        tracker.mac = false;
        tracker.own_window_in_front = [this] { return own_window; };
        // Letters, with @ on AltGr+Q and a dead ^.
        tracker.typed = [](quint32 vk, bool shift, bool alt_gr, bool caps, int) -> TypedText {
            if (alt_gr) return {vk == 'Q' ? "@" : ""};
            if (vk == SPACE) return {" "};
            if (vk == DEAD) return {"^", true};
            if (vk < 'A' || vk > 'Z') return {};
            return {QString(shift != caps ? QChar(vk) : QChar(vk).toLower())};
        };
    }
    void press(int time, quint32 vk) {
        QStringList names;
        for (const auto &[name, keys] : MODIFIERS)
            if (std::any_of(keys.begin(), keys.end(), [this](quint32 key) { return held.count(key) != 0; })) names << name;
        tracker.add(time, vk, true, names);
        held.insert(vk);
    }
    void release(int time, quint32 vk) {
        tracker.add(time, vk, false, {});
        held.erase(vk);
    }
    // Pressed together and let go 50 ms later.
    void tap(int time, const std::vector<quint32> &keys) {
        for (const quint32 key : keys) press(time, key);
        for (auto key = keys.rbegin(); key != keys.rend(); ++key) release(time + 50, *key);
    }
    QStringList taken() const {
        QStringList all;
        for (const auto &stroke : tracker.recorded().strokes)
            all << QString("%1-%2 %3%4").arg(stroke.start).arg(stroke.end).arg(stroke.caps.isEmpty() ? '"' + stroke.text + '"' : stroke.caps.join('+')).arg(stroke.repeat ? " again" : "");
        return all;
    }
    // Windows adds a left Ctrl to AltGr.
    static inline const std::vector<std::pair<QString, std::vector<quint32>>> MODIFIERS{{"win", {WIN}}, {"ctrl", {CTRL, ALT_GR}}, {"alt", {ALT, ALT_GR}}, {"shift", {SHIFT}}};
    bool own_window = false;
    std::set<quint32> held;
    KeyTracker tracker;
};

KeyStroke shortcut(int start, int end, const QStringList &caps) { return {start, end, caps}; }
KeyStroke typed(int time, const QString &text) { return {time, time, {}, text}; }

QString shown(const std::vector<KeyPlate> &plates) {
    QStringList all;
    for (const auto &plate : plates) all << (plate.caps.isEmpty() ? '"' + plate.text + '"' : plate.caps.join('+')) + (plate.count > 1 ? QString(" x%1").arg(plate.count) : "");
    return all.join(" | ");
}
}

class KeyDisplayTests : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { I18nManager::load_language("zh"); }

    // ── Which keys are taken down ──

    void shortcutsDoNotIncludeWhatIsTyped() {
        Keyboard keyboard(KeyDisplay::Shortcuts);
        keyboard.tap(1000, {'A'});
        keyboard.tap(1100, {SHIFT, 'A'});
        for (const quint32 key : {SPACE, ENTER, BACKSPACE, RIGHT, TAB, CAPS}) keyboard.tap(1200, {key});
        keyboard.tap(1300, {SHIFT, BACKSPACE});
        QCOMPARE(keyboard.taken(), QStringList());
        keyboard.tap(2000, {CTRL, 'C'});
        keyboard.tap(2100, {SHIFT, ALT, CTRL, WIN, 'S'});
        keyboard.tap(2200, {F5});
        keyboard.tap(2300, {ESC});
        keyboard.tap(2400, {SHIFT, TAB});
        keyboard.tap(2500, {CTRL, SHIFT, RIGHT});
        QCOMPARE(keyboard.taken(), (QStringList{"2000-2050 Ctrl+C", "2100-2150 Win+Ctrl+Alt+Shift+S", "2200-2250 F5", "2300-2350 Esc", "2400-2450 Shift+Tab",
                                                QString::fromUtf8("2500-2550 Ctrl+Shift+→")}));
        QVERIFY(keyboard.tracker.recorded().wanted);
    }

    // The @ of a password on a European keyboard comes with Ctrl and Alt, and is no shortcut.
    void altGrTypesInsteadOfMakingAShortcut() {
        Keyboard shortcuts(KeyDisplay::Shortcuts), all(KeyDisplay::All);
        for (auto *keyboard : {&shortcuts, &all}) {
            keyboard->press(1000, ALT_GR);
            keyboard->press(1500, 'Q');
            keyboard->release(1550, 'Q');
            keyboard->release(1600, ALT_GR);
            // Where it types nothing it is an ordinary Alt.
            keyboard->tap(2000, {ALT_GR, 'M'});
            keyboard->tap(3000, {CTRL, ALT, 'Q'});
        }
        QCOMPARE(shortcuts.taken(), (QStringList{"2000-2050 Alt+M", "3000-3050 Ctrl+Alt+Q"}));
        QCOMPARE(all.taken(), (QStringList{"1500-1500 \"@\"", "2000-2050 Alt+M", "3000-3050 Ctrl+Alt+Q"}));
    }

    // Alt+Tab to an administrator program, where Alt is let go unseen.
    void anAltLetGoUnseenDoesNotStopAltGrFromTyping() {
        Keyboard keyboard(KeyDisplay::All);
        keyboard.press(1000, ALT);
        keyboard.tap(1100, {TAB});
        keyboard.held.clear();
        keyboard.tap(5000, {ALT_GR, 'Q'});
        QCOMPARE(keyboard.taken(), (QStringList{"1100-1150 Alt+Tab", "5000-5000 \"@\""}));
    }

    void anAccentGoesOnTheNextLetter() {
        Keyboard keyboard(KeyDisplay::All);
        const auto after_accent = [&keyboard](const std::vector<quint32> &keys) {
            const auto before = keyboard.taken().size();
            keyboard.tap(1000, {DEAD});
            keyboard.tap(2000, keys);
            return keyboard.taken().mid(before);
        };
        QCOMPARE(after_accent({'E'}), QStringList{QString::fromUtf8("2000-2000 \"ê\"")});
        QCOMPARE(after_accent({SHIFT, 'E'}), QStringList{QString::fromUtf8("2000-2000 \"Ê\"")});
        QCOMPARE(after_accent({SPACE}), QStringList{"2000-2000 \"^\""});
        QCOMPARE(after_accent({DEAD}), QStringList{"2000-2000 \"^^\""});
        QCOMPARE(after_accent({'X'}), QStringList{"2000-2000 \"^x\""});
        // The accent is taken back, not the letter before it.
        QCOMPARE(after_accent({BACKSPACE}), QStringList());
        QCOMPARE(after_accent({CTRL, 'E'}), QStringList{"2000-2050 Ctrl+E"});
        keyboard.tap(3000, {'E'});
        QCOMPARE(keyboard.taken().last(), "3000-3000 \"e\"");

        Keyboard shortcuts(KeyDisplay::Shortcuts);
        shortcuts.tap(1000, {DEAD});
        shortcuts.tap(1100, {'E'});
        QCOMPARE(shortcuts.taken(), QStringList());
    }

    // ── Administrator programs ──

    void anAdministratorProgramInFrontIsToldOfOnce() {
        const auto front = std::make_shared<std::atomic<quint32>>(5);
        const auto asked = std::make_shared<std::atomic<int>>(0);
        AdminFrontWatch watch;
        watch.interval = 5;
        watch.front_process = [front] { return front->load(); };
        watch.is_elevated = [asked](quint32 pid) {
            ++*asked;
            return pid == 7;
        };
        QSignalSpy found(&watch, &AdminFrontWatch::found);
        watch.start();
        QTest::qWait(100);
        QCOMPARE(found.size(), 0);
        // This process and the one in front, which stays the same.
        QCOMPARE(asked->load(), 2);
        watch.set_paused(true);
        front->store(7);
        QTest::qWait(100);
        QCOMPARE(found.size(), 0);
        watch.set_paused(false);
        QTRY_COMPARE(found.size(), 1);
        front->store(5);
        QTest::qWait(50);
        front->store(7);
        QTest::qWait(100);
        QCOMPARE(found.size(), 1);
        watch.start();
        QTRY_COMPARE(found.size(), 2);
    }

    // A look that hangs holds up nothing, and what it finds afterwards is no longer told.
    void aLookThatHangsIsNotWaitedFor() {
        const auto asked = std::make_shared<std::atomic<bool>>(false);
        const auto answer = std::make_shared<std::binary_semaphore>(0);
        const auto answered = std::make_shared<std::atomic<bool>>(false);
        auto watch = std::make_unique<AdminFrontWatch>();
        watch->interval = 5;
        watch->front_process = [] { return 7U; };
        watch->is_elevated = [=](quint32 pid) {
            if (pid != 7) return false;
            *asked = true;
            answer->acquire();
            *answered = true;
            return true;
        };
        QSignalSpy found(watch.get(), &AdminFrontWatch::found);
        watch->start();
        QTRY_VERIFY(asked->load());
        QElapsedTimer took;
        took.start();
        watch->set_paused(true);
        watch->set_paused(false);
        watch->stop();
        watch.reset();
        QVERIFY2(took.elapsed() < 100, qPrintable(QString::number(took.elapsed())));
        answer->release();
        QTRY_VERIFY(answered->load());
        QTest::qWait(50);
        QCOMPARE(found.size(), 0);
    }

    void theSystemTellsWhichProcessesAreElevated() {
        QCOMPARE(elevation::process_is_elevated(static_cast<quint32>(QCoreApplication::applicationPid())), elevation::elevation_state() == elevation::ELEVATED);
        QVERIFY(!elevation::process_is_elevated(0));
    }

    // The system takes the release of keys away as it locks the screen.
    void aMissedReleaseIsNotTakenForAKeyStillHeld() {
        Keyboard keyboard(KeyDisplay::All);
        keyboard.press(1000, WIN);
        keyboard.press(1050, 'L');
        keyboard.held.clear();
        keyboard.tap(9000, {'L'});
        keyboard.press(20000, F5);
        keyboard.tap(30000, {F5});
        QCOMPARE(keyboard.taken(), (QStringList{"1050-1050 Win+L", "9000-9000 \"l\"", "20000-20000 F5", "30000-30050 F5"}));
    }

    void whatGoesToOwnWindowsIsLeftOut() {
        Keyboard keyboard(KeyDisplay::All);
        keyboard.own_window = true;
        keyboard.tap(1000, {'A'});
        keyboard.tap(1100, {CTRL, 'Z'});
        keyboard.tap(1200, {ESC});
        keyboard.tap(1300, {ALT_GR, 'Q'});
        keyboard.press(1400, CTRL);
        keyboard.release(2400, CTRL);
        QCOMPARE(keyboard.taken(), QStringList());
        // Leaving the toolbar for the program to be shown.
        keyboard.tap(3000, {ALT, TAB});
        keyboard.tap(3100, {WIN, 'D'});
        QCOMPARE(keyboard.taken(), (QStringList{"3000-3050 Alt+Tab", "3100-3150 Win+D"}));
    }

    void theKeysOfAPauseAreLeftOut() {
        Keyboard keyboard(KeyDisplay::All);
        keyboard.tap(1000, {'A'});
        keyboard.tracker.set_paused(true);
        keyboard.tap(1500, {'B'});
        keyboard.tap(1500, {CAPS});
        keyboard.press(1500, CTRL);
        keyboard.tracker.set_paused(false);
        keyboard.tap(1600, {'C'});
        keyboard.release(1700, CTRL);
        keyboard.tap(1800, {'D'});
        QCOMPARE(keyboard.taken(), (QStringList{"1000-1000 \"a\"", "1600-1650 Ctrl+C", "1800-1800 \"D\""}));
    }

    void laterKeysMoveWithTheClock() {
        Keyboard keyboard(KeyDisplay::Shortcuts);
        keyboard.tap(1000, {F5});
        keyboard.press(2000, F5);
        keyboard.release(3100, F5);
        keyboard.tap(4000, {F5});
        keyboard.tracker.shift(-100, 3000);
        QCOMPARE(keyboard.taken(), (QStringList{"1000-1050 F5", "2000-3000 F5", "3900-3950 F5"}));
        keyboard.tracker.reset(KeyDisplay::Off);
        QCOMPARE(keyboard.taken(), QStringList());
        QVERIFY(!keyboard.tracker.recorded().wanted);
    }

    // Command, Control and Option come as ctrl, win and alt.
    void macShortcutsAreNamedByTheirSignsAndOptionTypes() {
        Keyboard keyboard(KeyDisplay::Shortcuts);
        keyboard.tracker.mac = true;
        const auto press = [&](int time, quint32 vk, const QStringList &held) {
            keyboard.tracker.add(time, vk, true, held);
            keyboard.tracker.add(time + 50, vk, false, {});
        };
        press(1000, 'C', {"ctrl"});
        press(1100, 'S', {"win", "ctrl", "alt", "shift"});
        press(1200, RIGHT, {"alt"});
        press(1300, 'Q', {"alt"});
        // Held down, with a long delay before it repeats.
        keyboard.tracker.add(2000, 'Z', true, {"ctrl"});
        keyboard.tracker.add(3800, 'Z', true, {"ctrl"});
        keyboard.tracker.add(3900, 'Z', false, {});
        QCOMPARE(keyboard.taken(), QStringList({QString::fromUtf8("1000-1050 ⌘+C"), QString::fromUtf8("1100-1150 ⌃+⌥+⇧+⌘+S"), QString::fromUtf8("1200-1250 ⌥+→"),
                                                QString::fromUtf8("2000-3900 ⌘+Z")}));

        // The right Option leaves a Command held with it alone.
        Keyboard all(KeyDisplay::All);
        all.tracker.mac = true;
        all.tracker.add(1000, ALT_GR, true, {});
        all.tracker.add(1500, 'Q', true, {"alt"});
        all.tracker.add(1550, 'Q', false, {});
        all.tracker.add(2000, CTRL, true, {"alt"});
        all.tracker.add(2100, 'Q', true, {"alt", "ctrl"});
        all.tracker.add(2150, 'Q', false, {});
        QCOMPARE(all.taken(), QStringList({"1500-1500 \"@\"", QString::fromUtf8("2100-2150 ⌥+⌘+Q")}));
        // Keys typed into this program are left out, whatever is held.
        all.own_window = true;
        all.tracker.add(3000, 'Q', true, {"ctrl"});
        all.tracker.add(3100, 'Q', true, {"alt"});
        QCOMPARE(all.taken().size(), 2);
    }

    // ── Playing back and saving a GIF ──

    void aGifIsPlayedAndSavedWithItsKeys_data() {
        QTest::addColumn<QString>("suffix");
        QTest::newRow("gif") << "gif";
        QTest::newRow("webp") << "webp";
    }
    void aGifIsPlayedAndSavedWithItsKeys() {
        QFETCH(const QString, suffix);
        const QSize size(320, 200);
        QTemporaryDir dir;
        auto *config = get_tool_settings_manager();
        config->set_screenshot_save_path(dir.path());
        config->set_recording_keys_at_top(false);
        auto store = std::make_shared<gifrecorder::FrameStore>(size.width(), size.height(), 10);
        const QByteArray grey(size.width() * size.height() * 3, '\x80');
        for (int i = 0; i < 6; ++i) QCOMPARE(jb_frame_store_push_rgb(store->handle(), reinterpret_cast<const uint8_t *>(grey.constData()), static_cast<size_t>(grey.size()), i * 100, nullptr, 0), 1);
        FrameRecorder recorder;
        recorder.load_for_test(store);
        recorder.key_tracker().reset(KeyDisplay::Shortcuts);
        recorder.key_tracker().own_window_in_front = [] { return false; };
        recorder.key_tracker().add(250, F5, true, {});

        GifPlayback playback(QRect(100, 100, size.width() + 2, size.height() + 2), &recorder, [](QWidget *) {});
        playback.start_playback(false, suffix == "webp" ? gifrecorder::AnimationFormat::WebP : gifrecorder::AnimationFormat::Gif);
        auto *toolbar = playback.playback_toolbar();
        QCOMPARE(toolbar->key_place(), KeyPlace::Bottom);
        MarkOverlay *layer = nullptr;
        for (auto *window : QApplication::topLevelWidgets())
            if (auto *one = qobject_cast<MarkOverlay *>(window); one && one->isVisible()) layer = one;
        QVERIFY(layer);
        QCOMPARE(layer->geometry(), QRect(QPoint(101, 101), size));
        const auto drawn = [&](int row) { return qAlpha(layer->grab().toImage().convertToFormat(QImage::Format_ARGB32).pixel(size.width() / 2 - 12, row)) > 100; };
        const int low = size.height() - 29, high = 29;
        QVERIFY(!drawn(low));
        emit toolbar->seek_requested(3);
        QTRY_VERIFY(drawn(low));

        QPushButton *button = nullptr;
        for (auto *one : toolbar->findChildren<QPushButton *>())
            if (one->toolTip() == QString::fromUtf8("按键显示")) button = one;
        QVERIFY(button && button->isVisible() && button->isEnabled());
        const auto choose = [&](const char *text) {
            QTest::mouseClick(button, Qt::LeftButton);
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            for (auto *action : menu->actions())
                if (action->text() == QString::fromUtf8(text)) action->trigger();
            menu->close();
        };
        choose("不显示按键");
        QVERIFY(!drawn(low) && !drawn(high));
        choose("显示在上方");
        QVERIFY(!drawn(low) && drawn(high));
        QVERIFY(config->get_recording_keys_at_top());

        QSignalSpy closed(&playback, &PlaybackController::finished);
        emit toolbar->save_requested();
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 20000);
        playback.teardown();
        const auto files = QDir(dir.path()).entryInfoList({"*." + suffix}, QDir::Files);
        QCOMPARE(files.size(), 1);
        QImageReader reader(files.first().filePath());
        QList<bool> with_keys;
        // Equal pictures in a row are one in a WebP, so this looks at times rather than numbers.
        for (int time = 0; reader.canRead();) {
            const auto image = reader.read().convertToFormat(QImage::Format_RGB32);
            const bool dark = qRed(image.pixel(size.width() / 2 - 12, high)) < 100;
            QCOMPARE(qRed(image.pixel(size.width() / 2 - 12, low)) < 100, false);
            for (int part = 0; part < reader.nextImageDelay() / 100; ++part, time += 100) with_keys << dark;
        }
        QCOMPARE(with_keys, (QList<bool>{false, false, false, true, true, true}));
        config->set_recording_keys_at_top(false);
    }
};

QTEST_MAIN(KeyDisplayTests)
#include "test_key_display.moc"
