// What only the real macOS desktop shows: which windows it lists, what its keyboard layouts type and the keys it reports.
#include "capture/window_finder.h"
#include "core/input_hub.h"
#include "core/mac_windows.h"
#include "core/permissions.h"
#include "gif/cameras.h"
#include "gif/key_tracker.h"
#include "gif/mac_keys.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>
#include <memory>
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

using namespace jietuba;

namespace {
// Uses a keyboard layout of the system until destroyed.
class LayoutInUse {
public:
    explicit LayoutInUse(NSString *id) : before_(TISCopyCurrentKeyboardInputSource()) {
        NSArray *found = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef) @{(__bridge NSString *)kTISPropertyInputSourceID: id}, true));
        if (!found.count) return;
        wanted_ = (__bridge_retained TISInputSourceRef)found.firstObject;
        was_enabled_ = CFBooleanGetValue(static_cast<CFBooleanRef>(TISGetInputSourceProperty(wanted_, kTISPropertyInputSourceIsEnabled)));
        used = TISEnableInputSource(wanted_) == noErr && TISSelectInputSource(wanted_) == noErr;
        QTest::qWait(300);
    }
    ~LayoutInUse() {
        TISSelectInputSource(before_);
        CFRelease(before_);
        if (!wanted_) return;
        if (!was_enabled_) TISDisableInputSource(wanted_);
        CFRelease(wanted_);
        QTest::qWait(300);
    }
    bool used = false;
private:
    TISInputSourceRef before_, wanted_ = nullptr;
    bool was_enabled_ = true;
};

QString typed(int code, bool shift = false, bool option = false, bool caps_lock = false) {
    const auto key = mac::typed_by_key(code, shift, option, caps_lock);
    return key.accent ? "dead " + key.text : key.text;
}

void post(int code, CGEventFlags flags = 0) {
    for (const bool down : {true, false}) {
        CGEventRef event = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(code), down);
        CGEventSetFlags(event, flags);
        CGEventPost(kCGHIDEventTap, event);
        CFRelease(event);
        QTest::qWait(30);
    }
}

void post_modifier(int code, CGEventFlags flags) {
    CGEventRef event = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(code), flags != 0);
    CGEventSetType(event, kCGEventFlagsChanged);
    CGEventSetFlags(event, flags);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
    QTest::qWait(30);
}

QStringList taken(const KeyTracker &tracker) {
    QStringList all;
    for (const auto &stroke : tracker.recorded().strokes) all << (stroke.caps.isEmpty() ? '"' + stroke.text + '"' : stroke.caps.join(' '));
    return all;
}
}

