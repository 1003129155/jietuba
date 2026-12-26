#include "clipboard_test_support.h"
#include "collage/collage_window.h"
#include "clipboard/controllers/clipboard_controller.h"
#include "clipboard/ui/dialogs/manage_dialog.h"
#include "clipboard/ui/panels/setting_panel.h"
#include "clipboard/ui/theme/themes.h"
#include "clipboard/ui/widgets/emoji_images.h"
#include "clipboard/ui/widgets/emoji_page.h"
#include "clipboard/ui/widgets/filter_bar.h"
#include "clipboard/ui/widgets/group_bar.h"
#include "clipboard/ui/widgets/item_delegate.h"
#include "clipboard/ui/widgets/item_drag.h"
#include "clipboard/ui/widgets/selection_bar.h"
#include "clipboard/ui/widgets/quick_edit_popup.h"
#include "clipboard/ui/windows/no_activate.h"
#include "core/i18n.h"
#include "core/platform_utils.h"
#include "core/ui_scale.h"
#include "pin/pin_file_card.h"
#include "pin/pin_manager.h"
#include "pin/pin_text_content.h"
#include "pin/pin_window.h"
#include "stub_input_hub.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/inputs.h"
#include <QBuffer>
#include <QCursor>
#include <QDateEdit>
#include <QDesktopServices>
#include <QDrag>
#include <QFile>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTest>
#include <QToolButton>
#include <QWindow>
#include <QWheelEvent>
#include <algorithm>
#include <atomic>
#include <memory>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include "mac_test_pasteboard.h"
#endif

using namespace clipboard_test;

// Fake windows in front: the one the clipboard window opened over, and another one.
constexpr quintptr FOCUS_HOST = 0x4242;
constexpr quintptr OTHER_WINDOW = 0x7777;

// 手势测试只记录拖动请求，避免在离屏 CI 中进入系统拖放循环。
class DragRecorderWindow : public ClipboardWindow {
public:
    QList<qint64> dragged;
    void start_item_drag(qint64 item_id) override { dragged << item_id; }
};

// Records the URLs the window asks the desktop to open.
class UrlCatcher : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void open(const QUrl &url) { urls << url; }
};

// The colour an icon is drawn in: that of its most opaque pixel.
QColor icon_color(const QIcon &icon) {
    const QImage image = icon.pixmap(32, 32).toImage();
    QColor best(Qt::transparent);
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (const QColor color = image.pixelColor(x, y); color.alpha() > best.alpha()) best = color.toRgb();
    return QColor(best.rgb());
}

#ifdef Q_OS_WIN
// Read through Win32: under the offscreen platform QClipboard is a private one, not the system's.
// Programs watching the clipboard open it for a moment after each change, so opening is retried.
QString system_clipboard_text() {
    QString text;
    bool opened = false;
    for (int attempt = 0; attempt < 100 && !(opened = OpenClipboard(nullptr)); ++attempt) Sleep(10);
    if (!opened) return text;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto *chars = static_cast<const wchar_t *>(GlobalLock(data))) {
            text = QString::fromWCharArray(chars);
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return text;
}
#else
QString system_clipboard_text() { return mac_test::pasteboard_text(); }
#endif

// How far two colors are apart, the largest difference of any channel.
int color_distance(const QColor &a, const QColor &b) {
    return std::max({std::abs(a.red() - b.red()), std::abs(a.green() - b.green()), std::abs(a.blue() - b.blue())});
}

// The clipboard window on a real database, offscreen: what a click, a key or a menu entry
// does to the list, the database and the paste.
class ClipboardWindowTests : public QObject {
    Q_OBJECT
    Environment env_;
    std::unique_ptr<ClipboardWindow> window_;
    UrlCatcher urls_;

    ClipboardManager &manager() { return ClipboardManager::instance(); }

    ClipboardWindow *open_window() {
        window_ = std::make_unique<ClipboardWindow>();
        window_->show();
        QApplication::processEvents();
        return window_.get();
    }

    // Through the period button's menu, as the user picks one.
    void pick_period(const QString &name) {
        MenuPicker picker(name);
        window_->filter_bar->time_button->click();
        QTRY_VERIFY(picker.picked);
    }

    QList<qint64> row_ids() const {
        QList<qint64> ids;
        for (int row = 0; row < window_->list_widget->count(); ++row) ids << window_->list_widget->item(row)->data(Qt::UserRole).toLongLong();
        return ids;
    }

    int row_of(qint64 item_id) const { return static_cast<int>(row_ids().indexOf(item_id)); }

    QPoint row_center(qint64 item_id) const {
        return window_->list_widget->visualItemRect(window_->list_widget->item(row_of(item_id))).center();
    }

    void click(qint64 item_id, Qt::MouseButton button = Qt::LeftButton, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        QTest::mouseClick(window_->list_widget->viewport(), button, modifiers, row_center(item_id));
    }

    bool key(int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        ClipboardShortcutHandler handler(window_.get());
        QKeyEvent event(QEvent::KeyPress, key, modifiers);
        return handler.handle_key(&event);
    }

    SettingPanel *open_gear_panel() {
        window_->menu_btn->click();
        return window_->settings_panel();
    }

    void right_click_pick(qint64 item_id, const QString &entry, MenuPicker **picker_out = nullptr) {
        auto *picker = new MenuPicker(entry);
        picker->setParent(this);
        emit window_->list_widget->customContextMenuRequested(row_center(item_id));
        QVERIFY(picker->shown);
        if (picker_out) *picker_out = picker;
    }

    QString write_file(const QString &name, const QByteArray &data = "x") {
        QFile file(env_.dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) return {};
        return QDir::toNativeSeparators(file.fileName());
    }

    QString write_picture(const QString &name, const QSize &size) {
        QImage image(size, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        const QString path = env_.dir.filePath(name);
        return image.save(path) ? QDir::toNativeSeparators(path) : QString();
    }

    static QList<PinWindow *> pins() { return PinManager::instance()->get_all_pins(); }

    // Opened with Don't Take Focus on; host is the window in front, nullopt when none can keep the focus.
    ClipboardWindow *open_without_focus(StubHub &stub, std::optional<quintptr> host = FOCUS_HOST) {
        env_.config->set_clipboard_no_activate(true);
        no_activate::set_focus_host_for_test([host] { return host; });
        window_ = std::make_unique<ClipboardWindow>();
        window_->set_input_hub(stub.hub.get());
        window_->show();
        return window_.get();
    }

private slots:
    void initTestCase() {
        QVERIFY(env_.init(this));
        // Links too: an unhandled scheme would open the real browser.
        for (const char *scheme : {"file", "http", "https"}) QDesktopServices::setUrlHandler(scheme, &urls_, "open");
    }

    void init() {
        QVERIFY(env_.fresh_database());
        env_.config->set_clipboard_close_after_paste(false);
        env_.config->set_clipboard_close_on_click_outside(false);
        env_.config->set_clipboard_no_activate(false);
        env_.config->set_clipboard_auto_paste(true);
        env_.config->set_clipboard_move_to_top_on_paste(true);
        env_.config->set_clipboard_show_metadata(true);
        env_.config->set_clipboard_display_lines(1);
        env_.config->set_clipboard_preserve_search(false);
        env_.config->set_app_setting("clipboard_paste_with_html", true);
        env_.config->set_clipboard_multi_paste_keep_merged(false);
        env_.config->set_clipboard_group_bar_position("right");
        env_.config->set_clipboard_open_position("cursor");
        env_.config->set_inapp_clipboard_pick_mode("both");
        env_.config->set_clipboard_emoji_recent({});
        env_.config->set_clipboard_emoji_strip_open(true);
        urls_.urls.clear();
    }

    void cleanup() {
        QTest::qWait(80);
        if (window_) window_->close();
        window_.reset();
        no_activate::set_focus_host_for_test({});
        if (auto *dialog = get_existing_manage_dialog()) {
            dialog->hide();
            destroy_manage_dialog();
        }
        QApplication::processEvents();
    }

    void cleanupTestCase() {
        for (const char *scheme : {"file", "http", "https"}) QDesktopServices::unsetUrlHandler(scheme);
    }

    // A change made in the manage window opened from the group bar reloads the list, as one opened
    // from the window itself does.
    void theGroupBarPassesManageChangesToTheList() {
        auto *window = open_window();
        const int before = window->list_widget->count();
        QVERIFY(manager().add_item("added in the manage window", "text"));
        QApplication::processEvents();
        QCOMPARE(window->list_widget->count(), before);
        window->group_bar->on_manage_data_changed();
        QTRY_COMPARE(window->list_widget->count(), before + 1);
    }

    void theListShowsTheHistoryAndPaints() {
        const auto ids = add_texts({"first", "second\nwith a second line"});
        QVERIFY(manager().add_item(file_payload({"C:\\docs\\a.txt", "C:\\docs\\b.txt"}), "file"));
        QVERIFY(manager().add_item("[10x10]", "image"));
        QVERIFY(manager().toggle_pin(ids[0]));
        auto *window = open_window();
        QCOMPARE(window->list_widget->count(), 4);
        QCOMPARE(row_ids().first(), ids[0]);
        QVERIFY(!window->grab().isNull());
        // Every look of the rows paints: no metadata, larger font and image sizes, opacity.
        for (bool metadata : {false, true}) {
            env_.config->set_clipboard_show_metadata(metadata);
            window->load_settings();
            QVERIFY(!window->grab().isNull());
        }
    }

    void hidingTheWindowDropsDecodedThumbnails() {
        const auto image = manager().add_item("[24x16]", "image");
        QVERIFY(image);
        auto *window = open_window();
        auto *row = window->list_widget->item(row_of(*image));
        QVERIFY(row);
        auto item = row->data(ROLE_ITEM_DATA).value<ClipboardItem>();
        QImage picture(24, 16, QImage::Format_RGB32);
        picture.fill(Qt::darkCyan);
        QByteArray png;
        QBuffer buffer(&png);
        QVERIFY(buffer.open(QIODevice::WriteOnly) && picture.save(&buffer, "PNG"));
        item.thumbnail = "data:image/png;base64," + QString::fromLatin1(png.toBase64());
        row->setData(ROLE_ITEM_DATA, QVariant::fromValue(item));
        ClipboardItemDelegate::clear_thumb_cache();
        QVERIFY(!window->grab().isNull());
        QCOMPARE(ClipboardItemDelegate::cached_thumb_count(), 1);
        window->hide();
        QCOMPARE(ClipboardItemDelegate::cached_thumb_count(), 0);
    }

    void moreRowsLoadWhenScrolledToTheEnd() {
        QStringList texts;
        for (int i = 0; i < 120; ++i) texts << QString("entry %1").arg(i);
        add_texts(texts);
        auto *window = open_window();
        QTRY_VERIFY(window->list_widget->count() >= 38);
        const int before = window->list_widget->count();
        QScrollBar *bar = window->list_widget->verticalScrollBar();
        QTRY_VERIFY(bar->maximum() > 0);
        bar->setValue(bar->maximum());
        QTRY_VERIFY(window->list_widget->count() > before);
    }

    void aClickPastesAndMovesTheRowUp() {
        const auto ids = add_texts({"older", "newer"});
        auto *window = open_window();
        QSignalSpy pasted(window, &ClipboardWindow::item_pasted);
        click(ids[0]);
        QCOMPARE(pasted.size(), 1);
        QCOMPARE(pasted.first().first().toLongLong(), ids[0]);
        QCOMPARE(row_ids(), (QList<qint64>{ids[0], ids[1]}));
        QTRY_COMPARE(env_.pastes.size(), 1);
        // With close-after-paste on, the window closes.
        env_.config->set_clipboard_close_after_paste(true);
        click(ids[1]);
        QVERIFY(!window->isVisible());
    }

    void anotherWindowTakingTheFocusClosesItOnlyWithItsSwitch() {
        add_texts({"a"});
        QWidget other;
        other.setGeometry(1200, 600, 100, 100);
        other.show();
        auto *window = open_window();
        const auto switch_to = [](QWidget *target) {
            target->activateWindow();
            QTRY_VERIFY(target->isActiveWindow());
        };
        // Closing after paste alone does not close it on leaving.
        env_.config->set_clipboard_close_after_paste(true);
        switch_to(window);
        switch_to(&other);
        QTest::qWait(200);
        QVERIFY(window->isVisible());

        env_.config->set_clipboard_close_after_paste(false);
        env_.config->set_clipboard_close_on_click_outside(true);
        switch_to(window);
        switch_to(&other);
        QTRY_VERIFY(!window->isVisible());
    }

    void afterAPasteThatKeepsItOpenAClickOutsideClosesIt() {
#ifndef Q_OS_WIN
        QSKIP("clicks outside come from the system there, not from the hub");
#endif
        const auto ids = add_texts({"older", "newer"});
        env_.config->set_clipboard_close_on_click_outside(true);
        StubHub stub(ClipboardWindow::CLICK_WATCHER);
        window_ = std::make_unique<ClipboardWindow>();
        window_->set_input_hub(stub.hub.get());
        window_->show();
        auto *window = window_.get();
        QTRY_VERIFY(window->isActiveWindow());
        QVERIFY(stub.native->mouse_watchers.isEmpty());

        click(ids[0]);
        QTRY_COMPARE(env_.pastes.size(), 1);
        QCOMPARE(stub.native->mouse_watchers, QStringList{ClipboardWindow::CLICK_WATCHER});
        // The paste target taking the focus is not a click outside.
        QWidget target;
        target.setGeometry(1200, 600, 100, 100);
        target.show();
        target.activateWindow();
        QTRY_VERIFY(target.isActiveWindow());
        QTest::qWait(200);
        QVERIFY(window->isVisible());

        // A press on it, a release outside and another watcher's press keep it.
        const auto outside = [window] { return window->frameGeometry().bottomRight() + QPoint(30, 30); };
        stub.button(0, true, window->frameGeometry().center());
        stub.button(0, false, outside());
        stub.button(0, true, outside(), "someone else");
        QCoreApplication::processEvents();
        QVERIFY(window->isVisible());

        stub.button(2, true, outside());
        QTRY_VERIFY(!window->isVisible());
        QVERIFY(stub.native->mouse_watchers.isEmpty());

        // Back in the window after a paste, leaving it is a click elsewhere again.
        window->show();
        window->activateWindow();
        QTRY_VERIFY(window->isActiveWindow());
        click(ids[0]);
        QTRY_COMPARE(stub.native->mouse_watchers, QStringList{ClipboardWindow::CLICK_WATCHER});
        target.activateWindow();
        QTRY_VERIFY(target.isActiveWindow());
        window->activateWindow();
        QTRY_VERIFY(window->isActiveWindow());
        QVERIFY(stub.native->mouse_watchers.isEmpty());
        target.activateWindow();
        QTRY_VERIFY(!window->isVisible());
    }

    void withoutDontTakeFocusTheWindowOpensAsBefore() {
        const auto ids = add_texts({"a"});
        StubHub stub(ClipboardWindow::KEY_WATCHER);
        no_activate::set_focus_host_for_test([] { return std::optional<quintptr>(FOCUS_HOST); });
        window_ = std::make_unique<ClipboardWindow>();
        window_->set_input_hub(stub.hub.get());
        window_->show();
        QVERIFY(!window_->shows_without_focus());
        QTRY_VERIFY(window_->isActiveWindow());
        QCOMPARE(stub.native->claims_made, 0);
        QVERIFY(stub.native->mouse_watchers.isEmpty());
        QVERIFY(stub.native->foreground_watchers.isEmpty());
        QVERIFY(!window_->testAttribute(Qt::WA_AlwaysShowToolTips));
        click(ids[0]);
        QTRY_COMPARE(env_.kept_focus, QList<bool>{false});
    }

    void withNothingToKeepTheFocusTheWindowTakesIt() {
        add_texts({"a"});
        StubHub stub(ClipboardWindow::KEY_WATCHER);
        // No window in front, one of this program, or one with higher rights.
        auto *window = open_without_focus(stub, std::nullopt);
        QVERIFY(!window->shows_without_focus());
        window->hide();
        // Over a capture the capture keeps its keys.
        QWidget capture;
        capture.show();
        window->winId();
        window->windowHandle()->setTransientParent(capture.windowHandle());
        no_activate::set_focus_host_for_test([] { return std::optional<quintptr>(FOCUS_HOST); });
        window->show();
        QVERIFY(!window->shows_without_focus());
        window->hide();
        window->windowHandle()->setTransientParent(nullptr);
        QCOMPARE(stub.native->claims_made, 0);
    }

    void theClaimHoldsTheKeysTheWindowUses() {
#ifndef Q_OS_WIN
        QSKIP("keys for a window without the focus are claimed through the Windows keyboard hook");
#else
        const QList<KeyBinding> bindings{{Qt::Key_F, Qt::ControlModifier}, {Qt::Key_Tab, Qt::NoModifier}, {Qt::Key_Semicolon, Qt::ControlModifier}};
        const auto keys = no_activate::claimed_keys(bindings);
        const auto claims = [&keys](const QStringList &modifiers, quint32 vk) {
            return std::find(keys.begin(), keys.end(), std::make_pair(modifiers, vk)) != keys.end();
        };
        for (quint32 vk : {quint32(VK_UP), quint32(VK_DOWN), quint32(VK_LEFT), quint32(VK_RIGHT), quint32(VK_RETURN), quint32(VK_ESCAPE),
                           quint32(VK_SPACE), quint32(VK_TAB), quint32(VK_DELETE), quint32(VK_BACK), quint32('A'), quint32('Z'), quint32('1'),
                           quint32(VK_NUMPAD5), quint32(VK_OEM_COMMA)}) {
            QVERIFY2(claims({}, vk), qPrintable(QString::number(vk, 16)));
            QVERIFY2(claims({"shift"}, vk), qPrintable(QString::number(vk, 16)));
        }
        QVERIFY2(claims({"ctrl"}, 'F'), "the search key");
        QVERIFY2(!claims({"ctrl"}, VK_OEM_1), "a binding on a key without a fixed code stays out");
        // Function, system, modifier and media keys and other combinations stay with the program in front.
        for (quint32 vk : {quint32(VK_F1), quint32(VK_F2), quint32(VK_SNAPSHOT), quint32(VK_LWIN), quint32(VK_SHIFT), quint32(VK_CONTROL),
                           quint32(VK_MENU), quint32(VK_CAPITAL), quint32(VK_VOLUME_UP), quint32(VK_APPS)})
            QVERIFY2(!claims({}, vk), qPrintable(QString::number(vk, 16)));
        QVERIFY(!claims({"ctrl"}, 'V'));
        QVERIFY(!claims({"alt"}, VK_TAB));
#endif
    }

    void aClaimedKeyBecomesTheEventAFocusedWindowGets() {
#ifndef Q_OS_WIN
        QSKIP("keys for a window without the focus are claimed through the Windows keyboard hook");
#else
        const auto down = no_activate::key_event(VK_DOWN, true, {"shift"}, true);
        QVERIFY(down);
        QCOMPARE(down->type(), QEvent::KeyPress);
        QCOMPARE(down->key(), int(Qt::Key_Down));
        QCOMPARE(down->modifiers(), Qt::KeyboardModifiers(Qt::ShiftModifier));
        QVERIFY(down->isAutoRepeat());
        const auto search = no_activate::key_event('F', false, {"ctrl"}, false);
        QCOMPARE(search->type(), QEvent::KeyRelease);
        QCOMPARE(search->key(), int(Qt::Key_F));
        QCOMPARE(search->modifiers(), Qt::KeyboardModifiers(Qt::ControlModifier));
        QVERIFY(search->text().isEmpty());
        QCOMPARE(no_activate::key_event(VK_TAB, true, {"shift"}, false)->key(), int(Qt::Key_Backtab));
        const auto keypad = no_activate::key_event(VK_NUMPAD3, true, {}, false);
        QCOMPARE(keypad->key(), int(Qt::Key_3));
        QCOMPARE(keypad->modifiers(), Qt::KeyboardModifiers(Qt::KeypadModifier));
        const auto letter = no_activate::key_event('Q', true, {}, false);
        QCOMPARE(letter->key(), int(Qt::Key_Q));
        QVERIFY2(!letter->text().isEmpty(), "letters type in the layout of the program in front");
        // A shifted digit is named by what it types, so it is no direct pick.
        const auto shifted = no_activate::key_event('1', true, {"shift"}, false);
        QCOMPARE(shifted->text().size(), 1);
        QCOMPARE(shifted->key(), int(shifted->text().at(0).toUpper().unicode()));
        QVERIFY(!no_activate::key_event(VK_LAUNCH_MAIL, true, {}, false));
#endif
    }

    // Desktop: the offscreen platform activates every window it shows.
    void withDontTakeFocusTheProgramInFrontKeepsTheFocus() {
#ifndef Q_OS_WIN
        QSKIP("keys for a window without the focus are claimed through the Windows keyboard hook");
#else
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const auto ids = add_texts({"older", "newer"});
        StubHub stub(ClipboardWindow::KEY_WATCHER);
        const auto hide_first = qScopeGuard([this] { if (window_) window_->hide(); });
        auto *window = open_without_focus(stub);
        QVERIFY(window->shows_without_focus());
        QTest::qWait(50);
        QVERIFY(!window->isActiveWindow());
        const auto hwnd = reinterpret_cast<HWND>(window->winId());
        QVERIFY(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOACTIVATE);
        QCOMPARE(SendMessageW(hwnd, WM_MOUSEACTIVATE, reinterpret_cast<WPARAM>(hwnd), MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN)), LRESULT(MA_NOACTIVATE));
        QVERIFY(window->testAttribute(Qt::WA_AlwaysShowToolTips));
        QCOMPARE(stub.native->key_claimant, QString(ClipboardWindow::KEY_WATCHER));
        QVERIFY(stub.native->claims({}, VK_DOWN));
        QVERIFY(stub.native->claims({"ctrl"}, 'F'));
        QVERIFY(stub.native->mouse_watchers.contains(ClipboardWindow::NO_ACTIVATE_WATCHER));
        QVERIFY(stub.native->foreground_watchers.contains(ClipboardWindow::NO_ACTIVATE_WATCHER));

        // Claimed keys work the list as typed keys do.
        stub.tap(VK_DOWN);
        QTRY_COMPARE(window->selection_manager->cursor_id(), std::optional<qint64>(ids[1]));
        stub.tap(VK_DOWN);
        QTRY_COMPARE(window->selection_manager->cursor_id(), std::optional<qint64>(ids[0]));
        stub.tap('1', {"shift"});
        QTest::qWait(50);
        QVERIFY2(window->isVisible(), "Shift+1 picks nothing, as in a focused window");
        stub.tap(VK_UP, {"shift"});
        QTRY_VERIFY(window->selection_manager->has_marks());
        stub.tap(VK_ESCAPE);
        QTRY_VERIFY(!window->selection_manager->has_marks());
        QVERIFY(window->isVisible());
        stub.tap(VK_ESCAPE);
        QTRY_VERIFY(!window->isVisible());

        QVERIFY(!window->shows_without_focus());
        QVERIFY(stub.native->key_claimant.isEmpty());
        QVERIFY(!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOACTIVATE));
        QVERIFY(!window->testAttribute(Qt::WA_AlwaysShowToolTips));
        QVERIFY(stub.native->mouse_watchers.isEmpty());
        QVERIFY(stub.native->foreground_watchers.isEmpty());

