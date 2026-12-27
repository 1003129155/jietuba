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
KeyStroke backspace(int time) {
    KeyStroke stroke{time, time, {"Backspace"}};
    stroke.deletes = true;
    return stroke;
}

QString shown(const std::vector<KeyPlate> &plates) {
    QStringList all;
    for (const auto &plate : plates) all << (plate.caps.isEmpty() ? '"' + plate.text + '"' : plate.caps.join('+')) + (plate.count > 1 ? QString(" x%1").arg(plate.count) : "");
    return all.join(" | ");
}

QStringList scenes(const std::vector<KeyStroke> &strokes, bool with_fading = false, const std::function<bool(const std::vector<KeyPlate> &)> &fits = [](const auto &) { return true; }) {
    QStringList all;
    for (const auto &scene : key_scenes(strokes, fits))
        if (scene.opacity == 1 || with_fading) all << QString("%1-%2 %3%4").arg(scene.start).arg(scene.end).arg(shown(scene.plates)).arg(scene.opacity < 1 ? QString(" at %1%").arg(qRound(scene.opacity * 100)) : "");
    return all;
}

// The marks of a moment over grey.
QImage picture_at(const PictureMarks &pictures, int ms, const QSize &size) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(QColor(128, 128, 128));
    QPainter painter(&image);
    for (const auto &mark : pictures.marks)
        if (mark.start <= ms * TICKS_PER_MS && ms * TICKS_PER_MS < mark.end) painter.drawImage(mark.position, pictures.images[mark.image]);
    return image;
}

