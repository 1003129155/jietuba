#pragma once
#include "clipboard/controllers/clipboard_controller.h"
#include "clipboard/controllers/selection_manager.h"
#include "clipboard/ui/mixins/frameless_mixin.h"
#include "clipboard/ui/theme/themes.h"
#include "clipboard/ui/widgets/quick_edit_popup.h"
#include "core/i18n.h"
#include "core/shortcut_manager.h"
#include <QAction>
#include <QDateEdit>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <memory>
#include <optional>

namespace jietuba {
class InputHub;
class LineEdit;
class ToolSettingsManager;
}

namespace jietuba::clipboard {
class ClipboardItemDelegate;
class ClipboardMouseController;
class EmojiPage;
class SelectionBar;
class ClipboardWindow;
class GroupBar;
class ManageDialog;
class SettingPanel;

inline const QString QUICK_EDIT_SHORTCUT = "inapp_clipboard_quick_edit";
inline const QString SEARCH_SHORTCUT = "inapp_clipboard_search";

// Keys of the clipboard window, its popups and dialogs.
class ClipboardShortcutHandler : public ShortcutHandler {
public:
    explicit ClipboardShortcutHandler(ClipboardWindow *window);
    // Re-reads the configurable keys; called each time the window shows.
    void reload_bindings();
    bool owns_window(const QWidget *window) const override;
    bool is_active() override;
    bool handle_key(QInputEvent *event) override;
    QString handler_name() const override { return "ClipboardWindow"; }
    QString pick_keys;

private:
    QPointer<ClipboardWindow> window_;
    QHash<QString, KeyBinding> bindings_;
};

// The direct pick character of a key: "1"-"9" or "a"-"z"; empty for other keys.
QString pick_char(int key);

// The clipboard history window: the list, search and filters, the group bar and the gear panel.
class ClipboardWindow : public QWidget {
    Q_OBJECT
public:
    static QString tr_text(const char *text) { return i18n_tr(text, "ClipboardWindow"); }
    explicit ClipboardWindow(QWidget *parent = nullptr);
    ~ClipboardWindow() override;
    // Window geometry goes to this INI file instead of the registry; empty restores.
    static void set_geometry_file_for_test(const QString &ini_path);

    ClipboardManager &manager;
    ClipboardController *controller;
    ToolSettingsManager *config = nullptr;
    Theme current_theme;
    int window_opacity = 0;
    int font_size = 0;
    QString group_bar_position;

    QFrame *container = nullptr;
    QHBoxLayout *content_layout = nullptr;
    QWidget *left_widget = nullptr;
    QVBoxLayout *left_layout = nullptr;
    // The list and the emoji page; the current page is which one is in view.
    QStackedWidget *page_stack = nullptr;
    QListWidget *list_widget = nullptr;
    ClipboardItemDelegate *item_delegate = nullptr;
    SelectionManager *selection_manager = nullptr;
    ClipboardMouseController *mouse_controller = nullptr;
    QWidget *time_filter_bar = nullptr;
    QDateEdit *start_date_edit = nullptr;
    QLabel *time_filter_separator = nullptr;
    QDateEdit *end_date_edit = nullptr;
    QToolButton *apply_time_filter_btn = nullptr;
    QStringList type_filter_labels;
    int type_filter_index = 0;
    QToolButton *type_filter_btn = nullptr;
    QMenu *type_filter_menu = nullptr;
    QList<QAction *> type_filter_actions;
    QToolButton *clear_time_filter_btn = nullptr;
    QWidget *bottom_bar = nullptr;
    // The funnel: checked while the time and type filters are open.
    QToolButton *time_filter_toggle_btn = nullptr;
    QFrame *search_box = nullptr;
    QLabel *search_icon = nullptr;
    LineEdit *search_input = nullptr;
    QPushButton *clear_search_btn = nullptr;
    SelectionBar *selection_bar = nullptr;
    QPushButton *menu_btn = nullptr;
    QToolButton *emoji_toggle_btn = nullptr;
    // The panel the gear opens; null while closed.
    SettingPanel *settings_panel() const;
    GroupBar *group_bar = nullptr;
    QuickEditPopup *quick_edit_popup = nullptr;
    // Built the first time it is shown.
    EmojiPage *emoji_page = nullptr;
    bool emoji_page_active() const;
    // Drops the emoji page's drawn emoji once the window has been hidden this long.
    QTimer *emoji_release_timer() const { return emoji_release_timer_; }
    // In place of the list, while the emoji toggle beside the search box is on.
    void show_emoji_page();
    // Back to the list of the current group.
    void leave_emoji_page();