        // The program in front kept the focus, so a composition of its input method would take the paste's keys.
        window->show();
        stub.tap('1');
        QTRY_COMPARE(env_.kept_focus, QList<bool>{true});
#endif
    }

    void withoutFocusEscDuringADragOnlyCancelsIt() {
#ifndef Q_OS_WIN
        QSKIP("keys for a window without the focus are claimed through the Windows keyboard hook");
#else
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        env_.config->set_clipboard_close_on_click_outside(true);
        env_.config->set_clipboard_close_after_paste(true);
        const auto ids = add_texts({"dragged"});
        StubHub stub(ClipboardWindow::KEY_WATCHER);
        const auto hide_first = qScopeGuard([this] { if (window_) window_->hide(); });
        auto *window = open_without_focus(stub);
        QVERIFY(window->claims_keys());
        int cancels = 0;
        set_drag_loop_for_test(
            [&](QDrag *) {
                stub.tap(VK_RETURN);
                stub.tap(VK_ESCAPE);
                QTest::qWaitFor([&] { return cancels > 0; }, 2000);
                return Qt::IgnoreAction;
            },
            [&] { ++cancels; });
        const auto restore = qScopeGuard([] { set_drag_loop_for_test({}); });
        window->start_item_drag(ids[0]);
        QCOMPARE(cancels, 1);
        QTest::qWait(200);
        QVERIFY(env_.pastes.isEmpty());
        QVERIFY(window->isVisible());
        QVERIFY(window->shows_without_focus());
#endif
    }

    void leavingTheWindowWithoutFocusFollowsCloseWhenClickingOutside() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        add_texts({"a"});
        StubHub stub(ClipboardWindow::KEY_WATCHER);
        const auto hide_first = qScopeGuard([this] { if (window_) window_->hide(); });
        auto *window = open_without_focus(stub);
        QVERIFY(window->claims_keys());
        const QString watcher = ClipboardWindow::NO_ACTIVATE_WATCHER;
        const auto outside = [window] { return window->frameGeometry().bottomRight() + QPoint(30, 30); };
        // Kept open: the keys go back to the program in front, and a click on the window takes them again.
        stub.button(0, true, outside(), watcher);
        QTRY_VERIFY(!window->claims_keys());
        QVERIFY(window->isVisible());
        QVERIFY(stub.native->key_claimant.isEmpty());
        stub.button(0, true, window->frameGeometry().center(), watcher);
        QTRY_VERIFY(window->claims_keys());
        // Switching back to the program it opened over is not leaving; switching to another one is.
        stub.foreground(FOCUS_HOST);
        QTest::qWait(50);
        QVERIFY(window->claims_keys());
        stub.foreground(OTHER_WINDOW);
        QTRY_VERIFY(!window->claims_keys());
        QVERIFY(window->isVisible());

        env_.config->set_clipboard_close_on_click_outside(true);
        stub.button(0, true, window->frameGeometry().center(), watcher);
        QTRY_VERIFY(window->claims_keys());
        stub.foreground(OTHER_WINDOW);
        QTRY_VERIFY(!window->isVisible());
        window->show();
        QVERIFY(window->claims_keys());
        stub.button(0, true, outside(), watcher);
        QTRY_VERIFY(!window->isVisible());
        QVERIFY(stub.native->key_claimant.isEmpty());
        QVERIFY(stub.native->mouse_watchers.isEmpty());
    }

    void typingIntoAFieldGivesTheWindowTheFocus() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        add_texts({"a"});
        StubHub stub(ClipboardWindow::KEY_WATCHER);
        const auto hide_first = qScopeGuard([this] { if (window_) window_->hide(); });
        auto *window = open_without_focus(stub);
        QVERIFY(window->shows_without_focus());
        QVERIFY(window->controller->target_keeps_focus);
        stub.tap('F', {"ctrl"});
        QTRY_VERIFY(!window->shows_without_focus());
        QVERIFY(stub.native->key_claimant.isEmpty());
        QCOMPARE(window->focusWidget(), static_cast<QWidget *>(window->search_input));
        QTRY_VERIFY(window->isActiveWindow());
        QVERIFY2(!window->controller->target_keeps_focus, "the program in front lost the focus, and its composition with it");
        // A window of this program in front never keeps the focus.
        no_activate::set_focus_host_for_test({});
        QVERIFY(!no_activate::focus_host());
        no_activate::set_focus_host_for_test([] { return std::optional<quintptr>(FOCUS_HOST); });
        window->hide();

        // A click into the search box; a click beside it keeps the program in front.
        window->show();
        QVERIFY(window->shows_without_focus());
        QTest::mouseClick(window->search_icon, Qt::LeftButton);
        QTest::qWait(50);
        QVERIFY(window->shows_without_focus());
        QTest::mouseClick(window->search_input, Qt::LeftButton);
        QTRY_VERIFY(!window->shows_without_focus());
        window->hide();

        // Without the hook the keys would stay with the program in front.
        window->show();
        QVERIFY(window->shows_without_focus());
        jietuba::InputHubEvent failure;
        failure.kind = jietuba::InputHubEvent::Failure;
        failure.text = "hook removed";
        stub.hub->dispatch(failure);
        QTRY_VERIFY(!window->shows_without_focus());
    }

    void textDragExportsUtf8FileWithoutChangingHistory() {
        const QString text = QString::fromUtf8("中文 😀\n第二行\r\n") + QString(100000, u'x');
        const auto id = manager().add_item(text);
        QVERIFY(id);
        const auto item = manager().get_item(*id);
        QVERIFY(item);
        QTemporaryDir temp;
        auto mime = std::make_unique<ItemDragMimeData>(QList<ClipboardItem>{*item}, QString(), temp.path());
        // An editor or chat box takes the text itself, and nothing is written until a target asks for the file.
        QCOMPARE(mime->text(), text);
        QVERIFY(mime->hasFormat(ItemDragMimeData::FILES_MIME));
        QVERIFY(QDir(temp.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
        const auto paths = mime->file_paths();
        QCOMPARE(paths.size(), 1);
        const QString path = paths.front();
        QCOMPARE(QFileInfo(path).fileName(), ItemDragMimeData::file_name(*item));
        QVERIFY(path.endsWith(".txt"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), text.toUtf8());
        file.close();
        QCOMPARE(manager().get_item(*id)->paste_count, item->paste_count);
        QCOMPARE(manager().get_item(*id)->content, text);
        // Each drag keeps its own snapshot; a later edit does not change what is being dragged.
        QVERIFY(manager().update_item(*id, "changed"));
        ItemDragMimeData later({*manager().get_item(*id)}, QString(), temp.path());
        QCOMPARE(later.text(), QString("changed"));
        QCOMPARE(mime->text(), text);
    }

    void imageDragKeepsOriginalPngBytesAndRejectsMissingData() {
        const auto folder = manager().get_images_dir();
        QVERIFY(folder);
        ClipboardItem item;
        item.id = 42;
        item.content_type = "image";
        QVERIFY(!ItemDragMimeData::can_drag(item, *folder));
        item.image_id = "drag-image";
        QVERIFY(!ItemDragMimeData::can_drag(item, *folder));
        const QString path = QDir(*folder).filePath(*item.image_id + ".png");
        QImage image(32, 24, QImage::Format_ARGB32);
        image.fill(QColor(12, 34, 56, 78));
        QVERIFY(image.save(path));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto original = file.readAll();
        file.close();
        QVERIFY(ItemDragMimeData::can_drag(item, *folder));
        QTemporaryDir temp;
        auto mime = std::make_unique<ItemDragMimeData>(QList<ClipboardItem>{item}, *folder, temp.path());
        QCOMPARE(qvariant_cast<QImage>(mime->imageData()).size(), QSize(32, 24));
        const auto paths = mime->file_paths();
        QCOMPARE(paths.size(), 1);
        // The original PNG is copied as it is, never re-encoded or handed out.
        QCOMPARE(QFileInfo(paths.front()).fileName(), QString("clipboard_image_42.png"));
        QVERIFY(paths.front() != path);
        QFile copy(paths.front());
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), original);
        copy.close();
        mime.reset();
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), original);
        file.close();
        QVERIFY(QFile::remove(path));
        QVERIFY(!ItemDragMimeData::can_drag(item, *folder));
        item.content_type = "file";
        QVERIFY(!ItemDragMimeData::can_drag(item, *folder));
    }

    void draggingAMarkedRowCarriesEveryMarkedRow() {
        if (QGuiApplication::platformName() != "offscreen") QSKIP("Requires the offscreen drag platform");
        const auto ids = add_texts({"first", "second", "third"});
        auto *window = open_window();
        window->toggle_item_mark(ids[2]);
        window->toggle_item_mark(ids[0]);
        window->start_item_drag(ids[0]);
        auto drags = window->findChildren<QDrag *>();
        QCOMPARE(drags.size(), 1);
        QCOMPARE(drags.front()->mimeData()->text(), QString("third\nfirst"));
        QVERIFY(!drags.front()->pixmap().isNull());
        // At 80% opacity, as a pin's.
        const QImage preview = drags.front()->pixmap().toImage().convertToFormat(QImage::Format_ARGB32);
        int alpha = 0;
        for (int y = 0; y < preview.height(); ++y)
            for (int x = 0; x < preview.width(); ++x) alpha = std::max(alpha, qAlpha(preview.pixel(x, y)));
        QVERIFY2(std::abs(alpha - 204) <= 1, qPrintable(QString::number(alpha)));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        // An unmarked row goes alone.
        window->start_item_drag(ids[1]);
        drags = window->findChildren<QDrag *>();
        QCOMPARE(drags.size(), 1);
        QCOMPARE(drags.front()->mimeData()->text(), QString("second"));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(window->selection_manager->has_marks());
    }

    void rejectedDragReleasesDataWithoutPasting() {
        // 离屏平台不接受系统拖放；这里只验证返回后的对象和业务状态。
        if (QGuiApplication::platformName() != "offscreen") QSKIP("Requires the offscreen drag platform");
        const QString text = QString::fromUtf8("取消拖动 😀\n保留原内容");
        const auto ids = add_texts({text});
        auto *window = open_window();
        window->start_item_drag(-1); // 已不存在的记录不能启动拖动。
        QVERIFY(window->findChildren<QDrag *>().isEmpty());
        for (int i = 0; i < 2; ++i) {
            window->start_item_drag(ids[0]);
            const auto drags = window->findChildren<QDrag *>();
            QVERIFY(drags.size() <= 1);
            QList<QPointer<QMimeData>> payloads;
            for (auto *drag : drags) {
                auto *mime = const_cast<QMimeData *>(drag->mimeData());
                QVERIFY(mime);
                QCOMPARE(mime->text(), text);
                payloads.append(mime);
            }
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(window->findChildren<QDrag *>().isEmpty());
            for (const auto &payload : payloads) QVERIFY(!payload);
        }
        QVERIFY(env_.pastes.isEmpty());
        QCOMPARE(manager().get_item(ids[0])->content, text);
        QCOMPARE(manager().get_item(ids[0])->paste_count, 0);
    }

    void aCloseDuringADragWaitsForTheDrop() {
        const auto ids = add_texts({"dragged"});
        auto *window = open_window();
        QSignalSpy closed(window, &ClipboardWindow::closed);
        bool kept_native = false;
        bool stayed_open = false;
        set_drag_loop_for_test([&](QDrag *) {
            window->close();
            // At the drop Qt's Windows drag source sends the mouse release to this native window.
            kept_native = window->windowHandle() && window->windowHandle()->handle();
            stayed_open = window->isVisible() && closed.isEmpty();
            return Qt::IgnoreAction;
        });
        const auto restore = qScopeGuard([] { set_drag_loop_for_test({}); });
        window->start_item_drag(ids[0]);
        QVERIFY(kept_native);
        QVERIFY(stayed_open);
        QTRY_VERIFY(!window->isVisible());
        QCOMPARE(closed.size(), 1);
    }

    void keysDuringADragOnlyCancelIt() {
        env_.config->set_clipboard_close_after_paste(true);
        const auto ids = add_texts({"first", "second"});
        auto *window = open_window();
        window->toggle_item_mark(ids[0]);
        int cancels = 0;
        bool keys_taken = false;
        set_drag_loop_for_test(
            [&](QDrag *) {
                keys_taken = key(Qt::Key_Return) && key(Qt::Key_1) && key(Qt::Key_Escape);
                return Qt::IgnoreAction;
            },
            [&] { ++cancels; });
        const auto restore = qScopeGuard([] { set_drag_loop_for_test({}); });
        window->start_item_drag(ids[0]);
        QVERIFY(keys_taken);
        QCOMPARE(cancels, 1);
        QTest::qWait(50);
        QVERIFY(env_.pastes.isEmpty());
        QVERIFY(window->isVisible());
        QVERIFY(window->selection_manager->has_marks());
        // After the drag Esc works as before: the marks, then the window.
        QVERIFY(key(Qt::Key_Escape));
        QVERIFY(!window->selection_manager->has_marks());
        QVERIFY(key(Qt::Key_Escape));
        QVERIFY(!window->isVisible());
    }

    void draggingCancelsClicksAndUsesThePressedRow() {
        const auto ids = add_texts({"first", "second"});
        auto window = std::make_unique<DragRecorderWindow>();
        auto *recorded = window.get();
        window_ = std::move(window);
        window_->show();
        QApplication::processEvents();
        auto *viewport = window_->list_widget->viewport();
        const QPoint start = row_center(ids[0]);
        const QPoint end = row_center(ids[1]) + QPoint(QApplication::startDragDistance() + 1, 0);
        auto move = [&](const QPoint &pos, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
            QMouseEvent event(QEvent::MouseMove, pos, viewport->mapToGlobal(pos), Qt::NoButton, buttons, modifiers);
            QApplication::sendEvent(viewport, &event);
        };
        QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, start);
        move(start + QPoint(1, 0), Qt::LeftButton);
        QVERIFY(recorded->dragged.isEmpty());
        move(end, Qt::LeftButton);
        QCOMPARE(recorded->dragged, QList<qint64>{ids[0]});
        move(start, Qt::LeftButton); // 一次按住只启动一次拖动。
        QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, start);
        QCOMPARE(recorded->dragged.size(), 1);
        QVERIFY(env_.pastes.isEmpty());
        QCOMPARE(manager().get_item(ids[0])->paste_count, 0);

        for (const auto modifiers : {Qt::ControlModifier, Qt::ShiftModifier}) {
            QTest::mousePress(viewport, Qt::LeftButton, modifiers, start);
            move(end, Qt::LeftButton, modifiers);
            QTest::mouseRelease(viewport, Qt::LeftButton, modifiers, end);
        }
        QTest::mousePress(viewport, Qt::RightButton, Qt::NoModifier, start);
        move(end, Qt::RightButton);
        QTest::mouseRelease(viewport, Qt::RightButton, Qt::NoModifier, end);
        QCOMPARE(recorded->dragged.size(), 1);
        QVERIFY(env_.pastes.isEmpty());
        QVERIFY(!window_->selection_manager->has_marks());

        // 上一次单击在等双击时开始拖动，也不能留下延迟粘贴。
        env_.config->set_app_setting("mouse_clipboard_quick_edit", "doubleleft");
        click(ids[0]);
        QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, start);
        move(end, Qt::LeftButton);
        QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, end);
        QTest::qWait(QApplication::doubleClickInterval() + 20);
        QCOMPARE(recorded->dragged.size(), 2);
        QVERIFY(env_.pastes.isEmpty());
        env_.config->set_app_setting("mouse_clipboard_quick_edit", "");
    }

    void aMarkStartsTheMultipleSelectionWhereClicksSelect() {
        // Newest first: the rows are d, c, b, a.
        const auto ids = add_texts({"a", "b", "c", "d"});
        auto *window = open_window();
        auto *bar = window->selection_bar;
        auto *selection = window->selection_manager;
        QVERIFY(!bar->isVisible());
        // Ctrl+click starts it; the bar under the list shows the count.
        click(ids[3], Qt::LeftButton, Qt::ControlModifier);
        QVERIFY(bar->isVisible());
        QVERIFY(bar->count_label->text().contains("1"));
        // Now a plain click marks a row and a second one unmarks it, like a check box; nothing is pasted.
        click(ids[1]);
        QCOMPARE(selection->marked_ids(true), (QList<qint64>{ids[3], ids[1]}));
        QVERIFY(bar->count_label->text().contains("2"));
        click(ids[1]);
        QCOMPARE(selection->marked_ids(), QList<qint64>{ids[3]});
        // The right button does the same, and opens no menu.
        MenuPicker picker;
        click(ids[2], Qt::RightButton);
        QCOMPARE(selection->marked_ids(true), (QList<qint64>{ids[3], ids[2]}));
        click(ids[3], Qt::RightButton);
        QVERIFY(!picker.shown);
        QCOMPARE(selection->marked_ids(), QList<qint64>{ids[2]});
        // Shift+click spans from the last row clicked; Ctrl+click still toggles.
        click(ids[1]);
        click(ids[0], Qt::LeftButton, Qt::ShiftModifier);
        QCOMPARE(selection->marked_ids(), (QList<qint64>{ids[1], ids[0]}));
        click(ids[0], Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(selection->marked_ids(), QList<qint64>{ids[1]});
        // Direct pick keys do nothing while the rows show circles.
        QVERIFY(key(Qt::Key_1));
        QVERIFY(env_.pastes.isEmpty());
        // Removing the last mark ends it.
        click(ids[1], Qt::RightButton);
        QVERIFY(!selection->has_marks());
        QVERIFY(!bar->isVisible());
        // Outside of it a click pastes again.
        click(ids[2]);
        QTRY_COMPARE(env_.pastes.size(), 1);
    }

    void theSelectionBarSavesTheMarkedRowsIntoAFolder() {
        const QDir dir(env_.dir.path());
        QVERIFY(dir.mkpath("source") && dir.mkpath("chosen"));
        const QString kept = dir.filePath("source/kept.txt");
        {
            QFile file(kept);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("kept");
        }
        const auto texts = add_texts({"saved text"});
        // A file row records only paths; this one's second file has since gone.
        const auto file_row = manager().add_item(file_payload({kept, dir.filePath("source/gone.txt")}), "file");
        QVERIFY(file_row);
        set_copy_into_folder_for_test([](const QStringList &sources, const QString &folder) {
            bool ok = true;
            for (const auto &source : sources) ok = QFile::copy(source, QDir(folder).filePath(QFileInfo(source).fileName())) && ok;
            return ok;
        });
        const auto restore = qScopeGuard([] { set_copy_into_folder_for_test({}); });
        auto *window = open_window();
        auto *bar = window->selection_bar;
        window->toggle_item_mark(texts[0]);
        window->toggle_item_mark(*file_row);
        // A cancelled folder picker keeps the selection for another try.
        {
            FileDialogAnswerer cancel({});
            bar->save_button->click();
            QVERIFY(cancel.answered);
        }
        QCOMPARE(window->selection_manager->marked_ids().size(), 2);
        ModalAnswerer notice(true);
        const QString chosen = dir.filePath("chosen");
        {
            FileDialogAnswerer pick(chosen);
            bar->save_button->click();
            QVERIFY(pick.answered);
        }
        QVERIFY(!window->selection_manager->has_marks());
        QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(env_.config->get_app_setting("save_dialog_last_dir").toString())), QDir::cleanPath(chosen));
        // The text becomes a .txt file, the file still there is copied, and the one gone is reported once the copy is done.
        QTRY_COMPARE(notice.answered(), 1);
        QVERIFY(notice.texts.front().contains("1 files are no longer where they were"));
        QFile text(QDir(chosen).filePath(ItemDragMimeData::file_name(*manager().get_item(texts[0]))));
        QVERIFY(text.open(QIODevice::ReadOnly));
        QCOMPARE(text.readAll(), QByteArray("saved text"));
        QVERIFY(QFile::exists(QDir(chosen).filePath("kept.txt")));
        QCOMPARE(QDir(chosen).entryList(QDir::Files).size(), 2);
    }

    void theItemMenuSavesTextAndFileRows() {
        const QDir dir(env_.dir.path());
        const auto texts = add_texts({"line one\nline two"});
        const auto file_row = manager().add_item(file_payload({dir.filePath("moved.txt")}), "file");
        QVERIFY(file_row);
        std::atomic<int> copies = 0;
        set_copy_into_folder_for_test([&copies](const QStringList &, const QString &) { return ++copies > 0; });
        const auto restore = qScopeGuard([] { set_copy_into_folder_for_test({}); });
        auto *window = open_window();
        // Text goes to a file named in the save dialog; a name without a suffix gets .txt.
        {
            MenuPicker picker("Save as");
            FileDialogAnswerer pick(dir.filePath("note"));
            click(texts[0], Qt::RightButton);
            QTRY_VERIFY(pick.answered);
            QVERIFY(picker.picked);
        }
        QFile saved(dir.filePath("note.txt"));
        QTRY_VERIFY(saved.exists());
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(saved.readAll()), QString("line one\nline two"));
        // Remembered for the clipboard, apart from the folder images were last saved to.
        QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(env_.config->get_clipboard_last_dir())), QDir::cleanPath(dir.path()));
        // A file row whose files have all gone has nothing to save, and says so without copying.
        ModalAnswerer notice(true);
        {
            MenuPicker picker("Save as");
            FileDialogAnswerer pick(dir.path());
            click(*file_row, Qt::RightButton);
            QTRY_VERIFY(pick.answered);
            QVERIFY(picker.picked);
        }
        QTRY_COMPARE(notice.answered(), 1);
        QVERIFY(notice.texts.front().contains("nothing to save"));
        QCOMPARE(copies.load(), 0);
        QVERIFY(window->isVisible());
    }

    void theSelectionBarFitsEveryLanguageInTheNarrowestWindow() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const auto ids = add_texts({"a", "b"});
        auto *window = open_window();
        auto *bar = window->selection_bar;
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_ui_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 150, 200}) {
            get_ui_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                // A scale change reloads the rows and drops the marks.
                if (!window->selection_manager->has_marks()) {
                    window->toggle_item_mark(ids[0]);
                    window->toggle_item_mark(ids[1]);
                }
                QVERIFY(bar->isVisible());
                window->resize(window->minimumSize());
                QApplication::processEvents();
                bar->layout()->activate();
                // The bar does not widen the window past its own minimum.
                QVERIFY2(window->width() <= scaled(390), qPrintable(QString("%1 at %2%: the window is %3 wide").arg(code).arg(percent).arg(window->width())));
                // Each text gets its whole width; the icon buttons keep their fixed size.
                for (QWidget *part : std::initializer_list<QWidget *>{bar->count_label, bar->paste_button, bar->save_button})
                    QVERIFY2(part->width() >= part->sizeHint().width(), qPrintable(QString("%1 at %2%: %3 is %4 wide, needs %5").arg(code).arg(percent).arg(part->property("text").toString()).arg(part->width()).arg(part->sizeHint().width())));
                for (QWidget *part : std::initializer_list<QWidget *>{bar->count_label, bar->paste_button, bar->save_button, bar->more_button, bar->exit_button})
                    QVERIFY2(bar->rect().contains(part->geometry()), qPrintable(QString("%1 at %2%: the bar is %3 wide").arg(code).arg(percent).arg(bar->width())));
            }
        }
    }

    void theFilterBarFitsEveryLanguageInTheNarrowestWindow() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        add_texts({"a"});
        // Beside the list the groups take their width from the bar.
        env_.config->set_clipboard_group_bar_position("right");
        auto *window = open_window();
        window->time_filter_toggle_btn->click();
        auto *bar = window->filter_bar;
        // Dates as wide as they get.
        bar->today = [] { return QDate(2028, 10, 28); };
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_ui_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 125, 150, 175, 200}) {
            get_ui_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                window->resize(window->minimumSize());
                for (const auto period : {FilterBar::Period::All, FilterBar::Period::Today, FilterBar::Period::Week, FilterBar::Period::Month, FilterBar::Period::Custom}) {
                    bar->set_period(period);
                    QApplication::processEvents();
                    bar->layout()->activate();
                    auto *button = bar->time_button;
                    const QString where = QString("%1 at %2%, \"%3\"").arg(code).arg(percent).arg(button->text());
                    QVERIFY2(window->width() <= scaled(390), qPrintable(QString("%1: the window is %2 wide").arg(where).arg(window->width())));
                    // The calendar, the text and the chevron with the space around them.
                    const int needed = scaled(6) + scaled(16) + scaled(5) + button->fontMetrics().horizontalAdvance(button->text()) + scaled(5) + scaled(7) + scaled(6);
                    QVERIFY2(button->width() >= needed, qPrintable(QString("%1: %2 wide, needs %3").arg(where).arg(button->width()).arg(needed)));
                    QVERIFY2(bar->rect().contains(button->geometry()), qPrintable(QString("%1: ends at %2 in a bar %3 wide").arg(where).arg(button->geometry().right()).arg(bar->width())));
                }
            }
        }
    }

    void theGearPanelFitsEveryLanguage() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        auto *window = open_window();
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_ui_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 150, 200}) {
            get_ui_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                auto *panel = open_gear_panel();
                QVERIFY(panel);
                panel->layout()->activate();
                const QString where = QString("%1 at %2%").arg(code).arg(percent);
                QList<QWidget *> texts(panel->labels.begin(), panel->labels.end());
                for (QAbstractButton *segment : panel->image_group->buttons() + panel->preview_group->buttons()) texts << segment;
                for (QWidget *action : std::initializer_list<QWidget *>{panel->add_button, panel->clear_button, panel->settings_button}) texts << action;
                for (QWidget *text : texts)
                    QVERIFY2(text->width() >= text->sizeHint().width(), qPrintable(QString("%1: %2 is %3 wide, needs %4").arg(where, text->property("text").toString()).arg(text->width()).arg(text->sizeHint().width())));
                // No wider than the window at its narrowest.
                QVERIFY2(panel->width() <= window->minimumWidth(), qPrintable(QString("%1: the panel is %2 wide").arg(where).arg(panel->width())));
                panel->close();
            }
        }
    }

    void theSelectionBarPastesOrLeaves() {
        const auto ids = add_texts({"a", "b", "c"});
        auto *window = open_window();
        auto *bar = window->selection_bar;
        // Styled from the start, not only after a theme or scale change.
        QVERIFY(bar->styleSheet().contains(window->current_theme.colors.accent_primary));
        window->toggle_item_mark(ids[0]);
        window->toggle_item_mark(ids[2]);
        bar->exit_button->click();
        QVERIFY(!window->selection_manager->has_marks());
        QVERIFY(!bar->isVisible());
        window->toggle_item_mark(ids[0]);
        window->toggle_item_mark(ids[2]);
        bar->paste_button->click();
        QTRY_COMPARE(env_.pastes.size(), 1);
        QVERIFY(!window->selection_manager->has_marks());
        QVERIFY(!bar->isVisible());
    }

    void theItemMenuStartsTheMultipleSelection() {
        const auto ids = add_texts({"a", "b"});
        auto *window = open_window();
        MenuPicker picker("Multi-select");
        click(ids[1], Qt::RightButton);
        QVERIFY(picker.shown && picker.picked);
        QCOMPARE(window->selection_manager->marked_ids(), QList<qint64>{ids[1]});
        QVERIFY(window->selection_bar->isVisible());
    }

    void aBoundCtrlClickRunsItsActionInsteadOfMarking() {
        const auto ids = add_texts({"a", "b"});
        auto *window = open_window();
        env_.config->set_app_setting("mouse_clipboard_menu", "ctrl+left");
        MenuPicker picker;
        click(ids[0], Qt::LeftButton, Qt::ControlModifier);
        QVERIFY(picker.shown);
        QVERIFY(!window->selection_manager->has_marks());
        env_.config->set_app_setting("mouse_clipboard_menu", "right");
    }

    void keysPasteSelectEditAndClose() {
        const auto ids = add_texts({"one", "two", "three"});
        auto *window = open_window();
        // Direct pick keys paste the n-th row; with Ctrl they are left alone.
        QVERIFY(key(Qt::Key_2));
        QTRY_COMPARE(env_.pastes.size(), 1);
        QVERIFY(!key(Qt::Key_2, Qt::ControlModifier));
        QVERIFY(!key(Qt::Key_9));
        // Enter pastes the current row, Shift+Enter as plain text.
        window->selection_manager->move_cursor_to(ids[0]);
        QVERIFY(key(Qt::Key_Return));
        QTRY_COMPARE(env_.pastes.size(), 2);
        window->selection_manager->move_cursor_to(ids[0]);
        QVERIFY(key(Qt::Key_Return, Qt::ShiftModifier));
        QTRY_COMPARE(env_.pastes.size(), 3);
        // Enter with a selection of several pastes them together.
        window->toggle_item_mark(ids[0]);
        window->toggle_item_mark(ids[1]);
        QVERIFY(key(Qt::Key_Enter));
        QTRY_COMPARE(env_.pastes.size(), 4);
        // Delete never removes; Ctrl+F goes to the search box.
        QVERIFY(key(Qt::Key_Delete));
        QCOMPARE(window->list_widget->count(), 3);
        QVERIFY(key(Qt::Key_F, Qt::ControlModifier));
        // Esc: first the marks, then the window; the cursor only points and needs no Esc of its own.
        window->toggle_item_mark(ids[2]);
        QVERIFY(key(Qt::Key_Escape));
        QVERIFY(!window->selection_manager->has_marks());
        QVERIFY(window->isVisible());
        QVERIFY(key(Qt::Key_Escape));
        QVERIFY(!window->isVisible());
    }

    void quickEditSavesAndPastes() {
        const auto ids = add_texts({"original"});
        auto *window = open_window();
        // The quick edit key opens the editor on the current text row.
        window->selection_manager->move_cursor_to(ids[0]);
        QVERIFY(key(Qt::Key_Tab));
        QVERIFY(window->quick_edit_popup && window->quick_edit_popup->is_open());
        // Keys belong to the editor while it is open.
        QVERIFY(!key(Qt::Key_Escape));
        window->quick_edit_popup->editor->setPlainText("edited");
        window->quick_edit_popup->commit();
        QVERIFY(!window->quick_edit_popup->is_open());
        QCOMPARE(manager().get_item(ids[0])->content, QString("edited"));
        QCOMPARE(window->get_item_data(ids[0])->content, QString("edited"));
        // The menu opens it too; save and paste writes and pastes.
        right_click_pick(ids[0], "Quick Edit");
        QVERIFY(window->quick_edit_popup->is_open());
        window->quick_edit_popup->editor->setPlainText("edited twice");
        window->quick_edit_popup->commit(true);
        QCOMPARE(manager().get_item(ids[0])->content, QString("edited twice"));
        QTRY_COMPARE(env_.pastes.size(), 1);
        // Cancelling changes nothing.
        window->quick_edit_item(ids[0]);
        window->quick_edit_popup->editor->setPlainText("thrown away");
        window->quick_edit_popup->cancel();
        QCOMPARE(manager().get_item(ids[0])->content, QString("edited twice"));
        // Files are not quick-editable; in the history nothing else opens either.
        const auto file = manager().add_item(file_payload({"C:\\x.txt"}), "file");
        window->notify_new_content(manager().get_item(*file));
        window->selection_manager->move_cursor_to(*file);
        QVERIFY(!window->edit_selected());
    }

    void quickEditLeftAsItWasKeepsTheItem() {
        const QString content = QString("one\r\ntwo") + QChar(0xA0) + "three";
        const auto ids = add_texts({content});
        auto *window = open_window();
        QCOMPARE(manager().get_item(ids[0])->content, content);
        window->quick_edit_item(ids[0]);
        window->quick_edit_popup->close_for_focus_loss();
        QCOMPARE(manager().get_item(ids[0])->content, content);
        window->quick_edit_item(ids[0]);
        window->quick_edit_popup->commit();
        QCOMPARE(manager().get_item(ids[0])->content, content);
    }

    void quickEditPastesWithoutSaving() {
        const auto ids = add_texts({"original"});
        auto *window = open_window();
        window->quick_edit_item(ids[0]);
        window->quick_edit_popup->editor->setPlainText("changed for one paste");
        window->quick_edit_popup->paste_button->click();
        QVERIFY(!window->quick_edit_popup->is_open());
        QTRY_COMPARE(env_.pastes.size(), 1);
        // The edited text is what gets pasted; the item keeps its own.
        QTRY_COMPARE(system_clipboard_text(), QString("changed for one paste"));
        QCOMPARE(manager().get_item(ids[0])->content, QString("original"));
        QCOMPARE(window->get_item_data(ids[0])->content, QString("original"));
        // Left as it was, the item itself is pasted.
        window->quick_edit_item(ids[0]);
        window->quick_edit_popup->paste_without_saving();
        QTRY_COMPARE(env_.pastes.size(), 2);
        QTRY_COMPARE(system_clipboard_text(), QString("original"));
    }

    void theQuickEditButtonsFitEveryLanguage() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const auto ids = add_texts({"text"});
        auto *window = open_window();
        auto item = *window->get_item_data(ids[0]);
        // With formatting, so the hint shows too.
        item.html_content = "<b>text</b>";
        QuickEditPopup popup(window);
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_ui_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 150, 200}) {
            get_ui_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                popup.open_for(item, QPoint(200, 200), QRect(), window->current_theme);
                QApplication::processEvents();
                popup.layout()->activate();
                QVERIFY2(popup.width() <= scaled(420), qPrintable(QString("%1 at %2%: the box is %3 wide").arg(code).arg(percent).arg(popup.width())));
                for (QWidget *part : std::initializer_list<QWidget *>{popup.format_hint, popup.save_button, popup.paste_button, popup.save_and_paste_button}) {
                    const QString name = part->property("text").toString();
                    QVERIFY2(part->width() >= part->sizeHint().width(),
                             qPrintable(QString("%1 at %2%: %3 is %4 wide, needs %5").arg(code).arg(percent).arg(name).arg(part->width()).arg(part->sizeHint().width())));
                    QVERIFY2(popup.rect().contains(part->geometry()), qPrintable(QString("%1 at %2%: %3 sticks out").arg(code).arg(percent).arg(name)));
                }
                popup.cancel();
            }
        }
    }

    void middleClickPinsEveryKindOfItem() {
        const auto close_pins = qScopeGuard([] { PinManager::instance()->close_all(); });
        const QString notes = write_file("notes.txt");
        const auto files = manager().add_item(file_payload({notes}), "file");
        const auto texts = add_texts({"words"});
        QVERIFY(files && !notes.isEmpty());
        auto *window = open_window();
        click(texts[0], Qt::MiddleButton);
        // Text pins are laid out on a low-priority worker, which a fully loaded runner starves for seconds.
        QTRY_COMPARE_WITH_TIMEOUT(pins().size(), 1, 15000);
        QVERIFY(pins()[0]->text_only());
        QCOMPARE(pins()[0]->text_content()->text(), QString("words"));
        QVERIFY(!window->quick_edit_popup || !window->quick_edit_popup->is_open());
        click(*files, Qt::MiddleButton);
        QTRY_COMPARE(pins().size(), 2);
        QVERIFY(pins()[1]->file_card());
        QCOMPARE(pins()[1]->file_card()->files(), QStringList{notes});
    }

    void aFileRowPinsItsFilesWhileTheyExist() {
        const auto close_pins = qScopeGuard([] { PinManager::instance()->close_all(); });
        const auto gone = manager().add_item(file_payload({QDir::toNativeSeparators(env_.dir.filePath("gone.txt"))}), "file");
        const QString notes = write_file("kept.txt");
        const QString shot = write_picture("shot.png", QSize(40, 30));
        const auto here = manager().add_item(file_payload({notes, shot}), "file");
        QVERIFY(gone && here);
        open_window();
        MenuPicker *picker = nullptr;
        right_click_pick(*gone, "Pin to Screen", &picker);
        QVERIFY(picker->seen.contains("Pin to Screen"));
        QVERIFY(!picker->picked);
        right_click_pick(*here, "Pin to Screen", &picker);
        QVERIFY(picker->picked);
        // As the pin hotkey pins copied files: the other files on a card first, each picture on its own pin.
        QTRY_COMPARE(pins().size(), 2);
        QVERIFY(pins()[0]->file_card());
        QCOMPARE(pins()[0]->file_card()->files(), QStringList{notes});
        QCOMPARE(pins()[1]->orig_size(), QSize(40, 30));
        QTest::qWait(100);
        QCOMPARE(pins().size(), 2);
    }

    void theSelectionPinsEachItemInTheOrderPicked() {
        const auto close_pins = qScopeGuard([] { PinManager::instance()->close_all(); });
        const auto ids = add_texts({"first words", "second words"});
        const QString notes = write_file("listed.txt");
        const auto file = manager().add_item(file_payload({notes}), "file");
        QVERIFY(file);
        auto *window = open_window();
        window->toggle_item_mark(ids[0]);
        window->toggle_item_mark(*file);
        window->toggle_item_mark(ids[1]);
        MenuPicker *picker = nullptr;
        right_click_pick(ids[1], "Pin to Screen", &picker);
        QVERIFY(picker->picked);
        QVERIFY(!window->selection_manager->has_marks());
        // The card opens first, then the texts as they were picked, each further down and right.
        QTRY_COMPARE_WITH_TIMEOUT(pins().size(), 3, 15000);
        QVERIFY(pins()[0]->file_card());
        QCOMPARE(pins()[1]->text_content()->text(), QString("first words"));
        QCOMPARE(pins()[2]->text_content()->text(), QString("second words"));
        QVERIFY(pins()[2]->geometry().center().x() > pins()[1]->geometry().center().x());
        QVERIFY(pins()[2]->geometry().center().y() > pins()[1]->geometry().center().y());
    }

    void theItemMenuRunsItsEntries() {
        const auto group = manager().create_group("Work");
        const auto ids = add_texts({"lower text", "second"});
        const auto image = manager().add_item("[10x10]", "image");
        QVERIFY(image);
        auto *window = open_window();

        MenuPicker *picker = nullptr;
        right_click_pick(ids[0], "Pin to Top", &picker);
        QVERIFY(picker->seen.contains("Paste"));
        QVERIFY(picker->seen.contains("Special Paste"));
        QVERIFY(picker->seen.contains("Quick Edit"));
        QVERIFY(picker->seen.contains("Pin to Screen"));
        // Only a row of an image offers the collage.
        QVERIFY(!picker->seen.contains("Add to Collage"));
        QVERIFY(manager().get_item(ids[0])->is_pinned);
        right_click_pick(ids[0], "Unpin from Top");
        QVERIFY(!manager().get_item(ids[0])->is_pinned);
        // Images pin to the top as well.
        right_click_pick(*image, "Pin to Top");
        QVERIFY(manager().get_item(*image)->is_pinned);
        // An image row offers the collage; one with no stored picture adds nothing.
        if (auto *old = CollageWindow::existing()) delete old;
        right_click_pick(*image, "Add to Collage", &picker);
        QVERIFY(picker->picked);
        QVERIFY(!CollageWindow::existing());

        // Special paste and explicit paste press keys even with auto-paste off.
        window->controller->auto_paste_enabled = false;
        right_click_pick(ids[0], "All Uppercase");
        QTRY_COMPARE(env_.pastes.size(), 1);
        right_click_pick(ids[0], "Paste");
        QTRY_COMPARE(env_.pastes.size(), 2);

        right_click_pick(ids[0], "Quick Edit");
        QVERIFY(window->quick_edit_popup && window->quick_edit_popup->is_open());
        window->quick_edit_popup->cancel();

        right_click_pick(ids[0], "Work");
        QCOMPARE(manager().get_by_group(*group).size(), 1);

        // Delete asks first; No keeps the row.
        {
            ModalAnswerer no(false);
            right_click_pick(ids[1], "Delete");
            QCOMPARE(no.answered(), 1);
            QVERIFY(manager().get_item(ids[1]));
        }
        {
            ModalAnswerer yes(true);
            right_click_pick(ids[1], "Delete");
            QVERIFY(!manager().get_item(ids[1]));
            QVERIFY(!row_ids().contains(ids[1]));
        }
    }

    void groupRowsCanBeReorderedEditedAndRemoved() {
        const auto group = manager().create_group("Work");
        const auto ids = add_texts({"a", "b"});
        for (qint64 id : ids) QVERIFY(manager().move_to_group(id, *group));
        auto *window = open_window();
        QTRY_VERIFY(!window->group_bar->group_buttons.isEmpty());
        window->group_bar->group_buttons.first()->click();
        QCOMPARE(window->controller->current_group_id, std::optional<qint64>(*group));
        QCOMPARE(row_ids(), ids);
        right_click_pick(ids[0], "Move Down");
        QCOMPARE(row_ids(), (QList<qint64>{ids[1], ids[0]}));
        right_click_pick(ids[0], "Move Up");
        QCOMPARE(row_ids(), ids);
        right_click_pick(ids[1], "Edit");
        auto *dialog = get_existing_manage_dialog();
        QVERIFY(dialog);
        QCOMPARE(dialog->editing_item_id, std::optional<qint64>(ids[1]));
        // In a group, the edit key opens the editor for rows quick edit does not take.
        right_click_pick(ids[1], "Remove from Group");
        QCOMPARE(row_ids(), QList<qint64>{ids[0]});
        QVERIFY(!manager().get_item(ids[1])->content.isEmpty());
        // Back to the history.
        window->group_bar->clipboard_btn->click();
        QVERIFY(!window->controller->current_group_id);
    }

    void theSelectionMenuActsOnAllSelectedRows() {
        const auto group = manager().create_group("Bin");
        const auto ids = add_texts({"x", "y", "z"});
        auto *window = open_window();
        window->toggle_item_mark(ids[0]);
        window->toggle_item_mark(ids[1]);
        MenuPicker *picker = nullptr;
        right_click_pick(ids[1], "Clear Selection", &picker);
        QVERIFY(picker->seen.contains("Paste Selected"));
        QVERIFY(picker->seen.contains("Paste Selected as Plain Text"));
        QVERIFY(picker->seen.contains("Delete Selected"));
        QVERIFY(!window->selection_manager->has_marks());

        window->toggle_item_mark(ids[0]);
        window->toggle_item_mark(ids[1]);
        right_click_pick(ids[0], "Paste Selected as Plain Text");
        QTRY_COMPARE(env_.pastes.size(), 1);

        window->toggle_item_mark(ids[0]);
        window->toggle_item_mark(ids[1]);
        right_click_pick(ids[0], "Bin");
        QCOMPARE(manager().get_by_group(*group).size(), 2);

        window->toggle_item_mark(ids[0]);
        window->toggle_item_mark(ids[2]);
        ModalAnswerer yes(true);
        right_click_pick(ids[2], "Delete Selected");
        QCOMPARE(yes.answered(), 1);
        QVERIFY(yes.texts.first().contains("2"));
        QCOMPARE(row_ids(), QList<qint64>{ids[1]});
    }

    void tooLargeAStitchIsRefusedBeforePasting() {
        const auto a = manager().add_item("[40000x30000]", "image", QString("a"));
        const auto b = manager().add_item("[40000x30000]", "image", QString("b"));
        auto *window = open_window();
        window->toggle_item_mark(*a);
        window->toggle_item_mark(*b);
        ModalAnswerer ok(true);
        window->paste_selected();
        QCOMPARE(ok.answered(), 1);
        QVERIFY(ok.texts.first().contains("too large"));
        QTest::qWait(80);
        QVERIFY(env_.pastes.isEmpty());
        // Pin and middle click on an image without stored pixels does nothing.
        click(*a, Qt::MiddleButton);
        window->create_pin_window(*a);
    }

    void newContentArrivesWithoutAReload() {
        const auto ids = add_texts({"a"});
        auto *window = open_window();
        window->selection_manager->move_cursor_to(ids[0]);
        const auto b = manager().add_item("b");
        window->notify_new_content(manager().get_item(*b));
        QCOMPARE(row_ids(), (QList<qint64>{*b, ids[0]}));
        // The selection stays on its item.
        QCOMPARE(window->selection_manager->cursor_id(), std::optional<qint64>(ids[0]));
        // A hidden window refreshes on its next show instead.
        window->hide();
        const auto c = manager().add_item("c");
        window->notify_new_content(manager().get_item(*c));
        window->request_data_refresh("test");
        window->show();
        QTRY_COMPARE(row_ids().first(), *c);
        // Visible: a refresh request reloads.
        QVERIFY(manager().delete_item(*c));
        window->request_data_refresh();
        QCOMPARE(row_ids().first(), *b);
        window->on_manage_data_changed();
    }

    void eachPeriodCoversItsDays() {
        FilterBar bar;
        bar.today = [] { return QDate(2026, 3, 3); };
        QSignalSpy picked(&bar, &FilterBar::period_picked);
        QVERIFY(!bar.date_range());
        // Both ends count, across the end of a month as well.
        const std::tuple<FilterBar::Period, QDate, QDate> periods[] = {
            {FilterBar::Period::Today, QDate(2026, 3, 3), QDate(2026, 3, 3)},
            {FilterBar::Period::Week, QDate(2026, 2, 25), QDate(2026, 3, 3)},
            {FilterBar::Period::Month, QDate(2026, 2, 2), QDate(2026, 3, 3)},
            // The custom dates begin as the period picked before.
            {FilterBar::Period::Custom, QDate(2026, 2, 2), QDate(2026, 3, 3)},
        };
        for (const auto &[period, first, last] : periods) {
            bar.set_period(period);
            QVERIFY(bar.date_range() == std::optional(DateRange(first, last)));
        }
        QCOMPARE(picked.size(), 4);
        QCOMPARE(bar.time_button->text(), QString::fromUtf8("02/02 – 03/03"));
        QCOMPARE(bar.time_button->toolTip(), QString::fromUtf8("2026/02/02 – 2026/03/03"));
        bar.reset();
        QVERIFY(!bar.date_range());
        QCOMPARE(picked.size(), 4);
        // From all time they begin as the last week.
        bar.set_period(FilterBar::Period::Custom);
        QVERIFY(bar.date_range() == std::optional(DateRange(QDate(2026, 2, 25), QDate(2026, 3, 3))));
    }

    void customDatesApplyAsTheyArePicked() {
        add_texts({"apple", "banana"});
        auto *window = open_window();
        auto *bar = window->filter_bar;
        window->time_filter_toggle_btn->click();
        pick_period(QString::fromUtf8("Custom range…"));
        QTRY_VERIFY(bar->date_popup());
        QPointer<DateRangePopup> popup = bar->date_popup();
        QVERIFY(popup->isVisible());
        QVERIFY(window->owns_window(popup));
        const QDate now = QDate::currentDate();
        QCOMPARE(popup->start_edit->date(), now.addDays(-6));
        QCOMPARE(popup->end_edit->date(), now);
        QCOMPARE(window->list_widget->count(), 2);
        // An end before the start takes the start along.
        popup->end_edit->setDate(QDate(2000, 1, 2));
        QCOMPARE(popup->start_edit->date(), QDate(2000, 1, 2));
        QCOMPARE(window->list_widget->count(), 0);
        QCOMPARE(bar->time_button->text(), QString("01/02"));
        popup->start_edit->setDate(now);
        QCOMPARE(popup->end_edit->date(), now);
        QCOMPARE(window->list_widget->count(), 2);
        // Esc closes the dates only, and the range stays.
        QTest::keyClick(popup->start_edit, Qt::Key_Escape);
        QTRY_VERIFY(!popup);
        QVERIFY(window->isVisible());
        QVERIFY(bar->date_range() == std::optional(DateRange(now, now)));
        // Opened again they are where they were left; Enter closes them too.
        pick_period(QString::fromUtf8("Custom range…"));
        QTRY_VERIFY(bar->date_popup());
        popup = bar->date_popup();
        QCOMPARE(popup->start_edit->date(), now);
        QTest::keyClick(popup->end_edit, Qt::Key_Return);
        QTRY_VERIFY(!popup);
        // The window going away takes them along.
        pick_period(QString::fromUtf8("Custom range…"));
        QTRY_VERIFY(bar->date_popup());
        popup = bar->date_popup();
        window->hide();
        QTRY_VERIFY(!popup);
    }

    void aPeriodCountsFromTheDayTheWindowOpens() {
        add_texts({"apple"});
        auto *window = open_window();
        window->time_filter_toggle_btn->click();
        pick_period("Today");
        QCOMPARE(window->list_widget->count(), 1);
        window->filter_bar->today = [] { return QDate::currentDate().addDays(1); };
        window->hide();
        window->show();
        QTRY_COMPARE(window->list_widget->count(), 0);
    }

    void searchTypeAndTimeFilters() {
        add_texts({"apple", "banana"});
        QVERIFY(manager().add_item(file_payload({"C:\\f.txt"}), "file"));
        auto *window = open_window();
        QCOMPARE(window->list_widget->count(), 3);
        window->search_input->setText("apple");
        QTRY_COMPARE(window->list_widget->count(), 1);
        QVERIFY(window->clear_search_btn->isVisible());
        window->clear_search_btn->click();
        QTRY_COMPARE(window->list_widget->count(), 3);

        window->time_filter_toggle_btn->click();
        auto *bar = window->filter_bar;
        QVERIFY(bar->isVisible());
        // One click per type; the picked one is the only one marked.
        const auto checked = [bar] {
            QList<int> indexes;
            for (int index = 0; index < bar->type_buttons.size(); ++index)
                if (bar->type_buttons[index]->isChecked()) indexes << index;
            return indexes;
        };
        QCOMPARE(checked(), QList<int>{0});
        bar->type_buttons[6]->click();
        QCOMPARE(checked(), QList<int>{6});
        QCOMPARE(bar->type_buttons[6]->toolTip(), QString("File"));
        QCOMPARE(window->list_widget->count(), 1);
        bar->type_buttons[2]->click();
        QCOMPARE(bar->type_buttons[2]->toolTip(), QString("Link"));
        QCOMPARE(window->list_widget->count(), 0);
        bar->type_buttons[0]->click();
        QCOMPARE(window->list_widget->count(), 3);
        bar->type_buttons[1]->click();
        QCOMPARE(window->list_widget->count(), 2);

        // The period works along with the type.
        QCOMPARE(bar->time_button->text(), QString("All time"));
        pick_period("Today");
        QCOMPARE(bar->time_button->text(), QString("Today"));
        QCOMPARE(window->list_widget->count(), 2);
        // Closing the bar drops both filters.
        window->time_filter_toggle_btn->click();
        QVERIFY(!bar->isVisible());
        QCOMPARE(window->list_widget->count(), 3);
        window->time_filter_toggle_btn->click();
        QCOMPARE(checked(), QList<int>{0});
        QCOMPARE(bar->time_button->text(), QString("All time"));
        window->time_filter_toggle_btn->click();
        // The search is dropped on hide unless kept.
        window->search_input->setText("banana");
        window->hide();
        QVERIFY(window->search_input->text().isEmpty());
        env_.config->set_clipboard_preserve_search(true);
        window->show();
        window->search_input->setText("banana");
        window->hide();
        QCOMPARE(window->search_input->text(), QString("banana"));
    }

    void theGearPanelChangesTheWindow() {
        const auto restore = qScopeGuard([] { get_theme_manager()->set_theme("light"); });
        const auto ids = add_texts({"a", "b"});
        auto *window = open_window();
        auto *panel = open_gear_panel();
        QVERIFY(panel && panel->isVisible());
        // It shows what the window has now.
        QCOMPARE(panel->font_value->text(), QString::number(env_.config->get_clipboard_font_size()));
        QVERIFY(!panel->close_after_paste_switch->isChecked());
        QVERIFY(!panel->close_on_click_outside_switch->isChecked());
        QVERIFY(panel->paste_html_switch->isChecked());

        panel->close_after_paste_switch->click();
        QVERIFY(env_.config->get_clipboard_close_after_paste());
        QVERIFY(!env_.config->get_clipboard_close_on_click_outside());
        panel->close_on_click_outside_switch->click();
        QVERIFY(env_.config->get_clipboard_close_on_click_outside());
#ifdef Q_OS_WIN
        QVERIFY(!panel->no_activate_switch->isChecked());
        panel->no_activate_switch->click();
        QVERIFY(env_.config->get_clipboard_no_activate());
#else
        QVERIFY(!panel->no_activate_switch);
#endif
        QVERIFY2(!window->shows_without_focus(), "the open window keeps how it opened");
        panel->paste_html_switch->click();
        QVERIFY(!window->controller->paste_with_html);

        const auto opacity = env_.config->get_clipboard_window_opacity_options().toList();
        QVERIFY(opacity.size() > 1);
        panel->opacity_slider->setValue(1);
        QCOMPARE(env_.config->get_clipboard_window_opacity(), qint64(opacity[1].toInt()));
        QCOMPARE(window->window_opacity, opacity[1].toInt());
        panel->opacity_slider->setValue(0);
        QCOMPARE(env_.config->get_clipboard_window_opacity(), qint64(opacity[0].toInt()));

        const auto fonts = env_.config->get_clipboard_font_size_options().toList();
        while (panel->font_smaller->isEnabled()) panel->font_smaller->click();
        QCOMPARE(env_.config->get_clipboard_font_size(), qint64(fonts.first().toInt()));
        QCOMPARE(window->font_size, fonts.first().toInt());
        panel->image_group->button(2)->click();
        QCOMPARE(env_.config->get_clipboard_image_size(), QString("large"));
        panel->preview_group->button(1)->click();
        QCOMPARE(env_.config->get_clipboard_preview_size(), QString("medium"));
        panel->preview_group->button(0)->click();

        // A theme picked in the panel recolours the window too.
        for (ThemeChip *chip : panel->theme_chips)
            if (chip->theme_name == "green") chip->click();
        QCOMPARE(env_.config->get_clipboard_theme(), QString("green"));
        QTRY_COMPARE(window->current_theme.name, QString("green"));
        QVERIFY(!window->grab().isNull());

        // An action closes the panel before it runs.
        panel->add_button->click();
        QTRY_VERIFY(!window->settings_panel());
        QVERIFY(get_existing_manage_dialog());
        QVERIFY(get_existing_manage_dialog()->isVisible());
        QSignalSpy settings(window, &ClipboardWindow::settings_requested);
        open_gear_panel()->settings_button->click();
        QCOMPARE(settings.size(), 1);

        // While the panel is open the gear holds a wash of the accent; a press on the gear closes the panel and is not replayed to it.
        window->menu_btn->click();
        QTRY_VERIFY(window->settings_panel() && window->settings_panel()->isVisible());
        const QPoint inside(2, window->menu_btn->height() / 2);
        const auto gear_fill = [window, inside] { return window->menu_btn->grab().toImage().pixelColor(inside); };
        const QColor open_fill = gear_fill();
        SettingPanel *open_panel = window->settings_panel();
        const QPoint on_gear = window->menu_btn->mapToGlobal(window->menu_btn->rect().center());
        QMouseEvent press(QEvent::MouseButtonPress, open_panel->mapFromGlobal(on_gear), on_gear, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(open_panel, &press);
        QVERIFY(open_panel->testAttribute(Qt::WA_NoMouseReplay));
        QTRY_VERIFY(!window->settings_panel());
        const QColor accent(window->current_theme.colors.accent_primary);
        QVERIFY(color_distance(open_fill, accent) < color_distance(gear_fill(), accent));
    }

    // What left the gear for the settings window still reaches the open window.
    void settingsSavedElsewhereReachTheWindow() {
        const auto ids = add_texts({"a"});
        auto *window = open_window();
        const auto item = window->get_item_data(ids[0]);
        QVERIFY(item);
        QVERIFY(!window->item_delegate->meta_text(*item).isEmpty());
        env_.config->set_clipboard_show_metadata(false);
        window->apply_saved_settings({"clipboard_show_metadata"});
        // The time goes from every row.
        QVERIFY(window->item_delegate->meta_text(*item).isEmpty());
        for (const char *position : {"left", "top", "right"}) {
            env_.config->set_clipboard_group_bar_position(position);
            window->apply_saved_settings({"clipboard_group_bar_position"});
            QCOMPARE(window->group_bar_position, QString(position));
            QVERIFY(!window->grab().isNull());
        }
    }

    void theGearPanelClearsLooseItemsAfterAsking() {
        const auto group = manager().create_group("Work");
        const auto ids = add_texts({"loose", "grouped", "pinned"});
        QVERIFY(manager().move_to_group(ids[1], *group));
        QVERIFY(manager().toggle_pin(ids[2]));
        open_window();
        QCOMPARE(row_ids().size(), 3);
        {
            ModalAnswerer no(false);
            open_gear_panel()->clear_button->click();
            QCOMPARE(no.answered(), 1);
        }
        QVERIFY(manager().get_item(ids[0]));
        {
            ModalAnswerer yes(true);
            open_gear_panel()->clear_button->click();
            QCOMPARE(yes.answered(), 1);
        }
        QVERIFY(!manager().get_item(ids[0]));
        QCOMPARE(row_ids(), (QList<qint64>{ids[2], ids[1]}));
    }

    // Through the application, as the keys come: the window's own Esc, Enter and pick keys must not take them.
    void theQuestionOverTheWindowTakesItsKeys() {
        const auto ids = add_texts({"older", "newer"});
        auto *window = open_window();
        QTRY_COMPARE(window->list_widget->count(), 2);
        window->selection_manager->move_cursor_to(ids[1]);
        const auto ask = [&](QList<int> keys) {
            int pressed = 0;
            // Polled: the menu opens first, and the question from it.
            QTimer poll;
            connect(&poll, &QTimer::timeout, this, [&] {
                QPointer<QDialog> dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog) return;
                poll.stop();
                for (const int key : keys) {
                    if (!dialog || !dialog->isVisible()) break;
                    QTest::keyClick(dialog.data(), static_cast<Qt::Key>(key));
                    ++pressed;
                }
                if (dialog && dialog->isVisible()) dialog->reject();
            });
            poll.start(10);
            right_click_pick(ids[1], "Delete");
            return pressed;
        };
        QCOMPARE(ask({Qt::Key_1, Qt::Key_Escape}), 2);
        QVERIFY(window->isVisible());
        QVERIFY(manager().get_item(ids[1]));
        QCOMPARE(ask({Qt::Key_Return}), 1);
        QVERIFY(window->isVisible());
        QVERIFY(!manager().get_item(ids[1]));
        QTRY_COMPARE(window->list_widget->count(), 1);
    }

    // Deleting one item can be told not to ask; deleting several still does.
    void deletingOneItemCanStopAskingButDeletingSeveralCannot() {
        const auto restore = qScopeGuard([] { forget_remembered_answers(); });
        const auto ids = add_texts({"one", "two", "three", "four"});
        auto *window = open_window();
        QTRY_COMPARE(window->list_widget->count(), 4);
        {
            ModalAnswerer yes(true, true);
            right_click_pick(ids[0], "Delete");
            QTRY_VERIFY(!manager().get_item(ids[0]));
            QCOMPARE(yes.answered(), 1);
        }
        {
            ModalAnswerer none(false);
            right_click_pick(ids[1], "Delete");
            QTRY_VERIFY(!manager().get_item(ids[1]));
            QCOMPARE(none.answered(), 0);
            window->toggle_item_mark(ids[2]);
            window->toggle_item_mark(ids[3]);
            right_click_pick(ids[3], "Delete Selected");
            QCOMPARE(none.answered(), 1);
        }
        QVERIFY(manager().get_item(ids[2]) && manager().get_item(ids[3]));
    }

    void theClearConfirmationStaysAboveTheClipboardWindow() {
#ifndef Q_OS_WIN
        QSKIP("checks the Windows window order");
#else
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        auto *window = open_window();
        auto *panel = open_gear_panel();
        QVERIFY(panel && panel->isVisible());
        bool shown = false;
        QObject check;
        QTimer::singleShot(0, &check, [window, &shown] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close_dialog = qScopeGuard([dialog] { dialog->reject(); });
            const auto owner = reinterpret_cast<HWND>(window->winId());
            const auto confirmation = reinterpret_cast<HWND>(dialog->winId());
            shown = IsWindowVisible(confirmation);
            QCOMPARE(GetWindow(confirmation, GW_OWNER), owner);
            auto above = GetWindow(owner, GW_HWNDPREV);
            while (above && above != confirmation) above = GetWindow(above, GW_HWNDPREV);
            QCOMPARE(above, confirmation);
        });
        panel->clear_button->click();
        QVERIFY(shown);