// Where the picture differs from the grey.
QRect covered(const QImage &image) {
    QRect area;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (std::abs(qRed(image.pixel(x, y)) - 128) > 8) area |= QRect(x, y, 1, 1);
    return area;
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

    void everyKeyIncludesTheTextAsTyped() {
        Keyboard keyboard(KeyDisplay::All);
        keyboard.tap(1000, {'A'});
        keyboard.tap(1100, {SHIFT, 'A'});
        keyboard.tap(1200, {CAPS});
        keyboard.tap(1300, {'A'});
        keyboard.tap(1400, {ENTER});
        keyboard.tap(1500, {CTRL, 'A'});
        QCOMPARE(keyboard.taken(), (QStringList{"1000-1000 \"a\"", "1100-1100 \"A\"", "1200-1250 Caps Lock", "1300-1300 \"A\"", "1400-1450 Enter", "1500-1550 Ctrl+A"}));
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

    void accentsMakeTheLettersOfEachLanguage() {
        const struct {
            const char *accent, *text, *result;
        } cases[] = {
            {"´", "a", "á"}, {"`", "E", "È"}, {"^", "o", "ô"}, {"¨", "i", "ï"}, {"~", "n", "ñ"}, {"ˇ", "c", "č"}, {"°", "u", "ů"}, {"˝", "o", "ő"}, {"¸", "s", "ş"}, {"˛", "a", "ą"},
            {"΄", "α", "ά"}, {"΅", "ι", "ΐ"}, {"'", "e", "é"}, {"\"", "u", "ü"}, {"'", "c", "ç"}, {"'", "C", "Ç"},
            // Already on the letter, or typed next to it.
            {"^", "ê", "ê"}, {"'", "ç", "ç"}, {"^", "^x", "^x"}, {"^", "^", "^"},
            {"^", "ö", "^ö"}, {"", "e", "e"}, {"?", "e", "?e"},
        };
        for (const auto &one : cases) QCOMPARE(with_accent(QString::fromUtf8(one.accent), QString::fromUtf8(one.text)), QString::fromUtf8(one.result));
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

    void anElevatedInstanceHasNothingToLookFor() {
        const auto looks = std::make_shared<std::atomic<int>>(0);
        AdminFrontWatch watch;
        watch.interval = 5;
        watch.front_process = [looks]() -> quint32 { return ++*looks; };
        watch.is_elevated = [](quint32) { return true; };
        QSignalSpy found(&watch, &AdminFrontWatch::found);
        watch.start();
        QTest::qWait(100);
        QCOMPARE(looks->load(), 0);
        QCOMPARE(found.size(), 0);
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

    void modifiersShowOnceTheyAreHeld() {
        Keyboard keyboard(KeyDisplay::Shortcuts);
        keyboard.tap(1000, {CTRL});
        QCOMPARE(keyboard.taken(), QStringList());
        // Held for a click, and until a key is pressed.
        keyboard.press(2000, CTRL);
        keyboard.press(2500, CTRL);
        keyboard.release(3000, CTRL);
        keyboard.press(4000, CTRL);
        keyboard.press(4500, 'C');
        keyboard.release(4600, 'C');
        keyboard.release(6000, CTRL);
        // Win does something by itself; Shift does not.
        keyboard.tap(7000, {WIN});
        keyboard.press(8000, SHIFT);
        keyboard.release(9000, SHIFT);
        QCOMPARE(keyboard.taken(), (QStringList{"2300-3000 Ctrl", "4300-4500 Ctrl", "4500-4600 Ctrl+C", "7050-7050 Win"}));
    }

    void aKeyHeldDownIsOnePress() {
        Keyboard keyboard(KeyDisplay::All);
        keyboard.press(1000, CTRL);
        for (int time = 1000; time < 2000; time += 100) keyboard.press(time, 'Z');
        keyboard.release(2000, 'Z');
        keyboard.press(2200, 'Z');
        keyboard.release(2250, 'Z');
        keyboard.release(2300, CTRL);
        QCOMPARE(keyboard.taken(), (QStringList{"1000-2000 Ctrl+Z", "2200-2250 Ctrl+Z"}));
        // It goes on deleting and typing.
        for (int time = 3000; time < 3200; time += 100) keyboard.press(time, BACKSPACE);
        keyboard.release(3200, BACKSPACE);
        for (int time = 4000; time < 4200; time += 100) keyboard.press(time, 'A');
        QCOMPARE(keyboard.taken().mid(2), (QStringList{"3000-3000 Backspace", "3100-3200 Backspace again", "4000-4000 \"a\"", "4100-4100 \"a\" again"}));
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

    void keysAreNamedAsPrinted() {
        QCOMPARE(key_label('S'), "S");
        QCOMPARE(key_label('7'), "7");
        QCOMPARE(key_label(0x67), "Num 7");
        QCOMPARE(key_label(0x87), "F24");
        QCOMPARE(key_label(RIGHT), QString::fromUtf8("→"));
        // Volume up, and what an input method sends instead of the key.
        QCOMPARE(key_label(0xAF), QString());
        QCOMPARE(key_label(0xE5), QString());
        QCOMPARE(typed_text('A', false, false, false, 0).text.size(), 1);
        for (const quint32 key : {ENTER, TAB, ESC, F5, BACKSPACE}) QCOMPARE(typed_text(key, false, false, false).text, QString());
        // As in the menus of a Mac.
        const auto on_mac = [](quint32 vk) { return key_label(vk, -1, false, true); };
        QCOMPARE(QStringList({on_mac(ENTER), on_mac(TAB), on_mac(BACKSPACE), on_mac(ESC), on_mac(SPACE), on_mac(RIGHT), on_mac('S')}).join(' '),
                 QString::fromUtf8("\u21A9 \u21E5 \u232B Esc Space \u2192 S"));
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

    // ── What is shown of them ──

    void aShortcutStaysForAMomentAndFades() {
        QCOMPARE(scenes({shortcut(1000, 1200, {"Ctrl", "C"})}, true), (QStringList{"1000-3200 Ctrl+C", "3200-3250 Ctrl+C at 80%", "3250-3300 Ctrl+C at 60%", "3300-3350 Ctrl+C at 40%", "3350-3400 Ctrl+C at 20%"}));
        // Pressed again while it fades, all of it is back.
        QCOMPARE(scenes({shortcut(1000, 1200, {"F5"}), shortcut(3260, 3300, {"Esc"})}, true).mid(0, 4), (QStringList{"1000-3200 F5", "3200-3250 F5 at 80%", "3250-3260 F5 at 60%", "3260-5300 Esc"}));
    }

    void theSameShortcutAgainIsCounted() {
        QCOMPARE(scenes({shortcut(1000, 1050, {"Ctrl", "Z"}), shortcut(1300, 1350, {"Ctrl", "Z"}), shortcut(1600, 1650, {"Ctrl", "Z"}), shortcut(1900, 1950, {"Ctrl", "V"}), shortcut(2200, 2250, {"Ctrl", "Z"})}),
                 (QStringList{"1000-1300 Ctrl+Z", "1300-1600 Ctrl+Z x2", "1600-1900 Ctrl+Z x3", "1900-2200 Ctrl+Z x3 | Ctrl+V", "2200-4250 Ctrl+Z x3 | Ctrl+V | Ctrl+Z"}));
        // Not once it was gone.
        QCOMPARE(scenes({shortcut(1000, 1000, {"F5"}), shortcut(5000, 5000, {"F5"})}), (QStringList{"1000-3000 F5", "5000-7000 F5"}));
    }

    void theOldestMakesRoom() {
        const std::vector<KeyStroke> four{shortcut(0, 0, {"F1"}), shortcut(100, 100, {"F2"}), shortcut(200, 200, {"F3"}), shortcut(300, 300, {"F4"})};
        QCOMPARE(scenes(four).last(), "300-2300 F2 | F3 | F4");
        QCOMPARE(scenes(four, false, [](const auto &plates) { return plates.size() < 3; }).last(), "300-2300 F3 | F4");
        QCOMPARE(scenes({typed(0, "a"), typed(1, "b"), typed(2, "c"), typed(3, "d")}, false, [](const auto &plates) { return plates.back().text.size() < 4; }).last(), "3-2003 \"bcd\"");
    }

    void typingRunsTogetherUntilAnotherKey() {
        QCOMPARE(scenes({typed(0, "h"), typed(100, "i"), typed(200, " "), typed(300, "x"), backspace(400), shortcut(500, 500, {"Enter"}), typed(600, "y")}),
                 (QStringList{"0-100 \"h\"", "100-200 \"hi\"", "200-300 \"hi \"", "300-400 \"hi x\"", "400-500 \"hi \"", "500-600 \"hi \" | Enter", "600-2600 \"hi \" | Enter | \"y\""}));
        // Deleted to its beginning, the next Backspace is a key of its own; so is a lone space.
        QCOMPARE(scenes({typed(0, "h"), backspace(100), backspace(200), backspace(300), typed(400, " ")}), (QStringList{"0-100 \"h\"", "200-300 Backspace", "300-400 Backspace x2", "400-2400 Backspace x2 | Space"}));
        std::vector<KeyStroke> alphabet;
        for (int i = 0; i < 30; ++i) alphabet.push_back(typed(i, i < 26 ? QString(QChar('a' + i)) : QString::fromUcs4(U"\U0001F600", 1)));
        const auto text = key_scenes(alphabet, [](const auto &) { return true; }).back().plates.back().text;
        QCOMPARE(text.toUcs4().size(), MAX_TYPED_CHARACTERS);
        QVERIFY(text.startsWith("ghi") && !text.back().isHighSurrogate());
    }

    void heldModifiersBecomeTheShortcut() {
        KeyStroke held{1000, 1500, {"Ctrl"}};
        held.only_modifiers = true;
        QCOMPARE(scenes({held, shortcut(1500, 1600, {"Ctrl", "Shift", "S"})}), (QStringList{"1000-1500 Ctrl", "1500-3600 Ctrl+Shift+S"}));
        // Those let go stay beside what follows.
        QCOMPARE(scenes({held, shortcut(2000, 2000, {"F5"})}).last(), "2000-4000 Ctrl | F5");
    }

    // ── How it is drawn ──

    void thePlatesStandInTheMiddleOfTheChosenEdge() {
        const QSize size(1280, 720);
        const std::vector<KeyStroke> strokes{shortcut(1000, 1000, {"Ctrl", "C"})};
        const auto bottom = covered(picture_at(key_effects(strokes, size, false), 1500, size)), top = covered(picture_at(key_effects(strokes, size, true), 1500, size));
        QCOMPARE(bottom.height(), 47);
        QCOMPARE(bottom.size(), top.size());
        QVERIFY2(std::abs(bottom.center().x() - 640) <= 1 && std::abs(top.center().x() - 640) <= 1, qPrintable(QString::number(bottom.center().x())));
        QCOMPARE(top.top(), size.height() - 1 - bottom.bottom());
        QVERIFY(top.top() > 10 && top.bottom() < 100);
        QVERIFY(covered(picture_at(key_effects(strokes, size, false), 999, size)).isEmpty());
        QVERIFY(covered(picture_at(key_effects(strokes, size, false), 3200, size)).isEmpty());
    }

    void theirSizeFollowsTheRecording() {
        const std::vector<KeyStroke> strokes{shortcut(0, 0, {"F5"})};
        const auto height = [&](const QSize &size) { return covered(picture_at(key_effects(strokes, size, false), 100, size)).height(); };
        QCOMPARE(height({300, 200}), 30);
        QCOMPARE(height({3840, 2160}), 72);
        QCOMPARE(height({900, 1600}), 59);
        // Twice as large in a video with twice the pixels of the screen, which shows as much.
        const auto dense = [&](const QSize &size) { return covered(picture_at(key_effects(strokes, size, false, 2), 100, size)); };
        for (const auto &[size, expected] : {std::pair(QSize(600, 400), 60), std::pair(QSize(7680, 4320), 144), std::pair(QSize(1800, 3200), 118)}) {
            const auto area = dense(size);
            QVERIFY2(std::abs(area.height() - expected) <= 2, qPrintable(QString::number(area.height())));
            const auto plain = covered(picture_at(key_effects(strokes, size / 2, false), 100, size / 2));
            // The letters of a font are not spaced alike at every size.
            QVERIFY2(std::abs(area.width() - 2 * plain.width()) <= 8, qPrintable(QString("%1, %2").arg(area.width()).arg(plain.width())));
            QVERIFY2(std::abs(area.top() - 2 * plain.top()) <= 3, qPrintable(QString("%1, %2").arg(area.top()).arg(plain.top())));
        }
    }

    // The slices of a plate meet without a seam: along its upper edge there is one colour.
    void aPlateLooksLikeOnePiece() {
        const QSize size(1280, 720);
        std::vector<KeyStroke> strokes;
        for (const QChar c : QString("hello world")) strokes.push_back(typed(100, c));
        strokes.push_back(shortcut(200, 200, {"Ctrl", "Shift", "S"}));
        strokes.push_back(shortcut(300, 300, {"Ctrl", "Shift", "S"}));
        const auto pictures = key_effects(strokes, size, false);
        for (const int time : {150, 350}) {
            const auto image = picture_at(pictures, time, size);
            const auto area = covered(image);
            QVERIFY(area.width() > 100);
            const int y = area.top() + 4;
            QList<QPair<QRgb, int>> runs;
            for (int x = area.left() + 14; x < area.right() - 14; ++x) {
                if (runs.isEmpty() || runs.last().first != image.pixel(x, y)) runs.append({image.pixel(x, y), 0});
                ++runs.last().second;
            }
            // One plate, then the typing beside the shortcut with the round corners between them.
            if (time == 150) QCOMPARE(runs.size(), 1);
            else QVERIFY(runs.first().second > 60 && runs.last().second > 60 && qRed(runs.first().first) > qRed(runs.last().first) + 20);
        }
        // Shown again later it takes no more pictures.
        const auto once = strokes;
        for (auto stroke : once) {
            stroke.start += 10000;
            stroke.end += 10000;
            strokes.push_back(stroke);
        }
        const auto twice = key_effects(strokes, size, false);
        QCOMPARE(twice.images.size(), pictures.images.size());
        QCOMPARE(twice.marks.size(), 2 * pictures.marks.size());
        QVERIFY(std::is_sorted(pictures.marks.begin(), pictures.marks.end(), [](const auto &a, const auto &b) { return a.start < b.start; }));
    }

    void tooManyKeysStayInsideThePicture() {
        std::vector<KeyStroke> strokes;
        for (int i = 0; i < 3; ++i) strokes.push_back(shortcut(i, i, {"Win", "Ctrl", "Alt", "Shift", "Backspace"}));
        for (int i = 0; i < 40; ++i) strokes.push_back(typed(10 + i, "W"));
        for (const QSize size : {QSize(240, 160), QSize(400, 300), QSize(1000, 500)}) {
            const auto pictures = key_effects(strokes, size, false);
            for (const auto &mark : pictures.marks) QVERIFY(mark.start < mark.end);
            const auto image = picture_at(pictures, 1000, size);
            QCOMPARE(image.pixel(0, size.height() - 30), qRgb(128, 128, 128));
            QCOMPARE(image.pixel(size.width() - 1, size.height() - 30), qRgb(128, 128, 128));
        }
    }

    void anHourOfTypingIsPreparedAtOnce() {
        std::vector<KeyStroke> strokes;
        for (int i = 0; i < 20000; ++i) strokes.push_back(i % 40 == 39 ? shortcut(i * 180, i * 180 + 50, {"Ctrl", "S"}) : typed(i * 180, QString(QChar('a' + i * 7 % 26))));
        QFont font;
        font.setPixelSize(40);
        // Timed against measuring the text of every mark once, which a slow or busy machine slows down as well. It takes
        // about twice that at most, and more than six times where the widths are not remembered.
        bool quick = false;
        for (int attempt = 0; attempt < 3 && !quick; ++attempt) {
            QElapsedTimer clock;
            clock.start();
            const auto pictures = key_effects(strokes, {1920, 1080}, false);
            const auto elapsed = clock.restart();
            int width = 0;
            for (size_t i = 0; i < pictures.marks.size(); ++i) width += QFontMetrics(font).horizontalAdvance(QString(QChar('a' + int(i % 26))));
            const auto measuring = clock.elapsed();
            qInfo("%lld ms, measuring %lld ms, %zu images, %zu marks", elapsed, measuring, pictures.images.size(), pictures.marks.size());
            QVERIFY(width > 0);
            QVERIFY(pictures.images.size() < 400);
            quick = elapsed < 4 * measuring;
        }
        QVERIFY(quick);
    }

    void marksOfTwoKindsAreShownTogether() {
        QImage red(4, 4, QImage::Format_RGBA8888_Premultiplied), blue(red);
        red.fill(Qt::red);
        blue.fill(Qt::blue);
        PictureMarks marks{{red}, {{0, 10, 0, {0, 0}}, {20, 30, 0, {0, 0}}}};
        marks.append({{blue}, {{5, 25, 0, {8, 0}}}});
        QCOMPARE(marks.images.size(), 2);
        QStringList order;
        for (const auto &mark : marks.marks) order << QString("%1 #%2").arg(mark.start).arg(mark.image);
        QCOMPARE(order, (QStringList{"0 #0", "5 #1", "20 #0"}));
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

    void aRecordingWithoutKeysSaysSo() {
        const auto button_of = [](KeyDisplay wanted) {
            auto store = std::make_shared<gifrecorder::FrameStore>(64, 48, 10);
            const QByteArray grey(64 * 48 * 3, '\x80');
            jb_frame_store_push_rgb(store->handle(), reinterpret_cast<const uint8_t *>(grey.constData()), static_cast<size_t>(grey.size()), 0, nullptr, 0);
            FrameRecorder recorder;
            recorder.load_for_test(store);
            recorder.key_tracker().reset(wanted);
            GifPlayback playback(QRect(100, 100, 66, 50), &recorder, [](QWidget *) {});
            playback.start_playback();
            for (auto *one : playback.playback_toolbar()->findChildren<QPushButton *>())
                if (one->isVisible() && one->toolTip() == QString::fromUtf8("没有录到按键")) return one->isEnabled() ? "enabled" : "disabled";
            return "none";
        };
        QCOMPARE(button_of(KeyDisplay::All), "disabled");
        QCOMPARE(button_of(KeyDisplay::Off), "none");
    }
};

QTEST_MAIN(KeyDisplayTests)
#include "test_key_display.moc"