    // Re-reads the settings the window keeps (after the settings window is accepted).
    void load_settings();
    // Shows what the settings window just saved; keys are its saved controls (SettingsDialog::saved_keys).
    void apply_saved_settings(const QSet<QString> &keys);
    // Reloads unless the window is hidden (the manage window and storage moves call this).
    void request_data_refresh(const QString &reason = {});
    void on_manage_data_changed();
    // Follows the toolbar and panel scale.
    void apply_scale();
    // The manage window's signals to this window's refreshes (unique connections).
    void connect_manage_dialog(ManageDialog *dialog);
    // The watcher's new item, queued from its thread.
    void notify_new_content(const std::optional<ClipboardItem> &item = std::nullopt);
    std::optional<ClipboardItem> get_item_data(qint64 item_id) const;

    // Actions behind keys, mouse gestures and menus.
    void on_paste_item(qint64 item_id);
    void paste_selected(bool plain_text = false);
    void create_pin_window(qint64 item_id);
    // The images among these rows, in the order a multi-paste uses, go into the collage window.
    void add_items_to_collage(const QList<qint64> &item_ids);
    void quick_edit_item(qint64 item_id);
    void show_item_context_menu(qint64 item_id, const QPoint &pos);
    // Drags the row, or every marked row when it is marked, out of the window; copy only.
    virtual void start_item_drag(qint64 item_id);
    bool is_dragging() const { return dragging_; }
    // Every marked row into a folder the user picks: text as .txt, images as their PNG, files and folders copied.
    void save_marked_to_folder();
    // One row: an image or text to a file named in the save dialog, a file row's files into a folder.
    void save_item_as(qint64 item_id);
    void toggle_item_mark(qint64 item_id);
    void mark_items_to(qint64 item_id);
    // The quick edit key: text opens quick edit, other items in a group open the group editor.
    bool edit_selected();
    // The search key: into the search box, or from it back to the list with the search kept.
    void toggle_search();
    // This window or one it parents: a menu, a confirmation, quick edit.
    bool owns_window(const QWidget *window) const;
    // A screen area the window must not cover when it next shows, such as the text being typed in a
    // capture; empty for none.
    void set_area_to_keep_clear(const QRect &area) { area_to_keep_clear_ = area; }
    static constexpr const char *CLICK_WATCHER = "clipboard_window";
    // Without the focus (clipboard_no_activate): the claimed keys, and the clicks and switches that leave the window.
    static constexpr const char *KEY_WATCHER = "clipboard_window_keys";
    static constexpr const char *NO_ACTIVATE_WATCHER = "clipboard_window_no_activate";
    // The hub watching for clicks outside; the shared one when not set.
    void set_input_hub(InputHub *hub) { hub_ = hub; }
    // This showing leaves the focus with the program in front; set by showEvent, cleared once the window is activated.
    bool shows_without_focus() const { return no_activate_; }
    // Whether the window takes the keys it uses from the program in front.
    bool claims_keys() const { return keys_claimed_; }

signals:
    void item_pasted(qint64 item_id);
    void closed();
    // The menu's More Settings: the clipboard page of the settings window.
    void settings_requested();
    void new_item_received(const std::optional<jietuba::clipboard::ClipboardItem> &item);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *obj, QEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    bool nativeEvent(const QByteArray &event_type, void *message, qintptr *result) override;

private:
    void on_data_loaded(const QList<ClipboardItem> &items, bool is_first_page);
    void on_item_inserted(const ClipboardItem &item, int row);
    void on_item_moved_to_top(qint64 item_id, int row);
    void on_item_removed(int row);
    void on_item_row_moved(int from_row, int to_row);
    void on_item_updated(int row, const ClipboardItem &item);
    void on_reload_required();
    void apply_scale_metrics();
    void on_theme_changed(const Theme &theme);
    void on_language_changed();
    void apply_theme();
    QLocale current_date_locale() const;
    void apply_date_filter_locale();
    void retranslate_ui();
    void apply_opacity();
    void load_window_geometry();
    void save_window_geometry();
    void setup_ui();
    QString menu_style() const;
    void show_main_menu();
    void toggle_time_filter_bar(bool checked);
    void apply_time_range_filter();
    void close_time_filter_bar();
    void clear_time_and_type_filters();
    void set_window_opacity_percent(int percent);
    void set_font_size(int size);
    void set_image_size(const QString &size);
    void set_preview_size(const QString &size);
    void set_display_lines(int lines);
    void set_show_metadata(bool show);
    void on_font_size_changed(int size);
    void on_opacity_changed(int percent);
    void refresh_list();
    void on_load_completed();
    void check_and_load_more_if_needed();
    void append_items(const QList<ClipboardItem> &items);
    void on_scroll(int value);
    void on_search_changed();
    // The mouse over the list: real movement and wheel scrolling move the cursor and preview the row; nothing else does.
    void on_pointer_moved(const QPoint &viewport_pos, const QPoint &global_pos);
    void point_at(const QPoint &viewport_pos, const QPoint &global_pos);
    void update_search_background(const QString &text);
    void apply_search_box_style(bool has_text = false);
    void apply_search_icon();
    void apply_clear_search_btn_style();
    void apply_menu_btn_style();
    void on_marks_changed();
    void apply_time_filter_styles();
    void clear_search();
    void update_type_filter_button(int index);
    void refresh_type_filter_button();
    void show_type_filter_menu();
    void set_type_filter(int index);
    void on_group_switched(std::optional<qint64> group_id);
    void ensure_emoji_page();
    void set_emoji_strip_open(bool open);
    // Everything that follows the page in view: the search box's hint and keys, the funnel's check, tooltip and
    // icon (time filters or emoji categories), the time filter bar and the emoji button.
    void sync_page_controls();
    // By value: Recently Used rebuilds the grid whose cell the emoji came from.
    void paste_emoji(QString emoji);
    void on_add_group_clicked();
    void on_add_item_clicked();
    void on_clear_clicked();
    void set_group_bar_position(const QString &position);
    bool is_paste_picker_surface(Hwnd hwnd) const;
    ClipboardController::CloseCallback paste_close_callback();
    bool in_file_group();
    bool is_launch_item(qint64 item_id) const;
    void open_launch_item(qint64 item_id);
    void open_link(qint64 item_id);
    void paste_plain_text(qint64 item_id);
    // False when the folder picker was cancelled.
    bool save_items_to_folder(const QList<ClipboardItem> &items);
    QString last_save_folder() const;
    void paste_marked(const QList<qint64> &item_ids, bool plain_text = false, const QString &layout = "vertical", bool explicit_paste = false);
    void show_context_menu(const QPoint &pos);
    void show_marked_context_menu(const QList<qint64> &item_ids, const QPoint &pos);
    void move_marked_to_group(const QList<qint64> &item_ids, std::optional<qint64> group_id);
    void delete_marked(const QList<qint64> &item_ids);
    QMap<QString, std::function<void()>> item_context_menu_handlers(qint64 item_id);
    std::function<void()> resolve_item_context_menu_handler(qint64 item_id, const QString &action_key);
    void special_paste(qint64 item_id, const QString &action_key);
    void file_special_paste(qint64 item_id, const QString &action_key);
    void edit_item(qint64 item_id);
    QPoint row_global_pos(qint64 item_id) const;
    void on_quick_edit_finished(const QuickEditResult &result);
    bool save_quick_edit(qint64 item_id, const QString &text);
    void paste_quick_edit(qint64 item_id, const QString &text);
    void delete_item(qint64 item_id);
    void open_file_item(qint64 item_id);
    void paste_item_to_clipboard(qint64 item_id);
    void open_file_location(qint64 item_id);
    void reveal_window();
    void position_on_show();
    void position_at_cursor();
    bool restore_previous_position();
    // Moves the window above or below area_to_keep_clear_ when it covers it.
    void keep_area_clear();
    void check_and_hide();
    // After a paste that keeps the window open the target window has the focus, so leaving it is no
    // longer a click elsewhere; a global mouse press outside decides instead.
    void watch_outside_clicks(bool on);
    void on_global_press(const QPoint &global);
    // Whether a press at global lands on this window or one it owns.
    bool press_is_inside(const QPoint &global) const;
    // Showing without the focus: begun on show when the setting allows, ended on hide or activation.
    void begin_no_activate();
    void end_no_activate();
    void claim_keys(bool on);
    void on_claimed_key(int vk, bool pressed, const QStringList &modifiers, bool repeat);
    void on_no_activate_press(const QPoint &global);
    void on_no_activate_foreground(quintptr hwnd);
    // A click elsewhere or a switch to another window: what losing the focus does with it.
    void leave_without_focus();
    // A text field needs the real focus and the input method.
    void follow_focus_widget();
    // claim_lost: the hook failed, so the window takes the focus even if Windows refuses to bring it forward.
    void take_focus(bool claim_lost = false);
    QRect area_to_keep_clear_;
    // The row as it looks, at most 240 wide, with the number of dragged rows when there are several.
    QPixmap drag_pixmap(qint64 item_id, int count, QPoint *hot_spot) const;
    bool is_draggable_area(QObject *widget) const;
    bool is_date_filter_widget(QObject *obj) const;
    void apply_list_item_data(QListWidgetItem *list_item, const ClipboardItem &item) const;

