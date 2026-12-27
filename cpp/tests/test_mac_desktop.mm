// What only the real macOS desktop shows: which windows it lists, what its keyboard layouts type and the keys it reports.
#include "mac_test_video.h"
#include "capture/mac_screen_stream.h"
#include "capture/window_finder.h"
#include "core/input_hub.h"
#include "core/mac_front_app.h"
#include "core/mac_windows.h"
#include "core/permissions.h"
#include "core/platform_utils.h"
#include "gif/_widgets.h"
#include "gif/camera_bubble.h"
#include "gif/key_tracker.h"
#include "gif/mac_keys.h"
#include "gif/playback_toolbar.h"
#include "gif/record_toolbar.h"
#include "gif/record_window.h"
#include "settings/tool_settings.h"
#include <QApplication>
#include <QDialog>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <memory>
#include <unistd.h>
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

using namespace jietuba;

namespace {
// Marks the test's own keys: the listener leaves out those this program types.
constexpr quintptr TEST_MARKER = 0x4A425433;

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
        CGEventSetIntegerValueField(event, kCGEventSourceUserData, TEST_MARKER);
        CGEventPost(kCGHIDEventTap, event);
        CFRelease(event);
        QTest::qWait(30);
    }
}

void post_modifier(int code, CGEventFlags flags) {
    CGEventRef event = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(code), flags != 0);
    CGEventSetType(event, kCGEventFlagsChanged);
    CGEventSetFlags(event, flags);
    CGEventSetIntegerValueField(event, kCGEventSourceUserData, TEST_MARKER);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
    QTest::qWait(30);
}

void click(const QWidget &widget) {
    const QPoint at = widget.mapToGlobal(widget.rect().center());
    for (const auto type : {kCGEventMouseMoved, kCGEventLeftMouseDown, kCGEventLeftMouseUp}) {
        CGEventRef event = CGEventCreateMouseEvent(nullptr, type, CGPointMake(at.x(), at.y()), kCGMouseButtonLeft);
        CGEventSetIntegerValueField(event, kCGMouseEventClickState, 1);
        CGEventPost(kCGHIDEventTap, event);
        CFRelease(event);
        QTest::qWait(50);
    }
}