class MacDesktopTests : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        if (QGuiApplication::platformName() != "cocoa") QSKIP("needs -platform cocoa");
        mac::install_window_behavior();
    }
    void cleanupTestCase() { close_input_hub(); }

    void pinsAreSelectableButOtherPanelsAreNot() {
        const QPoint middle = QGuiApplication::primaryScreen()->availableGeometry().center();
        const auto panel = [](const QRect &at) {
            auto window = std::make_unique<QWidget>(nullptr, Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
            window->setGeometry(at);
            window->show();
            return window;
        };
        const auto pin = panel({middle - QPoint(220, 60), QSize(200, 120)}), other = panel({middle + QPoint(20, -60), QSize(200, 120)});
        for (auto *window : {pin.get(), other.get()}) QVERIFY(QTest::qWaitForWindowExposed(window));
        WindowFinder finder;
        const auto at = [&](const QWidget &window) {
            finder.find_windows({pin->winId()});
            return finder.find_window_at_point_info(window.geometry().center().x(), window.geometry().center().y());
        };
        QTRY_VERIFY(at(*pin) && at(*pin)->picture);
        const auto hit = at(*pin);
        QCOMPARE(hit->hwnd, quintptr(mac::window_number(pin->winId())));
        const QRect place = pin->geometry();
        QCOMPARE(hit->rect, (WindowRect{place.x(), place.y(), place.x() + place.width(), place.y() + place.height()}));
        const auto below = at(*other);
        QVERIFY(!below || below->hwnd != quintptr(mac::window_number(other->winId())));
        finder.find_windows();
        for (const auto &window : finder.windows) QVERIFY(window.hwnd != hit->hwnd);
    }

    void keysTypeWhatTheLayoutSays() {
        {
            const LayoutInUse us(@"com.apple.keylayout.US");
            QVERIFY(us.used);
            QCOMPARE(typed(kVK_ANSI_A), "a");
            QCOMPARE(typed(kVK_ANSI_A, true), "A");
            QCOMPARE(typed(kVK_ANSI_A, false, false, true), "A");
            QCOMPARE(typed(kVK_ANSI_A, false, true), QStringLiteral(u"\u00E5"));
            QCOMPARE(typed(kVK_ANSI_E, false, true), QStringLiteral(u"dead \u00B4"));
            QCOMPARE(typed(kVK_ANSI_Keypad1), "1");
            QCOMPARE(typed(kVK_Space), " ");
            for (const int code : {kVK_Return, kVK_Tab, kVK_Escape, kVK_Delete, kVK_ForwardDelete, kVK_LeftArrow, kVK_Home, kVK_F5, kVK_Shift, -1}) QCOMPARE(typed(code), QString());
            QCOMPARE(key_label('S', kVK_ANSI_S), "S");
            QCOMPARE(key_label(0xBF, kVK_ANSI_Slash, true), "/");
            QCOMPARE(key_label(0x25, kVK_LeftArrow), QStringLiteral(u"\u2190"));
        }
        {
            const LayoutInUse french(@"com.apple.keylayout.French");
            QVERIFY(french.used);
            QCOMPARE(typed(kVK_ANSI_A), "q");
            QCOMPARE(typed(kVK_ANSI_2), QStringLiteral(u"\u00E9"));
            QCOMPARE(typed(kVK_ANSI_LeftBracket), "dead ^");
            QCOMPARE(key_label('2', kVK_ANSI_2), "2");
        }
        {
            const LayoutInUse german(@"com.apple.keylayout.German");
            QVERIFY(german.used);
            QCOMPARE(typed(kVK_ANSI_Y), "z");
            QCOMPARE(key_label(0xDB, kVK_ANSI_LeftBracket), QStringLiteral(u"\u00DC"));
            QCOMPARE(key_label(0xBD, kVK_ANSI_Minus), QStringLiteral(u"\u00DF"));
        }
        {
            const LayoutInUse russian(@"com.apple.keylayout.Russian");
            QVERIFY(russian.used);
            QCOMPARE(typed(kVK_ANSI_S), QStringLiteral(u"\u044B"));
            // Shortcuts are written in Latin letters.
            QCOMPARE(key_label('S', kVK_ANSI_S, true).size(), 1);
            QVERIFY(key_label('S', kVK_ANSI_S, true).at(0).script() == QChar::Script_Latin);
        }
    }

    // Typed into a field of this program, which shows what the system makes of the same keys.
    void whatIsTakenDownIsWhatWasTyped() {
        if (!permissions::allowed(permissions::Kind::Accessibility)) QSKIP("needs the Accessibility permission");
        const LayoutInUse us(@"com.apple.keylayout.US");
        QVERIFY(us.used);
        QLineEdit field;
        field.show();
        [NSApp activateIgnoringOtherApps:YES];
        field.activateWindow();
        field.setFocus();
        QVERIFY(QTest::qWaitForWindowActive(&field));
        KeyTracker tracker;
        QVERIFY(tracker.own_window_in_front());
        tracker.own_window_in_front = [] { return false; };
        QElapsedTimer clock;
        clock.start();
        tracker.start(KeyDisplay::All, [&clock] { return static_cast<int>(clock.elapsed()); });
        QTest::qWait(1000);
        post(kVK_ANSI_H);
        post_modifier(kVK_Shift, kCGEventFlagMaskShift | 0x2);
        post(kVK_ANSI_I, kCGEventFlagMaskShift | 0x2);
        post_modifier(kVK_Shift, 0);
        post(kVK_ANSI_Keypad1, kCGEventFlagMaskNumericPad);
        post_modifier(kVK_Option, kCGEventFlagMaskAlternate | 0x20);
        post(kVK_ANSI_E, kCGEventFlagMaskAlternate | 0x20);
        post_modifier(kVK_Option, 0);
        post(kVK_ANSI_E);
        QTRY_COMPARE(field.text(), QStringLiteral(u"hI1\u00E9"));
        QTRY_COMPARE(taken(tracker), (QStringList{"\"h\"", "\"I\"", "\"1\"", QStringLiteral(u"\"\u00E9\"")}));
        post_modifier(kVK_Command, kCGEventFlagMaskCommand | 0x8);
        post_modifier(kVK_Shift, kCGEventFlagMaskCommand | kCGEventFlagMaskShift | 0xA);
        post(kVK_ANSI_K, kCGEventFlagMaskCommand | kCGEventFlagMaskShift | 0xA);
        post_modifier(kVK_Shift, kCGEventFlagMaskCommand | 0x8);
        post_modifier(kVK_Command, 0);
        post(kVK_Delete);
        QTRY_COMPARE(taken(tracker).mid(4), (QStringList{QStringLiteral(u"\u21E7 \u2318 K"), QStringLiteral(u"\u232B")}));
        tracker.stop();
    }

    void keysHiddenByAPasswordAreToldOf() {
        if (!permissions::allowed(permissions::Kind::Accessibility)) QSKIP("needs the Accessibility permission");
        QVERIFY(!mac::keys_withheld());
        KeyTracker tracker;
        QSignalSpy hidden(&tracker, &KeyTracker::admin_in_front);
        tracker.start(KeyDisplay::Shortcuts, [] { return 0; });
        QTest::qWait(1500);
        QCOMPARE(hidden.count(), 0);
        EnableSecureEventInput();
        const bool told = QTest::qWaitFor([&] { return hidden.count() == 1; }, 5000);
        QTest::qWait(1500);
        DisableSecureEventInput();
        QVERIFY(told);
        QCOMPARE(hidden.count(), 1);
        tracker.stop();
    }

    void camerasAreListedWithoutOpeningThem() {
        for (const auto &camera : connected_cameras()) {
            QVERIFY(!camera.id.isEmpty());
            QVERIFY(!camera.name.isEmpty());
        }
    }
};

QTEST_MAIN(MacDesktopTests)
#include "test_mac_desktop.moc"