    bool is_loading_ = false;
    bool time_filter_open_ = false;
    QTimer *emoji_release_timer_ = nullptr;
    // Refresh requests from the manage window while hidden are skipped; the next show reloads the list.
    bool ignore_manage_refresh_when_hidden_ = true;
    int auto_fill_max_pages_ = 3;
    int auto_fill_remaining_ = 3;
    bool dragging_ = false;
    InputHub *hub_ = nullptr;
    QMetaObject::Connection press_connection_;
    bool watching_clicks_ = false;
    // The system's watch on presses in other programs on macOS, removed with it.
    std::shared_ptr<void> outside_press_;
    bool no_activate_ = false;
    bool keys_claimed_ = false;
    QPointer<InputHub> no_activate_hub_;
    // The window in front when the keys were claimed and the paste target then; switching to either is not leaving.
    quintptr focus_host_ = 0;
    quintptr focus_target_ = 0;
    QList<QMetaObject::Connection> no_activate_connections_;
    std::unique_ptr<QObject> press_follower_;
    // Where the mouse last was, to tell real movement from the list scrolling under a still mouse.
    std::optional<QPoint> pointer_pos_;
    // The row the mouse is over; -1 over blank space or outside the list.
    int pointer_row_ = -1;
    FramelessMixin frameless_;
    std::unique_ptr<QSettings> qsettings_;
    std::optional<int> saved_x_, saved_y_;
    int saved_width_ = 450, saved_height_ = 600;
    QHBoxLayout *time_filter_layout_ = nullptr;
    QHBoxLayout *bottom_layout_ = nullptr;
    QPointer<SettingPanel> settings_panel_;
    QTimer *search_timer_ = nullptr;
    std::unique_ptr<ClipboardShortcutHandler> shortcut_handler_;
};

// Single and double clicks on clipboard rows, dispatched exclusively by the mouse settings.
class ClipboardMouseController : public QObject {
    Q_OBJECT
public:
    explicit ClipboardMouseController(ClipboardWindow *window);
    void cancel();

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;

private:
    struct Pressed {
        qint64 item_id;
        Qt::MouseButton button;
        Qt::KeyboardModifiers modifiers;
        QPoint global_pos;
    };
    struct Pending {
        QString action;
        qint64 item_id;
        QPoint position;
        Qt::MouseButton button;
        Qt::KeyboardModifiers modifiers;
    };
    bool available(const QString &action, qint64 item_id) const;
    QString match(QInputEvent *event, const QString &gesture, qint64 item_id) const;
    // Ctrl+left / Shift+left without a bound action mark items.
    std::function<void(qint64)> marking(QMouseEvent *event, const QString &gesture, qint64 item_id) const;
    void run(const QString &action, qint64 item_id, const QPoint &position);
    void finish_click();
    // A click while anything is marked: the left button adds the row (Shift a range, Ctrl toggles), the right removes it.
    void select_by_click(Qt::MouseButton button, Qt::KeyboardModifiers modifiers, qint64 item_id);

    ClipboardWindow *window_;
    QListWidget *list_widget_;
    QWidget *viewport_;
    std::optional<Pressed> pressed_;
    std::optional<Pending> pending_;
    QTimer timer_;
};
}

Q_DECLARE_METATYPE(std::optional<jietuba::clipboard::ClipboardItem>)