bool is_red(const mac::ScreenStream &recorded, const QPoint &at) {
    CVPixelBufferRef picture = recorded.copy_picture();
    if (!picture) return false;
    CVPixelBufferLockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
    const auto *bgra = static_cast<const uchar *>(CVPixelBufferGetBaseAddress(picture)) + size_t(at.y()) * CVPixelBufferGetBytesPerRow(picture) + size_t(at.x()) * 4;
    const bool red = bgra[2] > 180 && bgra[1] < 90 && bgra[0] < 90;
    CVPixelBufferUnlockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferRelease(picture);
    return red;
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
        // One the mouse goes through is not in the way of what is below it.
        QVERIFY(mac::set_click_through(pin->winId(), true));
        const auto through = at(*pin);
        QVERIFY(!through || through->hwnd != hit->hwnd);
        QVERIFY(mac::set_click_through(pin->winId(), false));
        // As a picture of the whole display is.
        pin->setGeometry(QGuiApplication::primaryScreen()->geometry());
        QTRY_VERIFY(at(*pin) && at(*pin)->picture);
        QCOMPARE(at(*pin)->hwnd, hit->hwnd);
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
            QCOMPARE(typed(kVK_Space, false, true), QString());
            for (const int code : std::initializer_list<int>{kVK_Return, kVK_Tab, kVK_Escape, kVK_Delete, kVK_ForwardDelete, kVK_LeftArrow, kVK_Home, kVK_F5, kVK_Shift, -1})
                QCOMPARE(typed(code), QString());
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
        // A modifier held long enough would count by itself, so no time passes.
        tracker.start(KeyDisplay::All, [] { return 0; });
        input_hub()->native->set_test_marker(TEST_MARKER);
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
        QTRY_COMPARE(taken(tracker).join(" | "), QStringLiteral(u"\"h\" | \"I\" | \"1\" | \"\u00E9\""));
        post_modifier(kVK_Command, kCGEventFlagMaskCommand | 0x8);
        post_modifier(kVK_Shift, kCGEventFlagMaskCommand | kCGEventFlagMaskShift | 0xA);
        post(kVK_ANSI_K, kCGEventFlagMaskCommand | kCGEventFlagMaskShift | 0xA);
        post_modifier(kVK_Shift, kCGEventFlagMaskCommand | 0x8);
        post_modifier(kVK_Command, 0);
        post(kVK_Delete);
        QTRY_COMPARE(taken(tracker).mid(4).join(" | "), QStringLiteral(u"\u21E7 \u2318 K | \u232B"));
        tracker.stop();
    }

    // As the clipboard window does. What is typed there is the program's own, though another one is in front.
    void aPanelOverAnotherProgramHasTheKeys() {
        NSRunningApplication *finder = [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.finder"].firstObject;
        QVERIFY(finder);
        QLineEdit panel;
        panel.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        panel.winId();
        mac::set_keeps_front(*panel.windowHandle(), true);
        QVERIFY(mac::activate_application(static_cast<quintptr>(finder.processIdentifier)));
        QTRY_VERIFY(!mac::program_in_front() && !mac::own_program_has_keys());
        panel.show();
        panel.activateWindow();
        QTRY_VERIFY(mac::own_program_has_keys());
        QTest::qWait(500);
        QVERIFY(!mac::program_in_front());
        QVERIFY(mac::own_program_has_keys());
        panel.hide();
        QTRY_VERIFY(!mac::own_program_has_keys());
    }

    // What is typed before the first picture is meant for the page as well.
    void theKeysAreBackBeforeTheRecordingBegins() {
        const QTemporaryDir out;
        auto *config = get_tool_settings_manager();
        config->set_app_setting("recording_format", "mp4");
        config->set_app_setting("recording_delay", 10);
        config->set_recording_save_location("custom");
        config->set_recording_save_path(out.path());
        const auto restore = qScopeGuard([config] {
            config->set_app_setting("recording_format", "gif");
            config->set_app_setting("recording_delay", 0);
            config->set_recording_save_location("screenshot");
            config->set_recording_save_path({});
        });
        NSRunningApplication *finder = [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.finder"].firstObject;
        QVERIFY(finder);
        const QPointer<GifRecordWindow> window = new GifRecordWindow(QRect(QGuiApplication::primaryScreen()->availableGeometry().center() - QPoint(160, 100), QSize(320, 200)));
        const auto close = qScopeGuard([&window] {
            if (window) window->close_all();
        });
        const auto button = [](const char *tooltip) -> QPushButton * {
            for (auto *widget : QApplication::topLevelWidgets())
                if (qobject_cast<RecordToolbar *>(widget))
                    for (auto *one : widget->findChildren<QPushButton *>())
                        if (one->toolTip() == QString::fromUtf8(tooltip)) return one;
            return nullptr;
        };
        QVERIFY(mac::activate_application(static_cast<quintptr>(finder.processIdentifier)));
        QTRY_VERIFY(!mac::program_in_front() && !mac::own_program_has_keys());
        QVERIFY(button("开始录制"));
        // Until it is on the screen a click reaches the wallpaper, and the system moves every window away.
        QVERIFY(QTest::qWaitForWindowExposed(button("开始录制")->window()));
        QTest::qWait(500);
        click(*button("开始录制"));
        QTRY_VERIFY(button("停止录制"));
        QTRY_VERIFY(!mac::own_program_has_keys());
        QTest::qWait(500);
        QVERIFY(!mac::own_program_has_keys() && !mac::program_in_front());
        // One that is disabled takes them as well.
        QVERIFY(button("按键显示") && !button("按键显示")->isEnabled());
        click(*button("按键显示"));
        QTRY_VERIFY(!mac::own_program_has_keys());
        // The countdown still runs, and can be stopped.
        click(*button("停止录制"));
        QTRY_VERIFY(button("开始录制"));
        window->close_all();
        QTRY_VERIFY(!window);
    }

    // As the recording toolbar, whose menus need them until the recording starts.
    void theKeysAClickOnAToolbarTakesGoBack() {
        NSRunningApplication *finder = [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.finder"].firstObject;
        QVERIFY(finder);
        QWidget toolbar(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        QPushButton button("Record", &toolbar);
        button.resize(120, 40);
        toolbar.resize(120, 40);
        toolbar.move(QGuiApplication::primaryScreen()->availableGeometry().center());
        toolbar.setFocusPolicy(Qt::NoFocus);
        set_keeps_front(toolbar);
        QSignalSpy clicked(&button, &QPushButton::clicked);
        QVERIFY(mac::activate_application(static_cast<quintptr>(finder.processIdentifier)));
        QTRY_VERIFY(!mac::program_in_front() && !mac::own_program_has_keys());
        toolbar.show();
        QTest::qWait(500);
        QVERIFY(!mac::own_program_has_keys());
        click(button);
        QTRY_COMPARE(clicked.count(), 1);
        QTRY_VERIFY(mac::own_program_has_keys());
        QVERIFY(!mac::program_in_front());
        give_keys_back();
        QTRY_VERIFY(!mac::own_program_has_keys());
        QVERIFY(!mac::program_in_front());
        QVERIFY(((__bridge NSView *)reinterpret_cast<void *>(toolbar.winId())).window.visible);
        // A dialog over it brings the whole program to the front, and nothing is left there as it closes.
        QDialog dialog(&toolbar);
        dialog.setWindowModality(Qt::WindowModal);
        dialog.open();
        QTRY_VERIFY(mac::program_in_front() && mac::own_program_has_keys());
        QTest::qWait(300);
        dialog.reject();
        QTRY_VERIFY(!mac::program_in_front() && !mac::own_program_has_keys());
        QVERIFY(toolbar.isVisible());
    }

    void noButtonIsCutOff() {
        // As in the program, which has its style sheet before any window.
        qApp->setStyleSheet("QToolTip { color: black; }");
        const auto restore = qScopeGuard([] { qApp->setStyleSheet({}); });
        PlaybackToolbar toolbar(PlaybackToolbar::Kind::Video);
        toolbar.show();
        QVERIFY(QTest::qWaitForWindowExposed(&toolbar));
        int seen = 0;
        for (const auto *button : toolbar.findChildren<QPushButton *>()) {
            if (!button->isVisible()) continue;
            ++seen;
            QVERIFY2(button->parentWidget()->rect().contains(button->geometry()), qPrintable(button->toolTip()));
        }
        QVERIFY(seen > 5);
    }

    void recordingIconsAreSharpOnADenseScreen() {
        const QIcon icon = svg_icon(QString::fromUtf8("麦克风.svg"), 22);
        QCOMPARE(icon.pixmap(QSize(22, 22), 2.0).size(), QSize(44, 44));
        QCOMPARE(icon.pixmap(QSize(22, 22), 1.0).size(), QSize(22, 22));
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

    // Though the program's other windows are left out of a recording.
    void theCameraIsRecordedWithTheScreen() {
        if (!permissions::allowed(permissions::Kind::ScreenRecording)) QSKIP("needs the Screen Recording permission");
        const QTemporaryDir dir;
        const Camera camera{dir.filePath("camera.mov"), "Camera"};
        QImage filmed(320, 180, QImage::Format_RGB32);
        filmed.fill(Qt::red);
        QVERIFY(mac_test::write_video(camera.id, filmed, 600));
        const QRect area(QGuiApplication::primaryScreen()->availableGeometry().center() - QPoint(200, 150), QSize(400, 300));
        mac::StreamSettings settings;
        settings.region = area;
        settings.program = getpid();
        const mac::ScreenStream recorded(settings);
        QCOMPARE(recorded.size(), area.size());
        CameraBubble bubble({QStringLiteral(JIETUBA_APP_PATH), "--camera-worker"});
        // The video starts again when it ends.
        QSignalSpy ended(&bubble, &CameraBubble::failed);
        connect(&bubble, &CameraBubble::failed, &bubble, [&](const QString &code) {
            if (code == "camera_missing") bubble.open(camera);
        });
        bubble.set_area(area);
        const QPoint middle = bubble.geometry().center() - area.topLeft();
        QVERIFY(!is_red(recorded, middle));
        bubble.open(camera);
        const bool shown = QTest::qWaitFor([&] { return is_red(recorded, middle); }, 15000);
        QVERIFY2(shown, ended.isEmpty() ? "" : qPrintable(ended.first().at(0).toString() + ' ' + ended.first().at(1).toString()));
        bubble.close_camera();
        QTRY_VERIFY(!is_red(recorded, middle));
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