#endif
    }

    void theSearchKeyGoesIntoTheSearchBoxAndBackOut() {
        const auto restore = qScopeGuard([this] { env_.config->set_inapp_shortcut(SEARCH_SHORTCUT, "ctrl+f"); });
        add_texts({"older", "newer"});
        auto *window = open_window();
        QTRY_COMPARE(window->list_widget->count(), 2);
        window->activateWindow();
        QTRY_VERIFY(window->isActiveWindow());
        window->list_widget->setFocus();
        // Ctrl+F by default: into the search box, and pressed there back to the list, with the search kept
        // and the cursor on the first row when it had none.
        QVERIFY(key(Qt::Key_F, Qt::ControlModifier));
        QTRY_COMPARE(QApplication::focusWidget(), window->search_input);
        window->search_input->setText("e");
        QTest::qWait(400);
        QTRY_COMPARE(window->list_widget->count(), 2);
        window->selection_manager->clear_cursor();
        QVERIFY(key(Qt::Key_F, Qt::ControlModifier));
        QTRY_COMPARE(QApplication::focusWidget(), window->list_widget);
        QCOMPARE(window->search_input->text(), QString("e"));
        QCOMPARE(window->selection_manager->cursor_row(), 0);
        // Another key takes its place; cleared, there is none.
        env_.config->set_inapp_shortcut(SEARCH_SHORTCUT, "ctrl+k");
        QVERIFY(!key(Qt::Key_F, Qt::ControlModifier));
        QVERIFY(key(Qt::Key_K, Qt::ControlModifier));
        QTRY_COMPARE(QApplication::focusWidget(), window->search_input);
        env_.config->set_inapp_shortcut(SEARCH_SHORTCUT, "");
        QVERIFY(!key(Qt::Key_K, Qt::ControlModifier));
    }

    void theGroupBarSwitchesGroupsByMouseAndKeyboard() {
        const auto work = manager().create_group("Work", std::nullopt, QString::fromUtf8("💼"));
        const auto apps = manager().create_group("Apps", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        const auto ids = add_texts({"in work", "loose"});
        QVERIFY(manager().move_to_group(ids[0], *work));
        auto *window = open_window();
        QTRY_COMPARE(window->group_bar->group_buttons.size(), 2);
        QVERIFY(!window->grab().isNull());

        // Wherever the bar is, left and right in the list step through the groups in the bar's order and wrap around;
        // up and down stay with the list.
        const auto group = [window] { return window->controller->current_group_id; };
        for (const char *position : {"left", "top", "right"}) {
            env_.config->set_clipboard_group_bar_position(position);
            window->apply_saved_settings({"clipboard_group_bar_position"});
            QTRY_COMPARE(window->group_bar->group_buttons.size(), 2);
            window->group_bar->switch_to_group(std::nullopt);
            QTest::keyClick(window->list_widget, Qt::Key_Right);
            QCOMPARE(group(), std::optional<qint64>(*work));
            QTest::keyClick(window->list_widget, Qt::Key_Right);
            QCOMPARE(group(), std::optional<qint64>(*apps));
            QTest::keyClick(window->list_widget, Qt::Key_Right);
            QVERIFY(!group());
            QTest::keyClick(window->list_widget, Qt::Key_Left);
            QCOMPARE(group(), std::optional<qint64>(*apps));
            window->group_bar->switch_to_group(std::nullopt);
            QTRY_COMPARE(window->list_widget->count(), 2);
            window->selection_manager->move_cursor_to(ids[1]);
            QTest::keyClick(window->list_widget, Qt::Key_Down);
            QCOMPARE(window->selection_manager->cursor_id(), std::optional<qint64>(ids[0]));
            QTest::keyClick(window->list_widget, Qt::Key_Up);
            QCOMPARE(window->selection_manager->cursor_id(), std::optional<qint64>(ids[1]));
            QVERIFY(!group());
        }
        // In the search box they move the text cursor instead.
        window->search_input->setText("abc");
        window->search_input->setFocus();
        window->search_input->setCursorPosition(3);
        QTest::keyClick(window->search_input, Qt::Key_Left);
        QCOMPARE(window->search_input->cursorPosition(), 2);
        QVERIFY(!group());
        window->search_input->clear();

        // The group menu edits, moves and deletes.
        auto group_menu = [window](int index, const QString &entry) {
            MenuPicker picker(entry);
            QPushButton *button = window->group_bar->group_buttons[index];
            emit button->customContextMenuRequested(QPoint(1, 1));
            return picker.picked;
        };
        QVERIFY(group_menu(0, "Move Down"));
        QCOMPARE(manager().get_groups().first().id, *apps);
        QVERIFY(group_menu(1, "Move Up"));
        QCOMPARE(manager().get_groups().first().id, *work);
        QVERIFY(group_menu(0, "Edit"));
        QVERIFY(get_existing_manage_dialog());
        QCOMPARE(get_existing_manage_dialog()->editing_group_id, std::optional<qint64>(*work));
        {
            ModalAnswerer yes(true);
            QVERIFY(group_menu(0, "Delete Group"));
            QCOMPARE(yes.answered(), 1);
        }
        QTRY_COMPARE(window->group_bar->group_buttons.size(), 1);
        // Its item went back to the history.
        QVERIFY(manager().get_item(ids[0]));

        // The add and close buttons.
        window->group_bar->add_group_btn->click();
        QVERIFY(get_existing_manage_dialog()->isVisible());
        window->group_bar->close_btn->click();
        QVERIFY(!window->isVisible());
    }

    void groupsThatDoNotFitGoIntoAMenu() {
        QList<qint64> groups;
        for (int i = 0; i < 20; ++i) groups << manager().create_group(QString("G%1").arg(i)).value_or(-1);
        QString last_label;
        for (const auto &group : manager().get_groups())
            if (group.id == groups.last()) last_label = group.name;
        auto *window = open_window();
        auto overflow_button = [window]() -> QPushButton * {
            for (auto *button : window->group_bar->findChildren<QPushButton *>())
                if (button->objectName() == "group_overflow" && button->isVisible()) return button;
            return nullptr;
        };
        QTRY_VERIFY(overflow_button());
        QVERIFY(window->group_bar->group_buttons.size() < 20);
        QCOMPARE(overflow_button()->geometry().center().x(), window->group_bar->add_group_btn->geometry().center().x());
        MenuPicker picker(last_label);
        overflow_button()->click();
        QVERIFY(picker.picked);
        QVERIFY(picker.with_icon.contains(last_label));
        QCOMPARE(window->controller->current_group_id, std::optional<qint64>(groups.last()));
        // The chosen group takes the last visible place at once.
        QVERIFY(std::any_of(window->group_bar->group_buttons.begin(), window->group_bar->group_buttons.end(),
                                [&groups](QPushButton *button) { return button->isChecked() && button->property("group_id").toLongLong() == groups.last(); }));
        QVERIFY(!window->grab().isNull());
    }

    void arrowKeysReachTheListFromTheSearchBox() {
        add_texts({"a"});
        auto *window = open_window();
        window->search_input->setFocus();
        QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
        QApplication::sendEvent(window, &down);
        QVERIFY(window->selection_manager->cursor_id());
    }

    void aFileGroupOpensFilesInsteadOfPasting() {
        const QString path = QDir::toNativeSeparators(env_.dir.filePath("doc.txt"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
        file.close();
        const auto apps = manager().create_group("Apps", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        const auto first = manager().add_item(file_payload({path}), "file");
        const auto second = manager().add_item(file_payload({QDir::toNativeSeparators(env_.dir.filePath("missing.txt"))}), "file");
        QVERIFY(manager().move_to_group(*first, *apps) && manager().move_to_group(*second, *apps));
        auto *window = open_window();
        QTRY_VERIFY(!window->group_bar->group_buttons.isEmpty());
        window->group_bar->group_buttons.first()->click();
        QCOMPARE(window->list_widget->count(), 2);
        QVERIFY(!window->grab().isNull());
        click(*first);
        QTRY_COMPARE(urls_.urls.size(), 1);
        QCOMPARE(QDir::toNativeSeparators(urls_.urls.first().toLocalFile()), path);
        QVERIFY(env_.pastes.isEmpty());
        // A selection opens each existing file; an explicit paste still pastes.
        window->show();
        window->toggle_item_mark(*first);
        window->toggle_item_mark(*second);
        window->paste_selected();
        QTRY_COMPARE(urls_.urls.size(), 2);
        // Shift+Enter pastes the path as text.
        window->show();
        window->selection_manager->move_cursor_to(*first);
        QVERIFY(key(Qt::Key_Return, Qt::ShiftModifier));
        QTRY_COMPARE(env_.pastes.size(), 1);
        right_click_pick(*first, "File Name");
        QTRY_COMPARE(env_.pastes.size(), 2);
    }

    void pathAndLinkTextOpenWhatTheyName() {
        const QString path = QDir::toNativeSeparators(env_.dir.filePath("notes.txt"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        const auto apps = manager().create_group("Apps", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        const auto ids = add_texts({"\"" + path + "\"", "www.example.com"});
        QVERIFY(apps && manager().move_to_group(ids[0], *apps));
        auto *window = open_window();
        QTRY_VERIFY(!window->group_bar->group_buttons.isEmpty());
        right_click_pick(ids[1], "Open in Browser");
        QTRY_COMPARE(urls_.urls.size(), 1);
        QCOMPARE(urls_.urls.first(), QUrl("https://www.example.com"));
        // In a quick launch group a click opens the path instead of pasting it.
        window->show();
        window->group_bar->group_buttons.first()->click();
        QCOMPARE(window->list_widget->count(), 1);
        click(ids[0]);
        QTRY_COMPARE(urls_.urls.size(), 2);
        QCOMPARE(QDir::toNativeSeparators(urls_.urls.last().toLocalFile()), path);
        QVERIFY(env_.pastes.isEmpty());
    }

    void aFileGroupPastesWhatItCannotOpen() {
        const auto apps = manager().create_group("Apps");
        QVERIFY(apps);
        const auto text = add_texts({"plain text"}).first();
        const auto file = manager().add_item(file_payload({QDir::toNativeSeparators(env_.dir.filePath("missing.txt"))}), "file");
        QVERIFY(file && manager().move_to_group(text, *apps) && manager().move_to_group(*file, *apps));
        // The type changes after the text went in: quick launch groups still hold it.
        QVERIFY(manager().update_group(*apps, "Apps", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE)));
        auto *window = open_window();
        QTRY_VERIFY(!window->group_bar->group_buttons.isEmpty());
        window->group_bar->group_buttons.first()->click();
        QCOMPARE(window->list_widget->count(), 2);
        click(text);
        QTRY_COMPARE(env_.pastes.size(), 1);
        QVERIFY(urls_.urls.isEmpty());
        // A selection with a text in it is pasted as one, nothing is opened.
        window->show();
        window->toggle_item_mark(text);
        window->toggle_item_mark(*file);
        window->paste_selected();
        QTRY_COMPARE(env_.pastes.size(), 2);
        QVERIFY(urls_.urls.isEmpty());
    }

    void quickLaunchOpensLinksByClickEnterAndMultipleSelection() {
        const auto apps = manager().create_group("Launch", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        QVERIFY(apps);
        const auto ids = add_texts({"https://example.com/page", "www.example.com"});
        for (qint64 id : ids) QVERIFY(manager().move_to_group(id, *apps));
        auto *window = open_window();
        QTRY_VERIFY(!window->group_bar->group_buttons.isEmpty());
        window->group_bar->group_buttons.first()->click();
        click(ids[0]);
        QTRY_COMPARE(urls_.urls.size(), 1);
        QCOMPARE(urls_.urls.last(), QUrl("https://example.com/page"));
        window->show();
        window->selection_manager->move_cursor_to(ids[1]);
        QVERIFY(key(Qt::Key_Return));
        QTRY_COMPARE(urls_.urls.size(), 2);
        QCOMPARE(urls_.urls.last(), QUrl("https://www.example.com"));
        window->show();
        for (qint64 id : ids) window->toggle_item_mark(id);
        window->paste_selected();
        QTRY_COMPARE(urls_.urls.size(), 4);
        QVERIFY(env_.pastes.isEmpty());
        window->show();
        window->selection_manager->move_cursor_to(ids[0]);
        QVERIFY(key(Qt::Key_Return, Qt::ShiftModifier));
        QTRY_COMPARE(env_.pastes.size(), 1);
        QCOMPARE(urls_.urls.size(), 4);
    }

    void aFilterGroupFixesTheType() {
        add_texts({"apple", "banana"});
        QVERIFY(manager().add_item(file_payload({"C:\\f.txt"}), "file"));
        QVERIFY(manager().create_group("Text", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILTER), FilterRule::of_kind("text")));
        auto *window = open_window();
        QTRY_VERIFY(!window->group_bar->group_buttons.isEmpty());
        window->time_filter_toggle_btn->click();
        const auto &types = window->filter_bar->type_buttons;
        QVERIFY(types[0]->isEnabled() && types[0]->isChecked());
        window->group_bar->group_buttons.first()->click();
        QCOMPARE(window->list_widget->count(), 2);
        for (QToolButton *button : types) QVERIFY(!button->isEnabled());
        QVERIFY(types[1]->isChecked());
        // Back in the history the choice is the user's again.
        window->group_bar->clipboard_btn->click();
        QCOMPARE(window->list_widget->count(), 3);
        for (QToolButton *button : types) QVERIFY(button->isEnabled());
        QVERIFY(types[0]->isChecked() && !types[1]->isChecked());
        QVERIFY(!window->grab().isNull());
    }

    void themeScaleAndLanguageChangesRestyle() {
        add_texts({"a"});
        auto *window = open_window();
        auto *themes = get_theme_manager();
        const QString original = themes->get_current_theme().name;
        for (const auto &[name, swatch] : PRESET_THEME_SWATCHES()) {
            QVERIFY(themes->set_theme(name));
            QCOMPARE(window->current_theme.name, name);
            QVERIFY(!window->grab().isNull());
        }
        QVERIFY(themes->set_theme(original));
        themes->notify_font_size_changed(20);
        themes->notify_opacity_changed(30);
        QCOMPARE(window->window_opacity, 30);
        themes->notify_opacity_changed(0);
        get_ui_scale().set_percent(150);
        QVERIFY(!window->grab().isNull());
        get_ui_scale().set_percent(100);
        I18nManager::load_language("zh");
        I18nManager::load_language("en");
        QVERIFY(!window->grab().isNull());
    }

    void theBottomBarButtonsCarryIconsNotSymbols() {
        // A symbol character or the style's own arrow is drawn differently on each Windows version.
        const auto ids = add_texts({"a"});
        auto *window = open_window();
        auto *themes = get_theme_manager();
        const QString original = themes->get_current_theme().name;
        const auto restore = qScopeGuard([themes, original] {
            themes->set_theme(original);
            get_ui_scale().set_percent(100);
        });
        auto *toggle = window->time_filter_toggle_btn;
        for (const char *name : {"light", "dark"}) {
            QVERIFY(themes->set_theme(name));
            const auto &colors = preset_theme(name)->colors;
            QVERIFY(window->menu_btn->text().isEmpty());
            QCOMPARE(icon_color(window->menu_btn->icon()), QColor(colors.text_secondary));
            QVERIFY(toggle->text().isEmpty());
            QCOMPARE(toggle->arrowType(), Qt::NoArrow);
            QVERIFY(!toggle->isChecked());
            QCOMPARE(icon_color(toggle->icon()), QColor(colors.text_secondary));
            // Open, the funnel takes the accent.
            toggle->click();
            QVERIFY(window->filter_bar->isVisible());
            QCOMPARE(icon_color(toggle->icon()), QColor(colors.text_accent));
            toggle->click();
            QVERIFY(!window->filter_bar->isVisible());
            QCOMPARE(icon_color(toggle->icon()), QColor(colors.text_secondary));
            QVERIFY(window->clear_search_btn->text().isEmpty());
            QCOMPARE(icon_color(window->clear_search_btn->icon()), QColor(colors.text_tertiary));
        }
        QCOMPARE(window->menu_btn->iconSize(), QSize(16, 16));
        QCOMPARE(toggle->iconSize(), QSize(16, 16));
        get_ui_scale().set_percent(150);
        QCOMPARE(window->menu_btn->iconSize(), QSize(24, 24));
        QCOMPARE(toggle->iconSize(), QSize(24, 24));

        window->toggle_item_mark(ids[0]);
        auto *exit_button = window->selection_bar->exit_button;
        QVERIFY(exit_button->text().isEmpty());
        QCOMPARE(icon_color(exit_button->icon()), QColor("#FFFFFF"));
    }

    void theDividersAroundTheListStandOutOnEveryTheme() {
        add_texts({"a"});
        env_.config->set_clipboard_window_opacity(0);
        auto *themes = get_theme_manager();
        const QString original = themes->get_current_theme().name;
        const auto restore = qScopeGuard([themes, original] { themes->set_theme(original); });
        for (const char *position : {"top", "right"}) {
            env_.config->set_clipboard_group_bar_position(position);
            auto *window = open_window();
            for (const auto &[name, theme] : PRESET_THEMES()) {
                QVERIFY(themes->set_theme(name));
                const QImage image = window->grab().toImage();
                const auto at = [&](QWidget *widget, const QPoint &point) { return image.pixelColor(widget->mapTo(window, point)); };
                const QColor bottom_line = at(window->bottom_bar, QPoint(window->bottom_bar->width() / 2, 0));
                const QColor list = at(window->bottom_bar, QPoint(window->bottom_bar->width() / 2, -6));
                const QColor group_line = QString(position) == "top" ? at(window->group_bar, QPoint(window->group_bar->width() / 2, window->group_bar->height() - 1))
                                                                     : at(window->group_bar, QPoint(0, window->group_bar->height() / 2));
                QCOMPARE(list, QColor(theme.colors.bg_primary));
                // Clear on dark themes as on light ones, where the border colors fade into the ground.
                QVERIFY2(color_distance(bottom_line, list) >= 30, qPrintable(name));
                // Drawn once: the bar's children do not lay the same translucent line over it again.
                QCOMPARE(group_line, bottom_line);
            }
            window_->close();
            window_.reset();
        }
    }

    void theFilterFunnelIsSelectedWhileTheFiltersAreOpen() {
        add_texts({"a"});
        auto *window = open_window();
        auto *toggle = window->time_filter_toggle_btn;
        const QPoint inside(2, toggle->height() / 2);
        const QColor accent(window->current_theme.colors.accent_primary);
        const auto fill = [&] { return toggle->grab().toImage().pixelColor(inside); };
        QVERIFY(toggle->isCheckable());
        QCOMPARE(toggle->toolTip(), ClipboardWindow::tr_text("Open filters"));
        const QColor closed = fill();
        toggle->click();
        QVERIFY(toggle->isChecked());
        QCOMPARE(toggle->toolTip(), ClipboardWindow::tr_text("Close filters"));
        // Selected, the button holds a wash of the accent.
        const QColor open = fill();
        QVERIFY(open != closed);
        QVERIFY(color_distance(open, accent) < color_distance(closed, accent));
        toggle->click();
        QVERIFY(!toggle->isChecked());
        QVERIFY(!window->filter_bar->isVisible());
        QCOMPARE(fill(), closed);
    }

    void theScrollbarFollowsTheClipboardTheme_data() {
        QTest::addColumn<int>("scale");
        QTest::newRow("100-percent") << 100;
        QTest::newRow("150-percent") << 150;
    }

    void theScrollbarFollowsTheClipboardTheme() {
        QFETCH(int, scale);
        auto *themes = get_theme_manager();
        const QString original = themes->get_current_theme().name;
        const auto restore = qScopeGuard([themes, original] {
            themes->set_theme(original);
            get_ui_scale().set_percent(100);
        });
        get_ui_scale().set_percent(scale);
        QStringList texts;
        for (int i = 0; i < 50; ++i) texts << QString("Item %1").arg(i);
        add_texts(texts);
        auto *window = open_window();
        auto *list = window->list_widget;
        auto *scrollbar = list->verticalScrollBar();
        QTRY_VERIFY(scrollbar->maximum() > 0);
        QTest::mouseMove(list->viewport(), QPoint(20, 20));
        for (const char *name : {"dark", "light"}) {
            QVERIFY(themes->set_theme(name));
            QTRY_COMPARE(scrollbar->width(), scaled(6));
            QStyleOptionSlider option;
            option.initFrom(scrollbar);
            option.orientation = Qt::Vertical;
            option.minimum = scrollbar->minimum();
            option.maximum = scrollbar->maximum();
            option.pageStep = scrollbar->pageStep();
            option.sliderPosition = scrollbar->sliderPosition();
            option.sliderValue = scrollbar->value();
            const QRect thumb = scrollbar->style()->subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarSlider, scrollbar);
            QVERIFY(!thumb.isEmpty());
            const QImage image = scrollbar->grab().toImage();
            const QPoint center = thumb.center() * image.devicePixelRatio();
            const QColor handle = image.pixelColor(center);
            QCOMPARE(handle, QColor(window->current_theme.colors.text_secondary));
            QVERIFY(color_distance(handle, QColor(window->current_theme.colors.bg_primary)) >= 80);
        }
        auto *last_item = list->item(list->count() - 1);
        list->scrollToItem(last_item, QAbstractItemView::PositionAtBottom);
        QVERIFY(list->visualItemRect(last_item).intersects(list->viewport()->rect()));
        window->search_input->setText("Item 49");
        QTRY_COMPARE(list->count(), 1);
        QTRY_COMPARE(scrollbar->maximum(), 0);
        QTRY_VERIFY(!scrollbar->isVisible());
    }

    void theGroupBarMarksTheCurrentGroupAlongItsOuterEdge_data() {
        QTest::addColumn<int>("scale");
        QTest::newRow("100-percent") << 100;
        QTest::newRow("150-percent") << 150;
    }

    void theGroupBarMarksTheCurrentGroupAlongItsOuterEdge() {
        QFETCH(int, scale);
        const auto restore_scale = qScopeGuard([] { get_ui_scale().set_percent(100); });
        get_ui_scale().set_percent(scale);
        const auto work = manager().create_group("Work", std::nullopt, QString::fromUtf8("💼"));
        QVERIFY(work);
        const struct {
            const char *position;
            Qt::Edge edge;
        } cases[] = {{"top", Qt::BottomEdge}, {"left", Qt::LeftEdge}, {"right", Qt::RightEdge}};
        auto *themes = get_theme_manager();
        const QString original = themes->get_current_theme().name;
        const auto restore = qScopeGuard([themes, original] { themes->set_theme(original); });
        QVERIFY(themes->set_theme("light"));
        for (const auto &position_case : cases) {
            const char *position = position_case.position;
            const Qt::Edge edge = position_case.edge;
            env_.config->set_clipboard_group_bar_position(position);
            auto *window = open_window();
            auto *bar = window->group_bar;
            QTRY_COMPARE(bar->group_buttons.size(), 1);
            const QColor accent(window->current_theme.colors.accent_primary);
            // Measure the solid accent from the edge toward the button's center.
            const auto mark_thickness = [&](QPushButton *button) {
                const QImage image = button->grab().toImage();
                const QColor current_accent(window->current_theme.colors.accent_primary);
                const int depth = edge == Qt::BottomEdge ? image.height() : image.width();
                int thickness = 0;
                for (; thickness < depth; ++thickness) {
                    const QPoint at = edge == Qt::BottomEdge ? QPoint(image.width() / 2, image.height() - 1 - thickness)
                                      : edge == Qt::LeftEdge ? QPoint(thickness, image.height() / 2)
                                                             : QPoint(image.width() - 1 - thickness, image.height() / 2);
                    if (image.pixelColor(at) != current_accent) break;
                }
                return thickness;
            };
            const int expected_thickness = qRound(scaled(4) * bar->clipboard_btn->devicePixelRatioF());
            QVERIFY2(bar->clipboard_btn->indicator_edge() == edge, position);
            QVERIFY2(bar->group_buttons.first()->indicator_edge() == edge, position);
            // The records button is current to begin with; switching moves the line.
            QCOMPARE(mark_thickness(bar->clipboard_btn), expected_thickness);
            QCOMPARE(mark_thickness(bar->group_buttons.first()), 0);
            bar->group_buttons.first()->click();
            QCOMPARE(mark_thickness(bar->clipboard_btn), 0);
            QCOMPARE(mark_thickness(bar->group_buttons.first()), expected_thickness);
            // The line follows a theme change.
            QVERIFY(themes->set_theme("dark"));
            const QColor dark_accent(window->current_theme.colors.accent_primary);
            QVERIFY2(dark_accent != accent, position);
            QCOMPARE(mark_thickness(bar->group_buttons.first()), expected_thickness);
            QVERIFY(themes->set_theme("light"));
            window_->close();
            window_.reset();
        }
    }

    void theGroupBarShowsEmojiAndLineIcons() {
        const auto work = manager().create_group("Work", std::nullopt, QString::fromUtf8("💼"));
        const auto code = manager().create_group("Code", std::nullopt, QString("line:code"));
        const auto links = manager().create_group("Links", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILTER), FilterRule::of_kind("url"));
        QVERIFY(work && code && links);
        auto *window = open_window();
        auto *bar = window->group_bar;
        auto *themes = get_theme_manager();
        const QString original = themes->get_current_theme().name;
        const auto restore = qScopeGuard([themes, original] {
            themes->set_theme(original);
            get_ui_scale().set_percent(100);
        });
        QTRY_COMPARE(bar->group_buttons.size(), 3);
        // The groups show the emoji or line icon the user chose, or their type's line icon, and are named by their tooltips.
        QCOMPARE(bar->clipboard_btn->group_icon(), QString("line:clipboard"));
        QCOMPARE(bar->group_buttons[1]->group_icon(), QString("line:code"));
        QCOMPARE(bar->group_buttons[2]->group_icon(), QString("line:link"));
        QVERIFY(bar->group_buttons.first()->icon().isNull());
        QCOMPARE(bar->group_buttons.first()->text(), QString::fromUtf8("💼"));
        QCOMPARE(bar->group_buttons.first()->toolTip(), QString("Work"));
        // Close and add are line icons with no symbol characters: close in the secondary text color, add in the accent.
        for (const char *name : {"light", "dark"}) {
            QVERIFY(themes->set_theme(name));
            for (QPushButton *button : {bar->close_btn, bar->add_group_btn}) {
                QVERIFY(button->text().isEmpty());
                QVERIFY(!button->icon().isNull());
            }
            // Line icons are the secondary text color, and the accent on the current group.
            for (GroupButton *button : {bar->clipboard_btn, bar->group_buttons[1], bar->group_buttons[2]}) {
                QVERIFY(button->text().isEmpty());
                QCOMPARE(icon_color(button->icon()), QColor(preset_theme(name)->colors.text_secondary));
                QCOMPARE(icon_color(QIcon(button->icon().pixmap(button->iconSize(), QIcon::Normal, QIcon::On))), QColor(preset_theme(name)->colors.accent_primary));
            }
            QCOMPARE(icon_color(bar->close_btn->icon()), QColor(preset_theme(name)->colors.text_secondary));
            QCOMPARE(icon_color(bar->add_group_btn->icon()), QColor(preset_theme(name)->colors.accent_primary));
        }
        QCOMPARE(bar->add_group_btn->toolTip(), QString("New Group"));
        // Side bar buttons are taller than wide, and follow the panel scale.
        QCOMPARE(bar->clipboard_btn->size(), QSize(41, 34));
        QCOMPARE(bar->add_group_btn->size(), QSize(41, 34));
        get_ui_scale().set_percent(150);
        QTRY_COMPARE(bar->clipboard_btn->size(), QSize(62, 51));
        QCOMPARE(bar->close_btn->iconSize(), QSize(21, 21));
        QCOMPARE(bar->clipboard_btn->iconSize(), QSize(30, 30));
        QCOMPARE(bar->add_group_btn->iconSize(), QSize(27, 27));
        QTRY_COMPARE(bar->group_buttons.first()->size(), QSize(62, 51));
    }

    void theSearchBoxHoldsItsOwnMagnifierAndTheBarFollowsTheScale() {
        add_texts({"a"});
        auto *window = open_window();
        const auto restore = qScopeGuard([] { get_ui_scale().set_percent(100); });
        // The magnifier is an icon in the box, not an emoji in the placeholder.
        QVERIFY(!window->search_icon->pixmap().isNull());
        QVERIFY(!window->search_input->placeholderText().contains(QString::fromUtf8("🔍")));
        QCOMPARE(window->search_input->placeholderText(), ClipboardWindow::tr_text("Search"));
        QVERIFY(window->search_box->isAncestorOf(window->search_input));
        QVERIFY(window->search_box->isAncestorOf(window->search_icon));
        QVERIFY(window->search_box->isAncestorOf(window->clear_search_btn));
        // The box, the funnel and the gear are on the bottom bar in that order.
        QVERIFY(window->search_box->geometry().right() < window->time_filter_toggle_btn->geometry().left());
        QVERIFY(window->time_filter_toggle_btn->geometry().right() < window->menu_btn->geometry().left());
        // The box takes a fainter ground while empty, a plain one once it has text.
        const QString empty_style = window->search_box->styleSheet();
        window->search_input->setText("a");
        QVERIFY(window->search_box->styleSheet() != empty_style);
        QVERIFY(window->clear_search_btn->isVisible());

        QCOMPARE(window->bottom_bar->height(), 46);
        QCOMPARE(window->search_box->height(), 30);
        QCOMPARE(window->menu_btn->size(), QSize(32, 32));
        QCOMPARE(window->search_icon->size(), QSize(16, 16));
        get_ui_scale().set_percent(150);
        QCOMPARE(window->bottom_bar->height(), 69);
        QCOMPARE(window->search_box->height(), 45);
        QCOMPARE(window->menu_btn->size(), QSize(48, 48));
        QCOMPARE(window->time_filter_toggle_btn->size(), QSize(48, 48));
        QCOMPARE(window->search_icon->size(), QSize(24, 24));
    }

    void geometrySurvivesReopening() {
        auto *window = open_window();
        window->resize(500, 650);
        window->close();
        window_.reset();
        QSettings stored(env_.dir.filePath("window.ini"), QSettings::IniFormat);
        QCOMPARE(stored.value("window/width").toInt(), 500);
        auto *again = open_window();
        QCOMPARE(again->width(), 500);
    }

    void theWindowOpensAtTheMouseOrWhereItWasLeft() {
        const QRect available = QGuiApplication::primaryScreen()->availableGeometry();
        // Near the top left, so the window opens below and right of the mouse.
        const QPoint cursor = available.topLeft() + QPoint(20, 20);
        QCursor::setPos(cursor);
        QCOMPARE(QCursor::pos(), cursor);
        const auto reopen = [this] {
            window_->hide();
            window_->show();
            QApplication::processEvents();
        };

        env_.config->set_clipboard_open_position("cursor");
        auto *window = open_window();
        window->resize(300, 200);
        QVERIFY(window->width() + 30 <= available.width() && window->height() + 30 <= available.height());
        window->move(available.topLeft() + QPoint(37, 41));
        reopen();
        QCOMPARE(window->pos(), cursor + QPoint(10, 10));

        env_.config->set_clipboard_open_position("previous");
        const QPoint left_at = available.topLeft() + QPoint(37, 41);
        window->move(left_at);
        reopen();
        QCOMPARE(window->pos(), left_at);
        // Also after the application restarts.
        window->close();
        window_.reset();
        window = open_window();
        QCOMPARE(window->pos(), left_at);

        // Hanging over the right edge: pulled back in whole.
        const int width = window->width();
        window->move(available.right() + 1 - width + 30, available.top() + 50);
        reopen();
        QCOMPARE(window->pos(), QPoint(available.right() + 1 - width, available.top() + 50));

        // Off every screen, as after unplugging a monitor: opens at the mouse.
        window->move(available.left() - 10000, available.top() - 10000);
        reopen();
        QCOMPARE(window->pos(), cursor + QPoint(10, 10));
        env_.config->set_clipboard_open_position("cursor");
    }

    // Opened over text being typed in a capture, the window keeps it in view: below it, or above it
    // where there is no room below. The area holds for that one opening.
    void theWindowKeepsTheTextBeingTypedInView() {
        const QRect available = QGuiApplication::primaryScreen()->availableGeometry();
        const QPoint cursor = available.topLeft() + QPoint(20, 20);
        QCursor::setPos(cursor);
        env_.config->set_clipboard_open_position("cursor");
        auto *window = open_window();
        window->resize(300, 200);
        const auto reopen = [this](const QRect &area) {
            window_->hide();
            window_->set_area_to_keep_clear(area);
            window_->show();
            QApplication::processEvents();
        };
        // The text starts at the mouse and runs right, where the window would open.
        const QRect text(cursor + QPoint(0, -5), QSize(200, 40));
        reopen(text);
        QVERIFY(!window->geometry().intersects(text));
        QCOMPARE(window->pos(), QPoint(cursor.x() + 10, text.bottom() + 10));
        // Tall text near the bottom: the window, flipped above the mouse, would still cover it.
        const QRect tall(available.left() + 20, available.bottom() - 250, 200, 231);
        QVERIFY2(tall.top() - 10 - window->height() >= available.top(), "screen too small for the case");
        QCursor::setPos(QPoint(tall.left(), available.bottom() - 100));
        reopen(tall);
        QVERIFY(!window->geometry().intersects(tall));
        QCOMPARE(window->y(), tall.top() - 10 - window->height());
        // The next opening without an area is at the mouse again.
        QCursor::setPos(cursor);
        reopen(QRect());
        QCOMPARE(window->pos(), cursor + QPoint(10, 10));
    }

    void displayLinesFromTheGearPanelUpdateRowsAndSurviveReopening() {
        const auto ids = add_texts({"one\ntwo\nthree\nfour"});
        auto *window = open_window();
        const auto height = [&] { return window_->list_widget->visualItemRect(window_->list_widget->item(row_of(ids[0]))).height(); };
        const int single_height = height();
        const auto font = env_.config->get_clipboard_font_size();
        const auto image = env_.config->get_clipboard_image_size();
        open_gear_panel()->lines_group->button(2)->click();
        QCOMPARE(env_.config->get_clipboard_display_lines(), 3);
        QTRY_VERIFY(height() > single_height);
        const int multiline_height = height();
        QCOMPARE(env_.config->get_clipboard_font_size(), font);
        QCOMPARE(env_.config->get_clipboard_image_size(), image);
        window->close();
        window_.reset();
        open_window();
        QCOMPARE(height(), multiline_height);
        open_gear_panel()->lines_group->button(0)->click();
        QTRY_COMPARE(height(), single_height);
    }

    void multilineRowsFollowTheAvailableWidthAndSelectionMarks() {
        const auto ids = add_texts({QString("word ").repeated(20)});
        env_.config->set_clipboard_display_lines(5);
        auto *window = open_window();
        window->resize(1100, 600);
        QApplication::processEvents();
        const auto height = [&] { return window->list_widget->visualItemRect(window->list_widget->item(row_of(ids[0]))).height(); };
        const int wide = height();
        window->resize(400, 600);
        QTRY_VERIFY(height() > wide);
        window->toggle_item_mark(ids[0]);
        QVERIFY(window->selection_manager->has_marks());
        QVERIFY(height() > wide);
        QVERIFY(!window->grab().isNull());
    }

    void hoveringShowsThePreview() {
        const auto ids = add_texts({QString("long text ").repeated(40)});
        auto *window = open_window();
        QTest::mouseMove(window->list_widget->viewport(), row_center(ids[0]));
        QTRY_VERIFY(PreviewPopup::instance()->isVisible());
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(window->list_widget->viewport(), &leave);
        QTRY_VERIFY(!PreviewPopup::instance()->isVisible());
    }

    void draggingARowOutLeavesTheCursorOnItAndTheListInPlace() {
        QStringList texts;
        for (int i = 0; i < 30; ++i) texts << QString("entry %1").arg(i);
        const auto ids = add_texts(texts);
        auto *window = open_window();
        auto *list = window->list_widget;
        QSignalSpy pasted(window, &ClipboardWindow::item_pasted);
        QScrollBar *bar = list->verticalScrollBar();
        QTRY_VERIFY(bar->maximum() > 0);
        bar->setValue(bar->maximum() / 2);
        const int scroll = bar->value();
        QVERIFY(scroll > 0);
        QListWidgetItem *row = list->itemAt(list->viewport()->rect().center());
        QVERIFY(row && list->row(row) > 0);
        const QPoint press = list->visualItemRect(row).center();
        const QPoint moved = press + QPoint(QApplication::startDragDistance() * 2, 0);
        QTest::mousePress(list->viewport(), Qt::LeftButton, Qt::NoModifier, press);
        QMouseEvent move(QEvent::MouseMove, QPointF(moved), QPointF(list->viewport()->mapToGlobal(moved)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(list->viewport(), &move);
        QTest::mouseRelease(list->viewport(), Qt::LeftButton, Qt::NoModifier, moved);
        QCOMPARE(bar->value(), scroll);
        QCOMPARE(window->selection_manager->cursor_row(), list->row(row));
        QCOMPARE(window->item_delegate->cursor_id(), std::optional<qint64>(row->data(Qt::UserRole).toLongLong()));
        QCOMPARE(pasted.count(), 0);
        Q_UNUSED(ids);
    }

    void theMouseAndTheKeysMoveOneCursor() {
        // Newest first: the rows are d, c, b, a.
        const auto ids = add_texts({"a", "b", "c", "d"});
        auto *window = open_window();
        auto *list = window->list_widget;
        auto *viewport = list->viewport();
        const auto move_mouse = [&](const QPoint &pos) {
            QMouseEvent event(QEvent::MouseMove, QPointF(pos), QPointF(viewport->mapToGlobal(pos)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &event);
        };
        const auto cursor = [&] { return window->item_delegate->cursor_id(); };
        // A fresh window has no cursor until the mouse moves or a key is pressed.
        QVERIFY(!cursor());
        move_mouse(row_center(ids[2]));
        QCOMPARE(cursor(), std::optional<qint64>(ids[2]));
        // The keys carry on from where the mouse is.
        QTest::keyClick(list, Qt::Key_Down);
        QCOMPARE(cursor(), std::optional<qint64>(ids[1]));
        // The same mouse position again (the list scrolled under a still mouse) does not take the cursor back.
        move_mouse(row_center(ids[2]));
        QCOMPARE(cursor(), std::optional<qint64>(ids[1]));
        // Leaving the list or moving into blank space keeps the cursor.
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(viewport, &leave);
        QCOMPARE(cursor(), std::optional<qint64>(ids[1]));
        const QPoint blank(row_center(ids[0]).x(), viewport->height() - 5);
        QVERIFY(!list->itemAt(blank));
        move_mouse(blank);
        QCOMPARE(cursor(), std::optional<qint64>(ids[1]));
        // Real movement onto a row takes it.
        move_mouse(row_center(ids[3]));
        QCOMPARE(cursor(), std::optional<qint64>(ids[3]));
        // Enter uses the row under the cursor.
        QVERIFY(key(Qt::Key_Return));
        QTRY_COMPARE(env_.pastes.size(), 1);
    }

    void theWheelPointsAtTheRowItBringsUnderAStillMouse() {
        QStringList texts;
        for (int i = 0; i < 30; ++i) texts << QString("entry %1").arg(i);
        add_texts(texts);
        auto *window = open_window();
        auto *list = window->list_widget;
        auto *viewport = list->viewport();
        auto *bar = list->verticalScrollBar();
        auto *preview = PreviewPopup::instance();
        QTRY_VERIFY(bar->maximum() > 0);
        const QPoint pos = viewport->rect().center();
        const auto wheel = [&](int delta) {
            QWheelEvent event(QPointF(pos), QPointF(viewport->mapToGlobal(pos)), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(viewport, &event);
            QCoreApplication::processEvents();
        };
        const auto row_under_mouse = [&] { return list->itemAt(pos); };
        const auto cursor = [&] { return window->item_delegate->cursor_id(); };
        QMouseEvent move(QEvent::MouseMove, QPointF(pos), QPointF(viewport->mapToGlobal(pos)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
        QListWidgetItem *first = row_under_mouse();
        QCOMPARE(cursor(), std::optional<qint64>(first->data(Qt::UserRole).toLongLong()));
        QTRY_VERIFY(preview->isVisible());

        // At the top a wheel up scrolls nothing, so the cursor the keys moved stays.
        QTest::keyClick(list, Qt::Key_Down);
        const auto by_keys = cursor();
        QVERIFY(by_keys != std::optional<qint64>(first->data(Qt::UserRole).toLongLong()));
        wheel(120);
        QCOMPARE(bar->value(), 0);
        QCOMPARE(cursor(), by_keys);

        // A wheel that scrolls: the row now under the mouse takes the cursor and the preview.
        wheel(-120);
        QVERIFY(bar->value() > 0);
        QListWidgetItem *scrolled = row_under_mouse();
        QVERIFY(scrolled && scrolled != first);
        QCOMPARE(cursor(), std::optional<qint64>(scrolled->data(Qt::UserRole).toLongLong()));
        QTRY_COMPARE(preview->content_widget->toPlainText(), scrolled->data(ROLE_ITEM_DATA).value<ClipboardItem>().content);
        QVERIFY(preview->isVisible());
    }

    void unmarkingARowLeavesOnlyTheCursorOnIt() {
        const auto ids = add_texts({"a", "b", "c"});
        auto *window = open_window();
        auto *viewport = window->list_widget->viewport();
        click(ids[2], Qt::LeftButton, Qt::ControlModifier);
        click(ids[0], Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(window->selection_manager->marked_ids(true), (QList<qint64>{ids[2], ids[0]}));
        click(ids[0], Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(window->selection_manager->marked_ids(), QList<qint64>{ids[2]});
        // The unmarked row keeps the cursor, which is drawn unlike a mark.
        QCOMPARE(window->item_delegate->cursor_id(), std::optional<qint64>(ids[0]));
        const QImage image = viewport->grab().toImage();
        const qreal ratio = image.devicePixelRatio();
        const auto in_circle = [&](qint64 item_id) {
            const QRectF circle = window->item_delegate->mark_circle_rect(window->list_widget->visualItemRect(window->list_widget->item(row_of(item_id))));
            return image.pixelColor(QPointF(circle.center().x(), circle.top() + circle.height() * 0.2).toPoint() * ratio);
        };
        const QColor accent(window->current_theme.colors.border_selected);
        QCOMPARE(in_circle(ids[2]), accent);
        QVERIFY(in_circle(ids[0]) != accent);
    }

    void movingIntoBlankSpaceClearsTheHoverPreview_data() {
        QTest::addColumn<bool>("selected");
        QTest::addColumn<bool>("pending");
        QTest::newRow("visible") << false << false;
        QTest::newRow("visible-with-selection") << true << false;
        QTest::newRow("pending") << false << true;
        QTest::newRow("pending-with-selection") << true << true;
    }

    void movingIntoBlankSpaceClearsTheHoverPreview() {
        QFETCH(bool, selected);
        QFETCH(bool, pending);
        const auto ids = add_texts({"first", "second"});
        auto *window = open_window();
        auto *list = window->list_widget;
        auto *preview = PreviewPopup::instance();
        if (selected) window->selection_manager->move_cursor_to(ids[0]);
        preview->hide_preview();
        const QPoint row_pos = row_center(ids[1]);
        const QPoint blank_pos(row_pos.x(), list->viewport()->height() - 10);
        QVERIFY(!list->itemAt(blank_pos));
        const auto move_mouse = [list](const QPoint &pos) {
            QMouseEvent event(QEvent::MouseMove, QPointF(pos), QPointF(list->viewport()->mapToGlobal(pos)),
                              Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(list->viewport(), &event);
        };
        move_mouse(row_pos);
        if (pending) QVERIFY(!preview->isVisible());
        else QTRY_VERIFY(preview->isVisible());
        QCOMPARE(window->item_delegate->cursor_id(), std::optional<qint64>(ids[1]));

        move_mouse(blank_pos);
        QVERIFY(!preview->isVisible());
        QCOMPARE(window->item_delegate->cursor_id(), std::optional<qint64>(ids[1]));
        QTest::qWait(30);
        QVERIFY(!preview->isVisible());

        // Back onto the cursor row: the preview returns without the cursor moving.
        move_mouse(row_pos);
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(window->item_delegate->cursor_id(), std::optional<qint64>(ids[1]));
    }
    // The emoji toggle sits between the funnel and the gear and stays put when pressed.
    void theEmojiToggleSitsAfterTheFunnel() {
        auto *window = open_window();
        auto *bottom = window->bottom_bar->layout();
        QVERIFY(window->emoji_toggle_btn->isVisible());
        QCOMPARE(bottom->indexOf(window->time_filter_toggle_btn), bottom->indexOf(window->search_box) + 1);
        QCOMPARE(bottom->indexOf(window->emoji_toggle_btn), bottom->indexOf(window->time_filter_toggle_btn) + 1);
        QCOMPARE(bottom->indexOf(window->menu_btn), bottom->indexOf(window->emoji_toggle_btn) + 1);
        const QRect toggle = window->emoji_toggle_btn->geometry();
        const QRect search = window->search_box->geometry();
        window->emoji_toggle_btn->click();
        QApplication::processEvents();
        QVERIFY(window->time_filter_toggle_btn->isVisible());
        QCOMPARE(window->emoji_toggle_btn->geometry(), toggle);
        QCOMPARE(window->search_box->geometry(), search);
    }

    // A history search that has taken effect is gone when the list comes back from the emoji page.
    void theListComesBackFromTheEmojiPageUnsearched() {
        add_texts({"invoice", "receipt"});
        auto *window = open_window();
        QCOMPARE(window->list_widget->count(), 2);
        window->search_input->setText("invoice");
        QTRY_COMPARE(window->list_widget->count(), 1);
        window->emoji_toggle_btn->click();
        window->emoji_toggle_btn->click();
        QVERIFY(!window->emoji_page_active());
        QVERIFY(window->search_input->text().isEmpty());
        QTRY_COMPARE(window->list_widget->count(), 2);
    }

    // The toggle shows the emoji page in the list's place with its own search; pressed again, or the current group
    // clicked, it gives the list back with the funnel and the history search.
    void theEmojiToggleSwapsTheListForTheEmojiPage() {
        add_texts({"invoice"});
        auto *window = open_window();
        window->search_input->setText("invoice");
        window->emoji_toggle_btn->click();
        QVERIFY(window->emoji_page_active());
        QVERIFY(window->emoji_toggle_btn->isChecked());
        QVERIFY(window->emoji_page->isVisible());
        QVERIFY(!window->list_widget->isVisible());
        QVERIFY(window->search_input->text().isEmpty());
        QCOMPARE(window->search_input->placeholderText(), ClipboardWindow::tr_text("Search emoji"));
        // The group bar keeps showing the group the list belongs to.
        QVERIFY(window->group_bar->clipboard_btn->isChecked());

        window->search_input->setText("cat face");
        QCOMPARE(window->emoji_page->query(), QString("cat face"));
        QVERIFY(window->emoji_page->grid->sections().front().emojis.contains(QString::fromUtf8("🐱")));
        // Digits and letters search instead of pasting rows.
        QVERIFY(!key(Qt::Key_1));
        QVERIFY(env_.pastes.isEmpty());

        window->emoji_toggle_btn->click();
        QVERIFY(!window->emoji_page_active());
        QVERIFY(!window->emoji_toggle_btn->isChecked());
        QVERIFY(!window->emoji_page->isVisible());
        QVERIFY(window->list_widget->isVisible());
        QVERIFY(window->search_input->text().isEmpty());
        QCOMPARE(window->search_input->placeholderText(), ClipboardWindow::tr_text("Search"));
        QTRY_COMPARE(window->list_widget->count(), 1);

        window->emoji_toggle_btn->click();
        window->group_bar->clipboard_btn->click();
        QVERIFY(!window->emoji_page_active());
        QVERIFY(window->list_widget->isVisible());
        QVERIFY(!window->emoji_toggle_btn->isChecked());
    }

    // The search box's arrow keys belong to the emoji page while it shows: the hidden list keeps its cursor, marks
    // and focus, and are the list's again once it is back.
    void searchBoxArrowsLeaveTheHiddenListAloneOnTheEmojiPage() {
        add_texts({"first", "second"});
        auto *window = open_window();
        QTRY_COMPARE(window->list_widget->count(), 2);
        window->emoji_toggle_btn->click();
        QCOMPARE(window->emoji_page->grid->cursor(), std::nullopt);
        window->search_input->setFocus();
        QTest::keyClick(window->search_input, Qt::Key_Up);
        QTest::keyClick(window->search_input, Qt::Key_Up, Qt::ShiftModifier);
        QCOMPARE(window->selection_manager->cursor_id(), std::nullopt);
        QVERIFY(!window->selection_manager->has_marks());
        QVERIFY(!window->list_widget->hasFocus());
        QCOMPARE(window->emoji_page->grid->cursor(), std::nullopt);

        window->emoji_toggle_btn->click();
        QTest::keyClick(window->search_input, Qt::Key_Down);
        QVERIFY(window->selection_manager->cursor_id().has_value());
    }

    // A clicked emoji is pasted as plain text and goes first in Recently Used, which the
    // next window remembers; Enter pastes the keyboard cursor's. A reopened window shows the list.
    void clickingAnEmojiPastesItWithoutRecordingIt() {
        auto *window = open_window();
        window->emoji_toggle_btn->click();
        auto *grid = window->emoji_page->grid;
        // The scroll bar showing up narrows the grid once more; the cells move with it.
        QTRY_VERIFY(window->emoji_page->scroll->verticalScrollBar()->isVisible());
        QApplication::processEvents();
        QVERIFY(grid->count() > 3);
        const QString emoji = grid->emoji_at(2);
        QTest::mouseClick(grid, Qt::LeftButton, Qt::NoModifier, grid->cell_rect(2).center());
        QTRY_COMPARE(env_.pastes.size(), 1);
        QTRY_COMPARE(system_clipboard_text(), emoji);
        QCOMPARE(env_.config->get_clipboard_emoji_recent(), QStringList{emoji});
        QCOMPARE(grid->sections().front().key, QString("recent"));

        window->emoji_page->handle_key(Qt::Key_Down);
        window->emoji_page->handle_key(Qt::Key_Down);
        const QString chosen = grid->emoji_at(*grid->cursor());
        QVERIFY(key(Qt::Key_Return));
        QTRY_COMPARE(env_.pastes.size(), 2);
        QTRY_COMPARE(system_clipboard_text(), chosen);
        QCOMPARE(env_.config->get_clipboard_emoji_recent().front(), chosen);

        window->hide();
        window->show();
        QVERIFY(!window->emoji_page_active());
        QVERIFY(window->list_widget->isVisible());
        cleanup();
        window = open_window();
        window->emoji_toggle_btn->click();
        QCOMPARE(window->emoji_page->recents(), env_.config->get_clipboard_emoji_recent());
    }

    // Left and right switch groups from the emoji page, back to the list, until Down enters its grid; Esc leaves
    // the grid, then the emoji page, then closes.
    void leftAndRightLeaveTheEmojiPageUntilItsGridIsEntered() {
        const auto work = manager().create_group("Work");
        QVERIFY(work);
        auto *window = open_window();
        QTRY_COMPARE(window->group_bar->group_buttons.size(), 1);
        window->emoji_toggle_btn->click();
        auto *grid = window->emoji_page->grid;
        auto press = [](QWidget *target, int key) {
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
            QApplication::sendEvent(target, &event);
        };
        press(grid, Qt::Key_Right);
        QVERIFY(!window->emoji_page_active());
        QVERIFY(window->list_widget->isVisible());
        QCOMPARE(window->controller->current_group_id, work);

        window->emoji_toggle_btn->click();
        QCOMPARE(grid->cursor(), std::nullopt);
        press(grid, Qt::Key_Down);
        QCOMPARE(grid->cursor(), std::optional<int>(0));
        press(grid, Qt::Key_Right);
        QCOMPARE(grid->cursor(), std::optional<int>(1));
        QVERIFY(window->emoji_page_active());
        QCOMPARE(window->controller->current_group_id, work);
        QVERIFY(key(Qt::Key_Escape));
        QCOMPARE(grid->cursor(), std::nullopt);
        QVERIFY(window->emoji_page_active());
        QVERIFY(key(Qt::Key_Escape));
        QVERIFY(!window->emoji_page_active());
        QVERIFY(window->isVisible());
        QVERIFY(window->list_widget->isVisible());
    }

    // The drawn emoji stay while the window comes and goes and are dropped once it has stayed hidden.
    void theDrawnEmojiAreDroppedAfterTheWindowStaysHidden() {
        auto *window = open_window();
        window->emoji_toggle_btn->click();
        QTRY_VERIFY(window->emoji_page->images->count() > 0);
        QVERIFY(window->emoji_page->images->wait_until_idle(60000));
        QTimer *timer = window->emoji_release_timer();
        QVERIFY(timer);
        QCOMPARE(timer->interval(), 30 * 60 * 1000);
        timer->setInterval(20);
        window->hide();
        QTRY_COMPARE(window->emoji_page->images->count(), 0);
        window->show();
        QVERIFY(!timer->isActive());
    }

    // With the emoji page on, the strip and Recently Used are drawn ahead while the history shows.
    void theEmojiStripIsDrawnAheadWhileTheHistoryShows() {
        env_.config->set_clipboard_emoji_recent({QString::fromUtf8("🦄")});
        auto *window = open_window();
        QTRY_VERIFY(window->emoji_page);
        QVERIFY(!window->emoji_page->isVisible());
        QVERIFY(window->list_widget->isVisible());
        QTRY_VERIFY(!window->emoji_page->images->image(QString::fromUtf8("🦄")).isNull());
    }

    // On the emoji page the funnel opens and closes the category strip; the list's filter bar keeps its own state
    // and filters behind it, and the strip's state is remembered for next time.
    void theFunnelKeepsABarForEachPage() {
        auto *window = open_window();
        window->time_filter_toggle_btn->click();
        QVERIFY(window->filter_bar->isVisible());

        window->emoji_toggle_btn->click();
        QVERIFY(!window->filter_bar->isVisible());
        QVERIFY(window->emoji_page->strip->isVisible());
        QVERIFY(window->time_filter_toggle_btn->isChecked());
        QCOMPARE(window->time_filter_toggle_btn->toolTip(), ClipboardWindow::tr_text("Hide categories"));
        window->time_filter_toggle_btn->click();
        QVERIFY(!window->emoji_page->strip->isVisible());
        QVERIFY(!window->time_filter_toggle_btn->isChecked());
        QVERIFY(!env_.config->get_clipboard_emoji_strip_open());

        window->emoji_toggle_btn->click();
        QVERIFY(window->filter_bar->isVisible());
        QVERIFY(window->time_filter_toggle_btn->isChecked());
        QCOMPARE(window->time_filter_toggle_btn->toolTip(), ClipboardWindow::tr_text("Close filters"));
        window->time_filter_toggle_btn->click();
        QVERIFY(!window->filter_bar->isVisible());

        window->emoji_toggle_btn->click();
        QVERIFY(!window->emoji_page->strip->isVisible());
        QVERIFY(!window->time_filter_toggle_btn->isChecked());
        cleanup();
        window = open_window();
        window->emoji_toggle_btn->click();
        QVERIFY(!window->emoji_page->strip->isVisible());
    }

};

QTEST_MAIN(ClipboardWindowTests)
#include "test_clipboard_window.moc"
