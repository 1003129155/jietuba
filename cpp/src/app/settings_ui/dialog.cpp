#include "app/settings_ui/dialog.h"
#include "core/constants.h"
#include "core/file_names.h"
#include "clipboard/ui/theme/themes.h"
#include "app/auto_update.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/elevation.h"
#include "core/platform_utils.h"
#include "core/resource_manager.h"
#include "core/shortcut_manager.h"
#include "core/startup_task.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "ocr/ocr_manager.h"
#include "pin/pin_shortcut.h"
#include "settings/settings_transfer.h"
#include "settings/tool_settings.h"
#include "translation/registry.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/navigation.h"
#include "ui/fluent_lite/segmented.h"
#include "ui/fluent_lite/switch.h"
#include "ui/fluent_lite/titlebar.h"
#include "ui/hotkey_edit.h"
#include "ui/inapp_key_edit.h"
#include "ui/key_chip.h"
#include "app/settings_ui/components.h"
#include "app/settings_ui/mouse_binding_editor.h"
#include "app/settings_ui/page_outline.h"
#include "app/settings_ui/pages.h"
#include "app/settings_ui/search.h"
#include "app/settings_ui/tray_menu_editor.h"
#include "ui/toolbar_layout.h"
#include "ui/tray_layout.h"
#include <QCloseEvent>
#include <QComboBox>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMetaMethod>
#include <QPainter>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace jietuba {
namespace {
// By content stack index.
PageBuild (*const PAGE_BUILDERS[])(SettingsDialog *) = {
    create_hotkey_page,         // 0
    create_capture_page,        // 1
    create_clipboard_page,      // 2
    create_appearance_page,     // 3
    create_translation_page,    // 4
    create_log_page,            // 5
    create_misc_page,           // 6
    create_developer_page,      // 7
    create_about_page,          // 8
    nullptr,                    // 9, formerly Quick Actions, now a group on the screenshot page
    create_mouse_page,          // 10
    create_pin_page,            // 11
    create_screen_annotation_page,  // 12
    create_tray_page,               // 13
    create_saving_page,             // 14
};
constexpr int PAGE_COUNT = static_cast<int>(std::size(PAGE_BUILDERS));

// How long the pointer rests on a navigation row before its page is built: rows it only crosses are left alone.
constexpr int EXPECT_AFTER_MS = 40;
// How long building may hold up the window at a time, so that it goes on painting at 60 frames a second:
// for a page that was clicked, and for one that may be.
constexpr int AWAITED_SLICE_MS = 6, EXPECTED_SLICE_MS = 4;

// Queued with a priority below that of paint requests.
QEvent::Type BUILD_EVENT() {
    static const auto type = static_cast<QEvent::Type>(QEvent::registerEventType());
    return type;
}

// Value-change signals that schedule a save. Buttons opening a picker or editor may update
// state only after their child closes, without a value signal, so clicked counts too.
const QSet<QByteArray> TRACKED_SIGNALS = {"textChanged", "checkedChanged", "toggled", "currentIndexChanged", "valueChanged", "clicked"};

// The signals of a widget class to follow, one per name; cached per class.
const QList<QMetaMethod> &tracked_signals(const QMetaObject *meta) {
    static QHash<const QMetaObject *, QList<QMetaMethod>> cache;
    auto it = cache.find(meta);
    if (it == cache.end()) {
        QList<QMetaMethod> methods;
        QSet<QByteArray> seen;
        for (int i = 0; i < meta->methodCount(); ++i) {
            const auto method = meta->method(i);
            if (method.methodType() != QMetaMethod::Signal || !TRACKED_SIGNALS.contains(method.name()) || seen.contains(method.name())) continue;
            seen.insert(method.name());
            methods.append(method);
        }
        it = cache.insert(meta, methods);
    }
    return *it;
}

bool checked_of(QWidget *widget) {
    if (auto *card = qobject_cast<SwitchSettingCard *>(widget)) return card->isChecked();
    if (auto *button = qobject_cast<SwitchButton *>(widget)) return button->isChecked();
    if (auto *button = qobject_cast<QAbstractButton *>(widget)) return button->isChecked();
    return false;
}

void set_checked(QWidget *widget, bool checked) {
    if (auto *card = qobject_cast<SwitchSettingCard *>(widget)) card->setChecked(checked);
    else if (auto *button = qobject_cast<SwitchButton *>(widget)) button->setChecked(checked);
    else if (auto *check = qobject_cast<QAbstractButton *>(widget)) check->setChecked(checked);
}

QString text_of(QWidget *widget) {
    if (auto *edit = qobject_cast<HotkeyEdit *>(widget)) return edit->text();
    if (auto *edit = qobject_cast<QLineEdit *>(widget)) return edit->text();
    if (auto *label = qobject_cast<QLabel *>(widget)) return label->text();
    return {};
}

void set_text(QWidget *widget, const QString &text) {
    if (auto *edit = qobject_cast<HotkeyEdit *>(widget)) edit->setText(text);
    else if (auto *line_edit = qobject_cast<QLineEdit *>(widget)) line_edit->setText(text);
    else if (auto *label = qobject_cast<QLabel *>(widget)) label->setText(text);
}

// A combo's data, a mouse binding editor's binding, or a switch state.
QVariant behavior_value(QWidget *control) {
    if (auto *editor = qobject_cast<MouseBindingEditor *>(control)) return editor->currentData();
    if (auto *combo = qobject_cast<QComboBox *>(control)) return combo->currentData();
    return checked_of(control);
}

void select_data(QComboBox *combo, const QVariant &value) {
    if (!combo) return;
    if (const int index = combo->findData(value); index >= 0) combo->setCurrentIndex(index);
}

QString hotkey_text(SettingsDialog *dialog, const QString &attr) { return text_of(dialog->attr_widget(attr)).trimmed(); }

// Counts a stretch of programmatic control changes.
class BatchEdit {
public:
    explicit BatchEdit(int &depth) : depth_(depth) { ++depth_; }
    ~BatchEdit() { --depth_; }
private:
    int &depth_;
};

// Between the window edge and a card: window margin, navigation, the page margins and its scroll bar.
constexpr int OUTSIDE_CARDS = 301;
// The longest card titles are Japanese.
constexpr int LONGEST_CARD_TITLE = 260;

// The narrowest window in which every card keeps its title on one line and its controls inside.
int settings_minimum_width() { return dialog_scaled(OUTSIDE_CARDS + LONGEST_CARD_TITLE) + card_width_besides_title(); }

struct NavItem {
    QString route_key;
    IconSource icon;
    const char *text;
    int stack_index;
    NavigationItemPosition position;
};

std::vector<NavItem> nav_items() {
    return {
        {"shortcuts", ResourceManager::get_icon_path(QString::fromUtf8("热键.svg")), "Shortcuts", 0, NavigationItemPosition::TOP},
        {"mouse", ResourceManager::get_icon_path(QString::fromUtf8("鼠标线框.svg")), "Mouse Shortcuts", 10, NavigationItemPosition::TOP},
        {"capture", FluentIcon::Camera, "Screenshot", 1, NavigationItemPosition::TOP},
        {"pin", FluentIcon::Pin, "Pin", 11, NavigationItemPosition::TOP},
        {"screen_annotation", ResourceManager::get_icon_path(QString::fromUtf8("画笔.svg")), "Screen Annotation", 12, NavigationItemPosition::TOP},
        {"clipboard", FluentIcon::Paste, "Clipboard", 2, NavigationItemPosition::TOP},
        {"translation", FluentIcon::Language, "Translation", 4, NavigationItemPosition::TOP},
        {"saving", FluentIcon::Save, "Saving", 14, NavigationItemPosition::TOP},
        {"appearance", FluentIcon::Brush, "Interface", 3, NavigationItemPosition::TOP},
        {"tray", FluentIcon::DockBottom, ON_MAC ? "Menu Bar" : "Tray", 13, NavigationItemPosition::TOP},
        {"log", FluentIcon::History, "Log", 5, NavigationItemPosition::TOP},
        {"other", FluentIcon::Application, "Other", 6, NavigationItemPosition::TOP},
        {"about", FluentIcon::Info, "About", 8, NavigationItemPosition::BOTTOM},
    };
}
}

QString settings_tr(const char *text) { return i18n_tr(text, "SettingsDialog"); }

void save_inapp_shortcut_edits(ToolSettingsManager *config_manager, const std::vector<std::pair<QString, InAppKeyEdit *>> &edits) {
    for (const auto &[cfg_key, edit] : edits) {
        const QString value = edit->text().trimmed();
        if (value.endsWith("+")) continue;
        config_manager->set_inapp_shortcut(cfg_key, is_reserved_inapp_shortcut(value) ? QString() : value);
    }
}

QSize settings_window_size(int available_width, int available_height, double factor) {
    const int width = std::min(1150, std::max(1050, static_cast<int>(1050 + (available_width / factor - 1920) * 100 / 640)));
    const int height = std::min(900, static_cast<int>(750 + (available_height / factor - 1032) * 150 / 360));
    return {std::min(static_cast<int>(python_round(width * factor)), available_width),
            std::min(static_cast<int>(python_round(height * factor)), available_height)};
}

SettingsDialog::SettingsDialog(ToolSettingsManager *manager, const QString &hotkey, QWidget *parent)
    : FrostedFramelessDialog(parent), config_manager(manager), current_hotkey(hotkey) {
    // Edits save themselves; there is nothing to confirm.
    setEnterConfirms(false);
    setProperty(SHOWS_DOCK_ICON, true);
    // The custom title bar comes before setWindowTitle so it receives the change.
    setup_titlebar();
    setWindowTitle("jietuba");
    fit_to_screen();
    // The same font stack as cards and navigation, so text styles without a family match.
    QFont window_font;
    window_font.setFamilies(FONT_FAMILIES());
    window_font.setPointSize(dialog_scaled(11));
    setFont(window_font);
    setObjectName("SettingsDialog");
    // Edits are saved once they pause: a series of keystrokes or a batch of control changes is
    // written once, and a toggle still takes effect before the user can look for it.
    save_timer_ = new QTimer(this);
    save_timer_->setSingleShot(true);
    save_timer_->setInterval(300);
    connect(save_timer_, &QTimer::timeout, this, [this] { apply_settings(); });
    setup_ui();
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { on_ui_theme_changed(); });
}

SettingsDialog::~SettingsDialog() {
    // An open window hides after the members are gone, and what a field does on losing the focus reads them.
    if (auto *field = focusWidget()) field->clearFocus();
}

void SettingsDialog::fit_to_screen() {
    if (isVisible()) return;
    auto *screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return;
    const QRect available = screen->availableGeometry();
    fit_to_available(available.size());
    // An explicit move() sets WA_Moved, after which show() no longer centres the dialog, so it is moved
    // only when no part of it is on a screen. Overlap, not the corner: a never-moved dialog sits at
    // 0,0, which is outside the available area when the taskbar is at the top or left.
    for (auto *candidate : QGuiApplication::screens())
        if (candidate->availableGeometry().intersects(frameGeometry())) return;
    move(available.x() + python_floordiv(available.width() - width(), 2),
         available.y() + python_floordiv(available.height() - height(), 2));
}

void SettingsDialog::fit_to_available(const QSize &available) {
    // Decided before the minimum changes: raising it enlarges the window at once, which would then read as dragged.
    const bool user_sized = fitted_size_ && size() != *fitted_size_;
    // Set before resizing, which stops at the old minimum. It replaces the layout's own minimum width,
    // the title row's, which is narrower.
    setMinimumWidth(std::min(settings_minimum_width(), available.width()));
    const QSize target = user_sized ? size().boundedTo(available)
                                    : settings_window_size(available.width(), available.height(), get_dialog_scale().factor());
    if (target != size()) resize(target);
    if (!user_sized) fitted_size_ = size();
}

QWidget *SettingsDialog::behavior_control(const QString &key) const {
    for (const auto &[name, control] : behavior_controls)
        if (name == key) return control;
    return nullptr;
}

InAppKeyEdit *SettingsDialog::inapp_edit(const QString &key) const {
    for (const auto &[name, edit] : inapp_edits)
        if (name == key) return edit;
    return nullptr;
}

void SettingsDialog::setup_titlebar() {
    auto *title_bar = new FluentTitleBar(this);
    configure_dialog_control(*title_bar);
    setTitleBar(title_bar);
    title_bar->setFixedHeight(title_bar->buttonLayout->sizeHint().height());
    apply_titlebar_layout();
    // The logo and the name carry the developer options in their context menu.
    for (QLabel *label : {title_bar->iconLabel, title_bar->titleLabel}) {
        label->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(label, &QWidget::customContextMenuRequested, this, [this, label](const QPoint &pos) { show_logo_context_menu(label->mapTo(this, pos)); });
    }
    if (title_bar->maxBtn) title_bar->maxBtn->hide();
    title_bar->setDoubleClickEnabled(false);
    const QString icon_path = ResourceManager::get_resource_path(QString::fromUtf8("svg/托盘.svg"));
    if (QFileInfo::exists(icon_path)) setWindowIcon(QIcon(icon_path));
}

void SettingsDialog::apply_titlebar_layout() {
    auto *title_bar = qobject_cast<FluentTitleBar *>(titleBar());
    if (!title_bar) return;
    // The logo lines up with the navigation icons below it; the caption buttons keep the right edge.
    title_bar->hBoxLayout->setContentsMargins(dialog_scaled(14), 0, 0, 0);
    title_bar->titleLabel->setIndent(dialog_scaled(8));
}

// ── UI ──

void SettingsDialog::setup_ui() {
    // Wide enough for the longest navigation item (Russian "Рисование на экране") beside the list's scroll bar.
    const int sidebar_width = dialog_scaled(246);
    const int title_bar_height = titleBar() ? titleBar()->height() : dialog_scaled(32);

    auto *main_layout = new QHBoxLayout(this);
    // The content layer runs to the window's right and bottom edges.
    main_layout->setContentsMargins(dialog_scaled(10), title_bar_height + dialog_scaled(6), 0, 0);
    main_layout->setSpacing(0);

    // 1. Left panel.
    auto *left_panel = new QWidget;
    left_panel->setObjectName("SettingsLeftPanel");
    left_panel->setFixedWidth(sidebar_width);
    auto *left_v = new QVBoxLayout(left_panel);
    left_v->setContentsMargins(dialog_scaled(4), 0, dialog_scaled(4), dialog_scaled(8));
    left_v->setSpacing(dialog_scaled(6));

    search_box_ = new SettingsSearchBox(left_panel);
    search_box_->entries = [this] { return search_entries(); };
    search_box_->build_next_page = [this] { return build_next_page(); };
    search_box_->activated = [this](const SettingsSearchEntry &entry) { show_search_result(entry); };
    // Outside content_stack, so it opts in to dialog scaling itself.
    configure_dialog_controls(*search_box_);
    left_v->addWidget(search_box_);
    left_v->addSpacing(dialog_scaled(4));

    nav_list_ = create_navigation(left_panel);
    left_v->addWidget(nav_list_, 1);
    outline_ = new PageOutline(nav_list_, this);
    outline_->page_of = [this](const QString &route) -> QScrollArea * {
        for (const auto &item : nav_items()) {
            if (item.route_key != route) continue;
            ensure_page(item.stack_index);
            return qobject_cast<QScrollArea *>(content_stack->widget(item.stack_index));
        }
        return nullptr;
    };
    outline_->with_page = [this](const QString &route, std::function<void()> action) {
        for (const auto &item : nav_items())
            if (item.route_key == route) when_built(item.stack_index, false, std::move(action));
    };
    outline_->open_page = [this](const QString &route) {
        for (const auto &item : nav_items())
            if (item.route_key == route) on_nav_changed(item.stack_index, route);
    };
    main_layout->addWidget(left_panel);

    // 2. Right content area.
    right_area_ = new QWidget;
    right_area_->setObjectName("SettingsRightArea");
    auto *right_layout = new QVBoxLayout(right_area_);
    // The page is opaque, so it stops short of the window's bottom edge line.
    right_layout->setContentsMargins(dialog_scaled(24), dialog_scaled(14), dialog_scaled(4), 1);
    right_layout->setSpacing(dialog_scaled(2));
    content_title_ = new QLabel(tr_text("Shortcuts"));
    content_title_->setObjectName("SettingsPageTitle");
    apply_theme_text_style(content_title_, 28, true, QString("font-family: %1; padding: 0 0 %2px 0;").arg(FONT_FAMILY).arg(dialog_scaled(2)));

    // Pages are built on first visit (ensure_page): building all takes over a second and
    // would stall opening the window. Placeholders keep the indices.
    content_stack = new QStackedWidget;
    for (int i = 0; i < PAGE_COUNT; ++i) content_stack->addWidget(new QWidget);
    ensure_page(0);

    right_layout->addLayout(create_title_row());
    right_layout->addWidget(content_stack);
    right_layout->setStretchFactor(content_stack, 1);
    main_layout->addWidget(right_area_, 1);

    apply_dialog_stylesheet();
    set_current_nav("shortcuts");
    outline_->set_page(qobject_cast<QScrollArea *>(content_stack->currentWidget()), "shortcuts");
    // Saves write what differs from the snapshot; later pages join it in ensure_page.
    settings_snapshot_ = snapshot_settings();
}

NavigationInterface *SettingsDialog::create_navigation(QWidget *parent) {
    auto *nav = new NavigationInterface(parent);
    nav->setObjectName("SettingsNavigation");
    nav->setBackdrop([] { return css_color(get_ui_theme()->tokens().page_background); });
    nav->setExpandWidth(dialog_scaled(222));
    nav->setMinimumExpandWidth(0);
    nav->expand();
    nav->setMinimumWidth(dialog_scaled(222));
    nav->setMaximumWidth(dialog_scaled(238));

    // Input methods / features / what all features share and the application itself, with a thin line between groups.
    const QSet<QString> group_starts{"capture", "saving"};
    for (const auto &item : nav_items()) {
        if (group_starts.contains(item.route_key)) nav->addSeparator();
        const int stack_index = item.stack_index;
        const QString route_key = item.route_key;
        nav->addItem(route_key, item.icon, tr_text(item.text), [this, nav, stack_index, route_key] {
            if (isVisible() && !built_pages_.count(stack_index)) nav->markCurrentItem();
            when_built(stack_index, true, [this, stack_index, route_key] { on_nav_changed(stack_index, route_key); });
        }, item.position);
        // Pages are built on first visit, so whether one has groups to list is learnt then.
        nav->setExpandable(route_key, item.position == NavigationItemPosition::TOP);
    }
    auto *rest = new QTimer(nav);
    rest->setSingleShot(true);
    rest->setInterval(EXPECT_AFTER_MS);
    connect(nav, &NavigationInterface::itemHovered, rest, [this, rest](const QString &route_key) {
        rest->stop();
        expect_page(-1);
        rest->setProperty("route", route_key);
        if (!route_key.isEmpty()) rest->start();
    });
    connect(rest, &QTimer::timeout, this, [this, rest] {
        for (const auto &item : nav_items())
            if (item.route_key == rest->property("route").toString()) expect_page(item.stack_index);
    });
    return nav;
}

void SettingsDialog::set_current_nav(const QString &route_key) {
    if (nav_list_) nav_list_->setCurrentItem(route_key);
}

void SettingsDialog::ensure_page(int index) {
    if (built_pages_.count(index) || !PAGE_BUILDERS[index]) return;
    auto it = builds_.find(index);
    if (it == builds_.end()) it = builds_.emplace(index, PAGE_BUILDERS[index](this)).first;
    auto build = std::move(it->second);
    builds_.erase(it);
    built_pages_.insert(index);
    install_page(index, build.finish());
}

bool SettingsDialog::build_piece(int index) {
    if (built_pages_.count(index) || !PAGE_BUILDERS[index]) return true;
    auto it = builds_.find(index);
    if (it == builds_.end()) it = builds_.emplace(index, PAGE_BUILDERS[index](this)).first;
    // Taking the page into the window is a piece of its own.
    if (it->second.done()) {
        ensure_page(index);
        return true;
    }
    it->second.step();
    return false;
}

void SettingsDialog::install_page(int index, QWidget *page) {
    // Removing the current page makes the next placeholder current, and an inserted page does
    // not take its place, so the index is restored by hand.
    const bool was_current = content_stack->currentIndex() == index;
    QWidget *placeholder = content_stack->widget(index);
    content_stack->removeWidget(placeholder);
    placeholder->deleteLater();
    content_stack->insertWidget(index, page);
    if (was_current) content_stack->setCurrentIndex(index);
    configure_dialog_controls(*page);
    connect_save_tracking(page);
    extend_snapshot();
}

void SettingsDialog::extend_snapshot() {
    if (!settings_snapshot_) return;
    const auto current = snapshot_settings();
    for (auto it = current.begin(); it != current.end(); ++it)
        if (!settings_snapshot_->contains(it.key())) settings_snapshot_->insert(it.key(), it.value());
}

void SettingsDialog::when_built(int index, bool opens, std::function<void()> action) {
    if (opens) drop_waiting_opens();
    if (!isVisible() || built_pages_.count(index) || !PAGE_BUILDERS[index]) {
        action();
        return;
    }
    waiting_.push_back({index, opens, std::move(action)});
    queue_work();
}

void SettingsDialog::drop_waiting_opens() {
    std::erase_if(waiting_, [](const Waiting &waiting) { return waiting.opens; });
}

void SettingsDialog::expect_page(int index) {
    expected_page_ = index;
    if (index >= 0) queue_work();
}

bool SettingsDialog::warm_text() {
    if (cold_texts_.empty()) {
        warm_canvas_ = {};
        return false;
    }
    const QPointer<QLabel> label = cold_texts_.back();
    cold_texts_.pop_back();
    if (!label || label->text().isEmpty()) return true;
    // In the format of the window's backing store, for which glyphs are kept apart.
    if (warm_canvas_.isNull()) warm_canvas_ = QImage(dialog_scaled(512), dialog_scaled(64), QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&warm_canvas_);
    painter.setFont(label->font());
    painter.drawText(warm_canvas_.rect(), Qt::TextWordWrap, label->text());
    return true;
}

void SettingsDialog::queue_work() {
    if (work_turns_) return;
    // A few turns of the event queue first: what an animation moves is laid out in the turn after it and
    // painted in the one after that.
    work_turns_ = 4;
    QCoreApplication::postEvent(this, new QEvent(BUILD_EVENT()), Qt::LowEventPriority - 1);
}

void SettingsDialog::work_on_pages() {
    const bool awaited = !waiting_.empty();
    const int index = awaited ? waiting_.front().page : expected_page_;
    if (!awaited && !isVisible()) return;
    QElapsedTimer spent;
    spent.start();
    if (index < 0) {
        while (spent.elapsed() < EXPECTED_SLICE_MS)
            if (!warm_text()) return;
        queue_work();
        return;
    }
    if (built_pages_.count(index)) {
        if (!awaited) {
            expected_page_ = -1;
            queue_work();
            return;
        }
        const auto action = std::move(waiting_.front().action);
        waiting_.erase(waiting_.begin());
        if (!waiting_.empty()) queue_work();
        action();
        return;
    }
    bool complete = false;
    while (!complete && spent.elapsed() < (awaited ? AWAITED_SLICE_MS : EXPECTED_SLICE_MS)) complete = build_piece(index);
    // A page just completed is shown by the next turn's work, after a frame.
    queue_work();
    if (!complete) {
        extend_snapshot();
        return;
    }
    if (awaited) return;
    // Listed now, the groups unfold with the click.
    for (const auto &item : nav_items())
        if (item.stack_index == index && item.position == NavigationItemPosition::TOP) outline_->list_groups(item.route_key);
    cold_texts_.clear();
    for (auto *label : content_stack->widget(index)->findChildren<QLabel *>()) cold_texts_.emplace_back(label);
}

void SettingsDialog::build_all_pages() {
    for (int index = 0; index < PAGE_COUNT; ++index) ensure_page(index);
}

// ── Navigation and developer entry ──

void SettingsDialog::on_nav_changed(int stack_index, const QString &route_key) {
    const auto items = nav_items();
    const auto item = std::find_if(items.begin(), items.end(), [stack_index](const NavItem &entry) { return entry.stack_index == stack_index; });
    if (item == items.end()) return;
    // A page still waited for has been overtaken.
    drop_waiting_opens();
    ensure_page(stack_index);
    // The hotkey may have been edited on the shortcut page since.
    if (stack_index == 12) refresh_screen_annotation_hotkey();
    // Titled like its navigation item, so the name reads the same in both places.
    content_title_->setText(tr_text(item->text));
    content_stack->setCurrentIndex(stack_index);
    if (!route_key.isEmpty()) {
        set_current_nav(route_key);
        current_route_ = route_key;
    }
    // Without a route the navigation keeps its item, which does not own this page.
    outline_->set_page(route_key.isEmpty() ? nullptr : qobject_cast<QScrollArea *>(content_stack->currentWidget()), route_key);
    refresh_after_page_change();
}

void SettingsDialog::refresh_clipboard_size(int delay_ms) {
    if (!has_attr("_clipboard_size_label")) return;
    if (delay_ms > 0) {
        QTimer::singleShot(delay_ms, this, [this] { refresh_clipboard_size(); });
        return;
    }
    if (clipboard_size_refresh) clipboard_size_refresh();
}

void SettingsDialog::show_logo_context_menu(const QPoint &pos) {
    QMenu menu(this);
    menu.setStyleSheet(theme_menu_style());
    auto *action_dev = menu.addAction(tr_text("Developer Options"));
    if (menu.exec(mapToGlobal(pos)) == action_dev) open_developer_page();
}

void SettingsDialog::open_developer_page() {
    drop_waiting_opens();
    ensure_page(7);
    content_stack->setCurrentIndex(7);
    content_title_->setText(tr_text("Developer Options"));
    nav_list_->clearCurrentItem();
    outline_->set_page(nullptr, {});
    refresh_after_page_change();
}

void SettingsDialog::refresh_after_page_change() {
    // The information page has nothing to reset, and it shows the application's name in place of a title.
    if (page_reset_btn_) page_reset_btn_->setVisible(content_stack->currentIndex() != 8);
    content_title_->setVisible(content_stack->currentIndex() != 8);
    right_area_->update();
}

// ── Files and folders ──

void SettingsDialog::change_save_dir() {
    const QString new_dir = get_existing_directory(this, tr_text("Select Screenshot Save Folder"), config_manager->get_screenshot_save_path());
    if (new_dir.isEmpty()) return;
    set_text(attr_widget("save_path_lbl"), new_dir);
    show_save_choices(this);
}

void SettingsDialog::change_log_dir() {
    const QString new_dir = get_existing_directory(this, tr_text("Select Log Save Folder"), config_manager->get_log_dir());
    if (!new_dir.isEmpty()) set_text(attr_widget("path_lbl"), new_dir);
}

void SettingsDialog::open_log_dir() {
    const QString path = config_manager->get_log_dir();
    QDir().mkpath(path);
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

// ── Title row ──

QLayout *SettingsDialog::create_title_row() {
    auto *layout = new QHBoxLayout;
    layout->setSpacing(dialog_scaled(10));
    // The right margin lines the button up with the cards below.
    layout->setContentsMargins(0, 0, dialog_scaled(18), 0);
    layout->addWidget(content_title_, 1);
    // The row is outside content_stack, so its controls opt in to dialog scaling themselves.
    auto *reset_btn = new PushButton(tr_text("Reset This Page"));
    configure_dialog_control(*reset_btn);
    page_reset_btn_ = reset_btn;
    reset_btn->setCursor(Qt::PointingHandCursor);
    reset_btn->setIcon(FluentIcon::Sync);
    // Saved at once, so it asks first.
    connect(reset_btn, &QPushButton::clicked, this, [this] {
        if (!show_confirm_dialog(this, tr_text("Reset This Page"), tr_text("Restore the default settings of this page?"))) return;
        reset_current_page();
        apply_settings();
    });
    layout->addWidget(reset_btn, 0, Qt::AlignVCenter);
    return layout;
}

void SettingsDialog::connect_save_tracking(QWidget *page) {
    static const QMetaMethod slot = SettingsDialog::staticMetaObject.method(SettingsDialog::staticMetaObject.indexOfMethod("schedule_save()"));
    for (auto *widget : page->findChildren<QWidget *>())
        for (const auto &signal : tracked_signals(widget->metaObject())) connect(widget, signal, this, slot);
}

void SettingsDialog::schedule_save() {
    if (save_timer_) save_timer_->start();
}

// ── Reset ──

void SettingsDialog::apply_startup() {
    auto *autostart_toggle = attr_widget("autostart_toggle");
    const bool autostart = checked_of(autostart_toggle);
    if (uses_startup_task()) {
        // Reset This Page can set the switch to what Windows does not allow; the task reports it back.
        startup_task->request(autostart);
        return;
    }
    const bool was_admin = config_manager->get_run_as_admin();
    auto *admin_toggle = attr_widget("run_as_admin_toggle");
    config_manager->set_autostart_enabled(autostart);
    if (!admin_toggle) {
        // Without the card (an account that cannot elevate) admin mode is left as it is.
        elevation::apply_startup(autostart, was_admin, was_admin);
        return;
    }
    const bool wanted = autostart && checked_of(admin_toggle);
    const bool admin = elevation::apply_startup(autostart, wanted, was_admin, true);
    if (admin != wanted) {
        set_checked(admin_toggle, admin);
        if (admin) {
            // The task stayed, so it still starts at sign-in.
            set_checked(autostart_toggle, true);
            config_manager->set_autostart_enabled(true);
        }
        show_warning_dialog(this, tr_text("Run as Administrator"),
                            admin ? tr_text("Run as administrator could not be turned off. It still starts as administrator at sign-in.")
                                  : tr_text("Run as administrator was not turned on."));
    }
    config_manager->set_run_as_admin(admin);
    // After this apply finishes.
    if (admin && !was_admin && elevation::elevation_state() != elevation::ELEVATED)
        QTimer::singleShot(0, this, &SettingsDialog::admin_mode_enabled);
}

void SettingsDialog::save_magnifier_color_formats() {
    // Edited in the manager window and kept on the instance.
    if (magnifier_color_formats) color_formats::save(config_manager, *magnifier_color_formats);
}

void SettingsDialog::save_special_paste_entries() {
    if (clipboard_special_paste_entries) special_paste::save(config_manager, *clipboard_special_paste_entries);
}

void SettingsDialog::reset_current_page() {
    BatchEdit batch(batch_editing_);
    switch (content_stack->currentIndex()) {
    case 0: reset_hotkey_page(); break;
    case 1:
        reset_screenshot_settings_page();
        reset_quick_actions_page();
        break;
    case 2: reset_clipboard_page(); break;
    case 3: reset_appearance_page(); break;
    case 4: reset_translation_page(); break;
    case 5: reset_log_page(); break;
    case 6: reset_misc_page(); break;
    case 7: reset_long_screenshot_page(); break;
    case 10: reset_mouse_page(); break;
    case 11: reset_pin_page(); break;
    case 12: reset_screen_annotation_page(); break;
    case 13: reset_tray_page(); break;
    case 14: reset_saving_page(); break;
    default: break;
    }
}

void SettingsDialog::reset_pin_page() {
    const auto &defaults = config_manager->app_defaults();
    refresh_behavior_controls(true, {}, PIN_BEHAVIOR_KEYS);
    if (auto *toggle = attr_widget("pin_auto_toolbar_toggle")) set_checked(toggle, defaults.value("pin_auto_toolbar").toBool());
    if (auto *toggle = attr_widget("ocr_enable_toggle"); toggle && toggle->isEnabled()) set_checked(toggle, defaults.value("ocr_enabled").toBool());
}

void SettingsDialog::show_pin_shortcuts(bool mouse) {
    on_nav_changed(mouse ? 10 : 0, mouse ? "mouse" : "shortcuts");
    const QPointer<QWidget> group(attr_widget(mouse ? "mouse_pin_group" : "inapp_pin_group"));
    if (!group) return;
    // The page may be new; scroll after layout.
    QTimer::singleShot(0, this, [this, group] {
        if (group) outline_->scroll_to_group_of(group);
    });
}

void SettingsDialog::show_saving_page() { on_nav_changed(14, "saving"); }

void SettingsDialog::reset_screen_annotation_page() { refresh_behavior_controls(true, {}, SCREEN_ANNOTATION_BEHAVIOR_KEYS); }

void SettingsDialog::reset_tray_page() {
    refresh_behavior_controls(true, {}, TRAY_BEHAVIOR_KEYS);
    if (auto *editor = attr<TrayMenuEditor>("tray_menu_editor")) editor->set_entries(tray_layout::default_layout());
}

void SettingsDialog::show_hotkey_row(const QString &attr) {
    on_nav_changed(0, "shortcuts");
    auto *scroll = qobject_cast<QScrollArea *>(content_stack->currentWidget());
    QWidget *target = attr_widget(attr);
    // Global hotkey editors are hidden under their row's chips.
    while (target && scroll && !target->isVisibleTo(scroll)) target = target->parentWidget();
    QPointer<QWidget> edit(target);
    if (!scroll || !edit) return;
    // The page may be new; scroll after layout.
    QPointer<QScrollArea> guarded_scroll(scroll);
    QTimer::singleShot(0, this, [guarded_scroll, edit] {
        if (guarded_scroll && edit) guarded_scroll->ensureWidgetVisible(edit, 0, dialog_scaled(80));
    });
}

std::vector<SettingsSearchEntry> SettingsDialog::search_entries() const {
    std::vector<SettingsSearchEntry> entries;
    for (const auto &item : nav_items()) {
        SettingsSearchEntry page;
        page.kind = SettingsSearchEntry::Kind::Page;
        page.stack_index = item.stack_index;
        page.route_key = item.route_key;
        page.title = tr_text(item.text);
        entries.push_back(page);
        if (built_pages_.count(item.stack_index)) collect_settings_entries(content_stack->widget(item.stack_index), page, entries);
    }
    return entries;
}

bool SettingsDialog::build_next_page() {
    for (const auto &item : nav_items()) {
        if (built_pages_.count(item.stack_index)) continue;
        ensure_page(item.stack_index);
        return true;
    }
    return false;
}

void SettingsDialog::show_search_result(const SettingsSearchEntry &entry) {
    on_nav_changed(entry.stack_index, entry.route_key);
    QPointer<QWidget> target(entry.target);
    QWidget *page = content_stack->widget(entry.stack_index);
    if (!target || !page || !page->isAncestorOf(target)) return;
    reveal_settings_row(target, page);
    // The page and tab may be new; scroll and outline after layout.
    QPointer<QScrollArea> scroll(qobject_cast<QScrollArea *>(page));
    QTimer::singleShot(0, this, [this, scroll, target] {
        if (!target) return;
        if (scroll && scroll->widget()) {
            const int margin = dialog_scaled(24);
            const int top = target->mapTo(scroll->widget(), QPoint(0, 0)).y();
            const int view_height = scroll->viewport()->height();
            auto *bar = scroll->verticalScrollBar();
            // Left where it is when clear of the edges; otherwise centred, or its top near the top when taller than the view.
            if (top < bar->value() + margin || top + target->height() > bar->value() + view_height - margin)
                bar->setValue(target->height() > view_height ? top - margin : top - (view_height - target->height()) / 2);
        }
        outline_->select_group_of(target);
        delete search_flash_.data();
        search_flash_ = flash_settings_row(target);
    });
}

void SettingsDialog::refresh_screen_annotation_hotkey() {
    auto *card = attr<SettingCard>("screen_annotation_hotkey_card");
    if (!card) return;
    QStringList values;
    bool editors = false;
    for (const auto &name : global_hotkey_edit_attrs("screen_annotation_hotkey_edit")) {
        auto *edit = attr<HotkeyEdit>(name);
        if (!edit) continue;
        editors = true;
        values.append(edit->text().trimmed());
    }
    if (!editors) values = config_manager->get_global_hotkeys("screen_annotation");
    QStringList shown;
    for (const auto &value : values)
        if (!value.isEmpty()) shown.append(format_shortcut_text(value));
    card->setContent(shown.isEmpty() ? tr_text(ON_MAC ? "Not set. Screen annotation also starts from the menu bar icon."
                                                  : "Not set. Screen annotation also starts from the tray menu.")
                                     : tr_text("Currently %1").arg(shown.join(QString::fromUtf8("  /  "))));
}

void SettingsDialog::reset_mouse_page() {
    refresh_behavior_controls(true, "mouse_");
    refresh_behavior_controls(true, "quick_capture_");
}

void SettingsDialog::reset_hotkey_page() {
    const auto &defaults = config_manager->app_defaults();
    for (const auto &[function, edits] : global_hotkey_edit_rows(this)) {
        QString default_name;
        for (const auto &entry : GLOBAL_HOTKEY_FUNCTIONS())
            if (function == QLatin1String(entry.function)) default_name = entry.default_name;
        for (int slot = 0; slot < static_cast<int>(edits.size()); ++slot)
            if (edits[slot]) edits[slot]->setText(defaults.value(default_name + global_hotkey_slot_suffix(slot)).toString());
    }
    // In-app shortcuts.
    for (const auto &[cfg_key, edit] : inapp_edits) edit->setText(cfg_key == "inapp_pin_reset_size" ? QString() : defaults.value(cfg_key, "").toString());
    select_data(attr<QComboBox>("cursor_move_combo"), defaults.value("inapp_cursor_move_mode"));
    select_data(attr<QComboBox>("clipboard_pick_combo"), defaults.value("inapp_clipboard_pick_mode"));
}

// Resets the developer options page.
void SettingsDialog::reset_long_screenshot_page() {
    const auto &defaults = config_manager->app_defaults();
    if (auto *spin = attr<QSpinBox>("ignore_top_pixels_spinbox")) spin->setValue(defaults.value("long_stitch_ignore_top_pixels").toInt());
    for (const char *key : {"preload_screenshot", "preload_toolbar", "preload_ocr", "preload_settings", "preload_clipboard"})
        if (auto *toggle = attr_widget(QString(key) + "_toggle")) set_checked(toggle, defaults.value(key).toBool());
    if (auto *toggle = attr_widget("info_hide_on_drag_toggle")) set_checked(toggle, defaults.value("screenshot_info_hide_on_drag").toBool());
}

// The language stays: a reset must not leave the user in front of a language they cannot read.
void SettingsDialog::reset_appearance_page() {
    const auto &defaults = config_manager->app_defaults();
    select_data(attr<QComboBox>("_ui_theme_combo"), defaults.value("ui_theme_mode", "system"));
    select_data(attr<QComboBox>("_ui_scale_combo"), defaults.value("ui_scale_percent", 100));
    select_data(attr<QComboBox>("_dialog_scale_combo"), defaults.value("dialog_scale_percent", 100));
    if (appearance_theme_color) {
        appearance_theme_color = QColor(defaults.value("theme_color").toString());
        update_color_btn(attr_widget("_theme_color_btn"), *appearance_theme_color);
    }
    select_data(attr<QComboBox>("_color_picker_style_combo"), defaults.value("color_picker_style"));
}

void SettingsDialog::reset_quick_actions_page() {
    std::set<QString> keys{"capture_fullscreen_crosshair", "capture_include_cursor", "text_click_starts_new"};
    for (const auto &tool : AUTO_SELECT_TOOLS) keys.insert(auto_select_setting(tool.tool_id));
    refresh_behavior_controls(true, {}, keys);
    const auto &defaults = config_manager->app_defaults();
    for (const auto &[attr_name, key] : {std::make_pair("ocr_copy_directly_toggle", "ocr_copy_directly"), std::make_pair("barcode_copy_single_toggle", "barcode_copy_single"),
                                         std::make_pair("cross_tool_selection_toggle", "cross_tool_selection"), std::make_pair("text_always_on_top_toggle", "text_always_on_top")})
        if (auto *toggle = attr_widget(attr_name)) set_checked(toggle, defaults.value(key).toBool());
    if (auto *combo = attr<QComboBox>("shift_line_angle_combo")) combo->setCurrentIndex(SHIFT_LINE_ANGLES.indexOf(defaults.value("shift_line_angle").toInt()));
}

void SettingsDialog::reset_screenshot_settings_page() {
    const auto &defaults = config_manager->app_defaults();
    refresh_behavior_controls(true, {}, std::set<QString>{"recording_hide_toolbar_in_captures", "video_record_hardware", "ocr_release_when_idle", "fullscreen_capture_action",
                                                          "fullscreen_capture_sound", "fullscreen_capture_toast", "fullscreen_capture_in_games"});
    if (auto *combo = attr<QComboBox>("capture_engine_combo")) combo->setCurrentIndex(CAPTURE_ENGINE_CHOICES.indexOf(defaults.value("capture_engine").toString()));
    if (auto *combo = attr<QComboBox>("smart_mode_combo"))
        combo->setCurrentIndex(SMART_SELECTION_MODES.indexOf(defaults.value("smart_selection").toBool() ? defaults.value("smart_selection_mode").toString() : QString("off")));
    // The excluded programs are kept: they hold programs learned on this computer.
    for (const auto &[attr_name, key] : {std::make_pair("smart_animation_toggle", "smart_selection_animation"),
                                         std::make_pair("smart_auto_exclude_toggle", "smart_selection_auto_exclude"),
                                         std::make_pair("watermark_auto_toggle", "screenshot_watermark_auto"), std::make_pair("magnifier_enabled_toggle", "magnifier_enabled"),
                                         std::make_pair("magnifier_grid_toggle", "magnifier_grid"), std::make_pair("magnifier_selection_toggle", "magnifier_selection"),
                                         std::make_pair("magnifier_hint_toggle", "magnifier_hint")})
        if (auto *toggle = attr_widget(attr_name)) set_checked(toggle, defaults.value(key).toBool());
    if (appearance_mask_color) {
        appearance_mask_color = QColor(defaults.value("mask_color_r").toInt(), defaults.value("mask_color_g").toInt(), defaults.value("mask_color_b").toInt());
        update_color_btn(attr_widget("_mask_color_btn"), *appearance_mask_color);
    }
    select_data(attr<QComboBox>("_selection_border_combo"), defaults.value("selection_border_width"));
    select_data(attr<QComboBox>("_selection_handle_combo"), defaults.value("selection_handle_style"));
    select_data(attr<QComboBox>("_selection_handle_size_combo"), defaults.value("selection_handle_size"));
    if (magnifier_color_formats) magnifier_color_formats = color_formats::default_formats();
    fill_ocr_engines(this, defaults.value("ocr_engine").toString(), defaults.value("ppocr_model").toString());
    select_data(attr<QComboBox>("ocr_result_position_combo"), defaults.value("ocr_result_position"));
}

void SettingsDialog::reset_saving_page() {
    const auto &defaults = config_manager->app_defaults();
    // Upload targets and the default one are not reset: they hold keys that would be lost.
    refresh_behavior_controls(true, {}, std::set<QString>{"pin_save_location", "collage_save_location", "recording_save_location", "recognition_save_location",
                                                             "clipboard_save_location", "upload_link_format"});
    for (const auto &[attr_name, key] : {std::make_pair("save_toggle", "screenshot_save_enabled"), std::make_pair("screenshot_pin_save_toggle", "screenshot_pin_save_enabled"),
                                         std::make_pair("screenshot_save_original_toggle", "screenshot_save_original_enabled"),
                                         std::make_pair("clipboard_file_reference_toggle", "clipboard_file_reference_enabled")})
        if (auto *toggle = attr_widget(attr_name)) set_checked(toggle, defaults.value(key).toBool());
    if (auto *label = attr_widget("save_path_lbl")) set_text(label, defaults.value("screenshot_save_path").toString());
    if (auto *combo = attr<QComboBox>("screenshot_format_combo"))
        combo->setCurrentIndex(std::max<int>(0, QStringList{"PNG", "JPG", "BMP", "WEBP", "PDF"}.indexOf(defaults.value("screenshot_format").toString().toUpper())));
    select_data(attr<QComboBox>("save_dialog_style_combo"), defaults.value("save_dialog_style"));
    if (auto *slider = attr<ValueSlider>("screenshot_quality_slider")) slider->setValue(defaults.value("screenshot_quality").toInt());
    select_data(attr<QComboBox>("png_compression_combo"), defaults.value("png_compression"));
    select_data(attr<QComboBox>("pdf_page_size_combo"), defaults.value("pdf_page_size"));
    if (save_filename_patterns) save_filename_patterns = file_names::defaults();
    show_save_choices(this);
}

void SettingsDialog::reset_log_page() {
    const auto &defaults = config_manager->app_defaults();
    if (auto *toggle = attr_widget("log_toggle")) set_checked(toggle, defaults.value("log_enabled").toBool());
    if (auto *combo = attr<QComboBox>("log_level_combo")) combo->setCurrentText(defaults.value("log_level").toString());
    if (auto *combo = attr<QComboBox>("log_retention_combo")) {
        int index = combo->findData(defaults.value("log_retention_days"));
        if (index < 0) index = combo->findData(7);
        if (index >= 0) combo->setCurrentIndex(index);
    }
    if (auto *label = attr_widget("path_lbl")) set_text(label, defaults.value("log_dir").toString());
}

void SettingsDialog::reset_misc_page() {
    const auto &defaults = config_manager->app_defaults();
    if (auto *toggle = attr_widget("autostart_toggle")) set_checked(toggle, defaults.value("autostart_enabled").toBool());
    if (auto *toggle = attr_widget("run_as_admin_toggle")) set_checked(toggle, defaults.value("run_as_admin").toBool());
    if (auto *toggle = attr_widget("show_main_window_toggle")) set_checked(toggle, defaults.value("show_main_window").toBool());
    if (auto *toggle = attr_widget("auto_update_toggle")) set_checked(toggle, defaults.value("auto_update").toBool());
}

void SettingsDialog::reset_translation_page() {
    const auto &defaults = config_manager->app_defaults();
    select_data(attr<QComboBox>("translation_provider_combo"), defaults.value("translation_provider"));
    // Every provider's credentials and switches reset from the registry's declarations.
    if (provider_field_widgets) provider_fields::reset_to_defaults(defaults, provider_fields::all_fields(*translation_registry), *provider_field_widgets);
    select_data(attr<QComboBox>("translation_target_combo"), defaults.value("translation_target_lang"));
    select_data(attr<QComboBox>("screenshot_translate_mode_combo"), defaults.value("screenshot_translate_mode"));
    if (auto *toggle = attr_widget("split_sentences_toggle")) set_checked(toggle, defaults.value("translation_split_sentences").toBool());
    if (auto *toggle = attr_widget("preserve_formatting_toggle")) set_checked(toggle, defaults.value("translation_preserve_formatting").toBool());
    if (auto *toggle = attr_widget("translation_auto_close_toggle")) set_checked(toggle, defaults.value("translation_popup_auto_close").toBool());
    reset_speech_voices(this);
    refresh_behavior_controls(true, {}, std::set<QString>{"speech_rate", "speech_volume"});
}

void SettingsDialog::reset_clipboard_page() {
    const auto &defaults = config_manager->app_defaults();
    if (auto *toggle = attr_widget("clipboard_enabled_toggle")) set_checked(toggle, defaults.value("clipboard_enabled").toBool());
    if (auto *spin = attr<QSpinBox>("clipboard_history_limit_spin")) spin->setValue(defaults.value("clipboard_history_limit").toInt());
    refresh_behavior_controls(true, {}, CLIPBOARD_BEHAVIOR_KEYS);
    select_clipboard_separator(this, defaults.value("clipboard_multi_paste_separator").toString());
    if (clipboard_special_paste_entries) clipboard_special_paste_entries = special_paste::default_entries();
    if (clip_theme_name) {
        clip_theme_name = defaults.value("clipboard_theme").toString();
        apply_clip_theme_btn_style(attr_widget("_clip_theme_btn"), *clip_theme_name);
    }
    select_data(attr<QComboBox>("_clip_font_combo"), defaults.value("clipboard_font_size"));
    select_data(attr<QComboBox>("_clip_opacity_combo"), defaults.value("clipboard_window_opacity"));
}

/// ── Saving ──

bool SettingsDialog::hotkeys_saved() const {
    for (const auto &key : saved_keys_)
        if (GLOBAL_HOTKEY_EDIT_ATTRS.contains(key) || key.startsWith("quick_capture_")) return true;
    return false;
}

bool SettingsDialog::apply_settings() {
    if (save_timer_) save_timer_->stop();
    // A question asked while saving runs a nested event loop; edits made meanwhile wait for the next save.
    if (saving_ || !settings_snapshot_) return true;
    const QVariantMap current = snapshot_settings();
    QSet<QString> changed;
    for (auto it = current.begin(); it != current.end(); ++it)
        if (!settings_snapshot_->contains(it.key()) || settings_snapshot_->value(it.key()) != it.value()) changed.insert(it.key());
    if (changed.isEmpty()) return true;

    saving_ = true;
    save_changes(changed);
    // Only the keys handled here count as saved; controls put back by a rejection now show the saved value.
    const QVariantMap after = snapshot_settings();
    for (const auto &key : changed) settings_snapshot_->insert(key, after.value(key));
    config_manager->qsettings.sync();
    // An edit that ended on the saved value (a modifier pressed and let go) writes nothing.
    if (!saved_keys_.isEmpty()) emit settings_applied();
    saving_ = false;
    if (save_timer_ && has_unsaved_changes()) save_timer_->start();
    return true;
}

void SettingsDialog::save_changes(QSet<QString> changed) {
    dialog_scale_changed_ = false;
    language_changed_ = false;
    reject_mouse_conflicts(changed);
    const auto has = [&changed](const QString &name) { return changed.contains(name); };
    const auto has_any = [&changed](const QStringList &names) {
        return std::any_of(names.begin(), names.end(), [&changed](const QString &name) { return changed.contains(name); });
    };

    // 0. Global hotkeys. Every row is checked whenever one changes, so a slot left unsaved for a
    // conflict is saved once the other side is changed. Unfinished ("ctrl+"), duplicated and
    // unavailable slots keep their saved value; their status icon tells why.
    if (has_any(GLOBAL_HOTKEY_EDIT_ATTRS)) {
        bool written = false;
        validate_global_hotkey_edits(this);
        for (const auto &[function, edits] : global_hotkey_edit_rows(this)) {
            if (std::find(edits.begin(), edits.end(), nullptr) != edits.end()) continue;
            const QStringList saved = config_manager->get_global_hotkeys(function);
            QStringList values = saved;
            for (int slot = 0; slot < static_cast<int>(edits.size()) && slot < values.size(); ++slot) {
                const QString text = edits[slot]->text().trimmed();
                if (text.endsWith("+") || !edits[slot]->validate_now()) continue;
                values[slot] = text;
            }
            if (values != saved) {
                config_manager->set_global_hotkeys(function, values);
                written = true;
            }
        }
        // Unwritten, they are not reported: the application would register every hotkey again.
        if (!written)
            for (const auto &name : GLOBAL_HOTKEY_EDIT_ATTRS) changed.remove(name);
    }

    // 1. Behaviour switches and capture interaction (smart selection).
    for (const auto &[key, control] : behavior_controls)
        if (control && has(key)) config_manager->set_app_setting(key, behavior_value(control));
    if (has("mouse_capture_copy"))
        if (auto *capture_copy = qobject_cast<MouseBindingEditor *>(behavior_control("mouse_capture_copy")))
            config_manager->set_double_click_copy_close_enabled(capture_copy->currentData() == "doubleleft");
    if (auto *toggle = attr_widget("ocr_copy_directly_toggle"); toggle && has("ocr_copy_directly_toggle")) config_manager->set_ocr_copy_directly_enabled(checked_of(toggle));
    if (auto *toggle = attr_widget("barcode_copy_single_toggle"); toggle && has("barcode_copy_single_toggle")) config_manager->set_barcode_copy_single_enabled(checked_of(toggle));
    if (auto *toggle = attr_widget("cross_tool_selection_toggle"); toggle && has("cross_tool_selection_toggle")) config_manager->set_cross_tool_selection_enabled(checked_of(toggle));
    if (auto *combo = attr<QComboBox>("shift_line_angle_combo"); combo && has("shift_line_angle_combo")) config_manager->set_shift_line_angle(combo->currentData().toInt());
    if (auto *toggle = attr_widget("text_always_on_top_toggle"); toggle && has("text_always_on_top_toggle")) config_manager->set_text_always_on_top_enabled(checked_of(toggle));
    if (auto *combo = attr<QComboBox>("smart_mode_combo"); combo && has("smart_mode_combo")) config_manager->set_smart_selection_mode(combo->currentData().toString());
    if (auto *toggle = attr_widget("smart_animation_toggle"); toggle && has("smart_animation_toggle")) config_manager->set_smart_selection_animation(checked_of(toggle));
    if (auto *toggle = attr_widget("smart_auto_exclude_toggle"); toggle && has("smart_auto_exclude_toggle")) config_manager->set_smart_selection_auto_exclude(checked_of(toggle));
    // Saved only when edited here, so a program learned while the window is open stays.
    if (has("smart_selection_excluded_programs")) config_manager->set_smart_selection_excluded_programs(*smart_selection_excluded_programs);

    // 2. Logging.
    if (auto *toggle = attr_widget("log_toggle"); toggle && has("log_toggle")) {
        config_manager->set_log_enabled(checked_of(toggle));
        get_logger().set_enabled(checked_of(toggle));
    }
    if (auto *combo = attr<QComboBox>("log_level_combo"); combo && has("log_level_combo")) {
        const QString log_level = combo->currentText();
        config_manager->set_log_level(log_level);
        static const QMap<QString, int> level_map{{"DEBUG", LogLevel::Debug}, {"INFO", LogLevel::Info}, {"WARNING", LogLevel::Warning}, {"ERROR", LogLevel::Error}};
        if (level_map.contains(log_level)) {
            get_logger().set_level(level_map.value(log_level));
            get_logger().set_console_level(level_map.value(log_level));
        }
    }
    // Older logs are removed at the next start, so a mistaken pick deletes nothing.
    if (auto *combo = attr<QComboBox>("log_retention_combo"); combo && has("log_retention_combo")) config_manager->set_log_retention_days(combo->currentData().toLongLong());
    if (auto *path_lbl = attr_widget("path_lbl"); path_lbl && has("path_lbl")) {
        const QString old_log_dir = config_manager->get_log_dir();
        const QString new_log_dir = text_of(path_lbl);
        config_manager->set_log_dir(new_log_dir);
        if (new_log_dir != old_log_dir) {
            get_logger().set_log_dir(new_log_dir);
            show_info_dialog(this, tr_text("Log"), tr_text("Log save location changed.") + "\n" + tr_text("*Changes will fully take effect after restart."));
        }
        refresh_latest_log_label();
    }

    // 3. Saving.
    if (auto *toggle = attr_widget("save_toggle"); toggle && has("save_toggle")) config_manager->set_screenshot_save_enabled(checked_of(toggle));
    if (auto *toggle = attr_widget("screenshot_pin_save_toggle"); toggle && has("screenshot_pin_save_toggle")) config_manager->set_screenshot_pin_save_enabled(checked_of(toggle));
    if (auto *toggle = attr_widget("screenshot_save_original_toggle"); toggle && has("screenshot_save_original_toggle"))
        config_manager->set_screenshot_save_original_enabled(checked_of(toggle));
    if (auto *toggle = attr_widget("clipboard_file_reference_toggle"); toggle && has("clipboard_file_reference_toggle"))
        config_manager->set_clipboard_file_reference_enabled(checked_of(toggle));
    if (auto *toggle = attr_widget("watermark_auto_toggle"); toggle && has("watermark_auto_toggle")) config_manager->set_screenshot_watermark_auto(checked_of(toggle));
    if (auto *label = attr_widget("save_path_lbl"); label && has("save_path_lbl")) config_manager->set_screenshot_save_path(text_of(label));
    if (auto *combo = attr<QComboBox>("screenshot_format_combo"); combo && has("screenshot_format_combo")) config_manager->set_screenshot_format(combo->currentData().toString());
    if (auto *combo = attr<QComboBox>("save_dialog_style_combo"); combo && has("save_dialog_style_combo")) config_manager->set_save_dialog_style(combo->currentData().toString());
    if (auto *slider = attr<ValueSlider>("screenshot_quality_slider"); slider && has("screenshot_quality_slider")) config_manager->set_screenshot_quality(slider->value());
    if (auto *combo = attr<QComboBox>("png_compression_combo"); combo && has("png_compression_combo")) config_manager->set_png_compression(combo->currentData().toString());
    if (auto *combo = attr<QComboBox>("pdf_page_size_combo"); combo && has("pdf_page_size_combo")) config_manager->set_pdf_page_size(combo->currentData().toString());

    // 3.5 Magnifier.
    for (const auto &[attr_name, key] : {std::make_pair("magnifier_enabled_toggle", "magnifier_enabled"), std::make_pair("magnifier_grid_toggle", "magnifier_grid"),
                                         std::make_pair("magnifier_selection_toggle", "magnifier_selection"), std::make_pair("magnifier_hint_toggle", "magnifier_hint")})
        if (auto *toggle = attr_widget(attr_name); toggle && has(attr_name)) config_manager->set_app_setting(key, checked_of(toggle));
    if (has("save_filename_patterns")) config_manager->set_save_filename_patterns(*save_filename_patterns);
    for (const auto &[key, folder] : save_folders)
        if (has(key)) config_manager->set_app_setting(key, folder);
    if (has("magnifier_color_formats")) save_magnifier_color_formats();
    if (auto *editor = attr<TrayMenuEditor>("tray_menu_editor"); editor && has("tray_menu_editor")) tray_layout::save(*config_manager, editor->entries());

    // 4. OCR.
    if (auto *toggle = attr_widget("ocr_enable_toggle"); toggle && has("ocr_enable_toggle")) config_manager->set_ocr_enabled(checked_of(toggle));
    if (auto *combo = attr<QComboBox>("ocr_engine_combo"); combo && has("ocr_engine_combo")) {
        const auto [engine, model] = ocr_choice(ocr_selection(combo));
        if (model && *model != config_manager->get_ppocr_model()) {
            config_manager->set_ppocr_model(*model);
            set_ppocr_model(*model);
        }
        // Switching only marks the engine; it loads on the next recognition.
        if (engine != config_manager->get_ocr_engine()) {
            config_manager->set_ocr_engine(engine);
            set_ocr_engine(engine);
            request_trim_working_set();
        }
    }
    if (auto *combo = attr<QComboBox>("ocr_result_position_combo"); combo && has("ocr_result_position_combo"))
        config_manager->set_ocr_result_position(combo->currentData().toString());
    // Written with the behaviour switches above.
    if (has("ocr_release_when_idle")) set_ocr_release_when_idle(config_manager->get_ocr_release_when_idle() ? OCRManager::IDLE_RELEASE : std::chrono::minutes{0});

    // 5. Translation. Every provider's credentials and switches are saved from the registry's declarations.
    if (auto *combo = attr<QComboBox>("translation_provider_combo"); combo && has("translation_provider_combo"))
        config_manager->set_translation_provider(combo->currentData().toString());
    if (provider_field_widgets) {
        const auto fields = provider_fields::all_fields(*translation_registry);
        if (std::any_of(fields.begin(), fields.end(), [&has](const auto &f) { return has(f.config_key); }))
            provider_fields::save_from(config_manager, fields, *provider_field_widgets);
    }
    if (auto *combo = attr<QComboBox>("translation_target_combo"); combo && has("translation_target_combo"))
        config_manager->set_translation_target_lang(combo->currentData().toString());
    if (auto *combo = attr<QComboBox>("screenshot_translate_mode_combo"); combo && has("screenshot_translate_mode_combo"))
        config_manager->set_screenshot_translate_mode(combo->currentData().toString());
    if (auto *toggle = attr_widget("split_sentences_toggle"); toggle && has("split_sentences_toggle")) config_manager->set_translation_split_sentences(checked_of(toggle));
    if (auto *toggle = attr_widget("preserve_formatting_toggle"); toggle && has("preserve_formatting_toggle"))
        config_manager->set_translation_preserve_formatting(checked_of(toggle));
    if (auto *toggle = attr_widget("translation_auto_close_toggle"); toggle && has("translation_auto_close_toggle"))
        config_manager->set_translation_popup_auto_close(checked_of(toggle));
    if (has("speech_voice_combos")) config_manager->set_speech_voices(speech_voice_choices(this));

    // 6. Miscellaneous. Changing autostart or admin mode may ask for administrator permission;
    // that prompt is the confirmation.
    if (attr_widget("autostart_toggle") && has_any({"autostart_toggle", "run_as_admin_toggle"})) apply_startup();
    if (auto *toggle = attr_widget("show_main_window_toggle"); toggle && has("show_main_window_toggle")) config_manager->set_show_main_window(checked_of(toggle));
    if (auto *toggle = attr_widget("auto_update_toggle"); toggle && has("auto_update_toggle")) {
        config_manager->set_auto_update(checked_of(toggle));
        if (auto *updater = qobject_cast<AutoUpdater *>(qApp->property("_auto_updater").value<QObject *>())) updater->set_enabled(checked_of(toggle));
    }
    if (auto *toggle = attr_widget("pin_auto_toolbar_toggle"); toggle && has("pin_auto_toolbar_toggle")) config_manager->set_pin_auto_toolbar(checked_of(toggle));

    // Interface language.
    if (auto *combo = attr<QComboBox>("language_combo"); combo && has("language_combo")) {
        const QString new_lang = combo->currentData().toString();
        const QString old_lang = config_manager->get_language("ja");
        config_manager->set_language(new_lang);
        if (new_lang != old_lang) {
            language_changed_ = true;
            I18nManager::load_language(new_lang);
        }
    }

    // 7. Clipboard.
    if (has("clipboard_special_paste_entries")) save_special_paste_entries();
    if (auto *toggle = attr_widget("clipboard_enabled_toggle"); toggle && has("clipboard_enabled_toggle")) config_manager->set_clipboard_enabled(checked_of(toggle));
    if (auto *spin = attr<QSpinBox>("clipboard_history_limit_spin"); spin && has("clipboard_history_limit_spin")) config_manager->set_clipboard_history_limit(spin->value());
    if (has("clipboard_separator")) config_manager->set_clipboard_multi_paste_separator(clipboard_separator_value(this));

    // 7.5 In-app shortcuts. Unfinished prefixes keep their saved value.
    if (std::any_of(inapp_edits.begin(), inapp_edits.end(), [&has](const auto &entry) { return has("inapp_" + entry.first); })) {
        const auto stored = [this] {
            QStringList values;
            for (const auto &[cfg_key, edit] : inapp_edits) values.append(config_manager->get_inapp_shortcut(cfg_key));
            return values;
        };
        const QStringList before = stored();
        save_inapp_shortcut_edits(config_manager, inapp_edits);
        if (stored() != before) {
            // The pin shortcut handlers reload their bindings.
            try {
                if (auto *pin_ctrl = PinShortcutController::existing()) pin_ctrl->reload_bindings();
            } catch (const std::exception &e) {
                log_exception(e, T("重载 Pin 快捷键绑定"));
            }
        } else {
            for (const auto &[cfg_key, edit] : inapp_edits) changed.remove("inapp_" + cfg_key);
        }
    }
    if (auto *combo = attr<QComboBox>("cursor_move_combo"); combo && has("cursor_move_combo")) config_manager->set_inapp_cursor_move_mode(combo->currentData().toString());
    if (auto *combo = attr<QComboBox>("clipboard_pick_combo"); combo && has("clipboard_pick_combo")) config_manager->set_inapp_clipboard_pick_mode(combo->currentData().toString());

    // 8. Long screenshot / developer.
    if (auto *combo = attr<QComboBox>("capture_engine_combo"); combo && has("capture_engine_combo")) config_manager->set_capture_engine(combo->currentData().toString());
    if (auto *spin = attr<QSpinBox>("ignore_top_pixels_spinbox"); spin && has("ignore_top_pixels_spinbox")) config_manager->set_long_stitch_ignore_top_pixels(spin->value());

    // 9. Preload switches (effective after restart).
    for (const char *key : {"preload_screenshot", "preload_toolbar", "preload_ocr", "preload_settings", "preload_clipboard"})
        if (auto *toggle = attr_widget(QString(key) + "_toggle"); toggle && has(QString(key) + "_toggle")) config_manager->set_app_setting(key, checked_of(toggle));

    // 10. Selection info panel behaviour.
    if (auto *toggle = attr_widget("info_hide_on_drag_toggle"); toggle && has("info_hide_on_drag_toggle"))
        config_manager->set_screenshot_info_hide_on_drag(checked_of(toggle));

    // 10.5 Clipboard appearance.
    if (has_any({"_clip_theme_name", "_clip_font_combo", "_clip_opacity_combo"})) apply_clipboard_appearance();

    // 11. Appearance (theme colour, mask colour, selection look, scales).
    if (auto *combo = attr<QComboBox>("_ui_theme_combo"); combo && has("_ui_theme_combo")) get_ui_theme()->set_mode(combo->currentData());
    // Built toolbars and panels recompute on scale_changed.
    if (auto *combo = attr<QComboBox>("_ui_scale_combo"); combo && has("_ui_scale_combo")) get_ui_scale().set_percent(combo->currentData());
    // The window scale applies to standalone windows created afterwards, at their own base sizes;
    // this window is rebuilt rather than stretched, which would squeeze fixed-height controls.
    if (auto *combo = attr<QComboBox>("_dialog_scale_combo"); combo && has("_dialog_scale_combo")) dialog_scale_changed_ = get_dialog_scale().set_percent(combo->currentData());
    auto &theme = get_theme();
    if (appearance_theme_color && has("theme_color")) theme.set_theme_color(*appearance_theme_color);
    if (appearance_mask_color && has("mask_color")) theme.set_mask_color(*appearance_mask_color);
    if (auto *combo = attr<QComboBox>("_selection_border_combo"); combo && has("_selection_border_combo")) theme.set_selection_border_width(combo->currentData());
    if (auto *combo = attr<QComboBox>("_selection_handle_combo"); combo && has("_selection_handle_combo")) theme.set_selection_handle_style(combo->currentData().toString());
    if (auto *combo = attr<QComboBox>("_selection_handle_size_combo"); combo && has("_selection_handle_size_combo"))
        theme.set_selection_handle_size(combo->currentData().toString());
    if (auto *combo = attr<QComboBox>("_color_picker_style_combo"); combo && has("_color_picker_style_combo")) config_manager->set_color_picker_style(combo->currentData().toString());

    saved_keys_ = changed;
    if (changed.isEmpty()) return;
    QStringList names(changed.begin(), changed.end());
    names.sort();
    log_info(T("设置已保存: {keys}", {{"keys", names.join(", ")}}), "Settings");
}

namespace {
bool is_mouse_binding_key(const QString &key) {
    return key.startsWith("quick_capture_") || key.startsWith("mouse_capture_") || key.startsWith("mouse_long_")
        || key.startsWith("mouse_pin_") || key.startsWith("mouse_clipboard_");
}
}

void SettingsDialog::reject_mouse_conflicts(QSet<QString> &changed) {
    // The changed mouse bindings and in-app shortcuts set to a mouse gesture, with their new values.
    std::vector<std::pair<QString, QString>> bindings;
    std::vector<std::pair<QString, QString>> inapp;
    for (const auto &key : changed)
        if (is_mouse_binding_key(key))
            if (auto *editor = qobject_cast<MouseBindingEditor *>(behavior_control(key))) bindings.emplace_back(key, editor->currentData());
    for (const auto &[cfg_key, edit] : inapp_edits)
        if (changed.contains("inapp_" + cfg_key) && is_inapp_mouse_shortcut(edit->text())) inapp.emplace_back(cfg_key, edit->text());
    if (bindings.empty() && inapp.empty()) return;
    const auto conflicts = mouse_binding_conflicts(this);
    if (conflicts.empty()) return;

    // Puts the changed controls on their saved values, or back on the new ones.
    const auto put = [this, &bindings, &inapp](bool saved_values) {
        ++batch_editing_;
        std::set<QString> keys;
        for (const auto &[key, value] : bindings) {
            if (saved_values) keys.insert(key);
            else qobject_cast<MouseBindingEditor *>(behavior_control(key))->setBinding(value);
        }
        if (saved_values) refresh_behavior_controls(false, {}, keys);
        for (const auto &[cfg_key, value] : inapp) {
            QString saved = config_manager->get_inapp_shortcut(cfg_key);
            if (cfg_key == "inapp_pin_reset_size" && is_inapp_mouse_shortcut(saved)) saved = "";
            inapp_edit(cfg_key)->setText(saved_values ? (is_reserved_inapp_shortcut(saved) ? QString() : saved) : value);
        }
        --batch_editing_;
    };
    // Conflicts already in the saved settings are not this edit's doing and do not hold it back.
    put(true);
    const auto saved_conflicts = mouse_binding_conflicts(this);
    const bool adds_conflict = std::any_of(conflicts.begin(), conflicts.end(), [&saved_conflicts](const auto &conflict) {
        return std::find(saved_conflicts.begin(), saved_conflicts.end(), conflict) == saved_conflicts.end();
    });
    if (!adds_conflict) {
        put(false);
        return;
    }
    for (const auto &[key, value] : bindings) changed.remove(key);
    for (const auto &[cfg_key, value] : inapp) changed.remove("inapp_" + cfg_key);
    show_warning_dialog(this, tr_text("Shortcut Conflict"), mouse_binding_conflict_message(this, conflicts));
}

void SettingsDialog::accept() {
    apply_settings();
    FrostedFramelessDialog::accept();
}

QString SettingsDialog::get_hotkey() const { return hotkey_text(const_cast<SettingsDialog *>(this), "hotkey_input"); }

void SettingsDialog::update_hotkey(const QString &new_hotkey) { set_text(attr_widget("hotkey_input"), new_hotkey); }

void SettingsDialog::refresh_latest_log_label() { jietuba::refresh_latest_log_label(this); }

void SettingsDialog::apply_dialog_stylesheet() {
    const auto &tokens = get_ui_theme()->tokens();
    const QString sheet = QString(R"(
            #SettingsDialog {
                background: transparent;
                border: none;
            }
            QWidget#SettingsLeftPanel {
                /* The sidebar sits on the window background, not as a block of its own. */
                background-color: transparent;
                border: none;
                border-radius: 12px;
            }
            QWidget#SettingsRightArea {
                /* The setting groups are the cards; the page sits on the window background. */
                background: transparent;
                border: none;
            }
            QLabel {
                color: %1;
            }
            QStackedWidget {
                background: transparent;
            }
        )")
                              .arg(tokens.fg) +
                          scrollbar_qss(this) + R"(
            QScrollBar::handle:vertical:disabled { background: transparent; }
        )";
    // Runs on every show; an unchanged sheet is not set again, which would restyle every control.
    if (sheet != styleSheet()) setStyleSheet(sheet);
}

void SettingsDialog::on_ui_theme_changed() {
    apply_titlebar_layout();
    apply_dialog_stylesheet();
    refresh_theme_widget_styles(this);
    content_title_->setStyleSheet(theme_text_style(28, true, QString("font-family: %1; padding: 0 0 %2px 0;").arg(FONT_FAMILY).arg(dialog_scaled(2))));
    update();
}

void SettingsDialog::resizeEvent(QResizeEvent *event) {
    FrostedFramelessDialog::resizeEvent(event);
    if (titleBar()) titleBar()->resize(width(), titleBar()->height());
}

void SettingsDialog::paintEvent(QPaintEvent *) {
    paint_layered_background(this, frosted_corner_radius_, right_area_ ? right_area_->geometry() : QRect(), dialog_scaled(8));
}

void SettingsDialog::showEvent(QShowEvent *event) {
    // Restored from minimized: the page is shown as it was left; reloading it would relayout every row.
    if (event->spontaneous()) {
        FrostedFramelessDialog::showEvent(event);
        return;
    }
    apply_dialog_stylesheet();
    refresh_external_state();
    refresh_settings();
    settings_snapshot_ = snapshot_settings();
    if (save_timer_) save_timer_->stop();
    FrostedFramelessDialog::showEvent(event);
    apply_taskbar_icon();
    // A page opened before the window was shown would get its width, and its groups the height of
    // their wrapped rows, only now: show() paints at once, before those queued relayouts. Painting
    // waits for them; the translucent window shows nothing until then.
    if (pending_view_) {
        setUpdatesEnabled(false);
        open_view(*std::exchange(pending_view_, std::nullopt));
        QTimer::singleShot(0, this, [this] { setUpdatesEnabled(true); });
    }
}

bool SettingsDialog::event(QEvent *event) {
    if (event->type() == BUILD_EVENT()) {
        if (--work_turns_) QCoreApplication::postEvent(this, new QEvent(BUILD_EVENT()), Qt::LowEventPriority - 1);
        else work_on_pages();
        return true;
    }
    // Taken before the key press: a focused combo box would use it to search its items.
    if (event->type() == QEvent::ShortcutOverride && search_box_ && static_cast<QKeyEvent *>(event)->matches(QKeySequence::Find) &&
        !qobject_cast<KeyChipLineEdit *>(QApplication::focusWidget())) {
        search_box_->edit()->setFocus(Qt::ShortcutFocusReason);
        search_box_->edit()->selectAll();
        event->accept();
        return true;
    }
    return FrostedFramelessDialog::event(event);
}

void SettingsDialog::changeEvent(QEvent *event) {
    FrostedFramelessDialog::changeEvent(event);
    // Back from Windows Settings or Task Manager, where voices or startup apps may have changed.
    if (event->type() == QEvent::ActivationChange && isActiveWindow()) refresh_external_state();
}

void SettingsDialog::refresh_external_state() {
    for (const auto &refresh : external_refreshes_) refresh();
}

void SettingsDialog::adopt_controls(QWidget *root) {
    configure_dialog_controls(*root);
    connect_save_tracking(root);
}

void SettingsDialog::hideEvent(QHideEvent *event) {
    apply_settings();
    // Title bar buttons go back to their normal state when hidden.
    if (titleBar())
        for (auto *button : titleBar()->findChildren<TitleBarButton *>()) {
            button->setDown(false);
            button->update();
        }
    FrostedFramelessDialog::hideEvent(event);
}

// ── Saved state ──

void SettingsDialog::update_snapshot(const QString &name, const QVariant &value) {
    if (settings_snapshot_ && settings_snapshot_->contains(name)) (*settings_snapshot_)[name] = value;
}

QVariantMap SettingsDialog::snapshot_settings() const {
    QVariantMap snap;
    for (const auto &[key, control] : behavior_controls)
        if (control) snap[key] = behavior_value(control);
    // Text.
    for (const auto &name : GLOBAL_HOTKEY_EDIT_ATTRS + QStringList{"save_path_lbl", "path_lbl"})
        if (auto *widget = attr_widget(name)) snap[name] = text_of(widget);
    // Translation credentials by declaration, so every provider's edits count as unsaved.
    if (provider_field_widgets)
        for (const auto &f : provider_fields::all_fields(*translation_registry))
            if (QWidget *widget = provider_field_widgets->value(f.config_key)) snap[f.config_key] = provider_fields::widget_value(f, widget);
    if (has_attr("speech_group")) snap["speech_voice_combos"] = speech_voice_choices(this);
    // Switches.
    for (const char *name : {"ocr_copy_directly_toggle", "barcode_copy_single_toggle", "cross_tool_selection_toggle", "text_always_on_top_toggle", "smart_animation_toggle",
                             "smart_auto_exclude_toggle", "save_toggle", "screenshot_pin_save_toggle", "clipboard_file_reference_toggle", "screenshot_save_original_toggle", "watermark_auto_toggle",
                             "magnifier_enabled_toggle", "magnifier_grid_toggle", "magnifier_selection_toggle", "magnifier_hint_toggle", "ocr_enable_toggle", "ocr_grayscale_toggle",
                             "ocr_upscale_toggle", "split_sentences_toggle", "preserve_formatting_toggle", "translation_auto_close_toggle", "log_toggle", "clipboard_enabled_toggle",
                             "autostart_toggle", "run_as_admin_toggle", "show_main_window_toggle", "auto_update_toggle", "pin_auto_toolbar_toggle", "info_hide_on_drag_toggle",
                             "preload_screenshot_toggle", "preload_toolbar_toggle", "preload_ocr_toggle", "preload_settings_toggle", "preload_clipboard_toggle"})
        if (auto *widget = attr_widget(name)) snap[name] = checked_of(widget);
    // Combos.
    for (const char *name : {"screenshot_format_combo", "png_compression_combo", "pdf_page_size_combo", "save_dialog_style_combo", "shift_line_angle_combo", "ocr_result_position_combo", "translation_provider_combo", "translation_target_combo",
                             "screenshot_translate_mode_combo", "log_level_combo", "language_combo", "cursor_move_combo", "clipboard_pick_combo", "log_retention_combo", "_ui_theme_combo",
                             "_ui_scale_combo", "_dialog_scale_combo", "_selection_border_combo", "_selection_handle_combo", "_selection_handle_size_combo",
                             "_color_picker_style_combo", "smart_mode_combo", "capture_engine_combo"})
        if (auto *combo = attr<QComboBox>(name)) snap[name] = combo->currentIndex();
    // The OCR list reorders as models are downloaded or deleted, so it compares by the item's value.
    if (auto *combo = attr<QComboBox>("ocr_engine_combo")) snap["ocr_engine_combo"] = ocr_selection(combo);
    // Numbers.
    for (const char *name : {"clipboard_history_limit_spin", "ignore_top_pixels_spinbox", "ocr_scale_spinbox"}) {
        if (auto *spin = attr<QSpinBox>(name)) snap[name] = spin->value();
        else if (auto *double_spin = attr<QDoubleSpinBox>(name)) snap[name] = double_spin->value();
    }
    if (auto *slider = attr<ValueSlider>("screenshot_quality_slider")) snap["screenshot_quality_slider"] = slider->value();
    // In-app shortcuts.
    for (const auto &[cfg_key, edit] : inapp_edits) snap["inapp_" + cfg_key] = edit->text();
    // Colours.
    if (appearance_theme_color) snap["theme_color"] = appearance_theme_color->name();
    if (appearance_mask_color) snap["mask_color"] = appearance_mask_color->name();
    if (save_filename_patterns) snap["save_filename_patterns"] = *save_filename_patterns;
    for (const auto &[key, folder] : save_folders) snap[key] = folder;
    if (smart_selection_excluded_programs) snap["smart_selection_excluded_programs"] = *smart_selection_excluded_programs;
    // Colour formats are edited in their own window, with no control to read.
    if (magnifier_color_formats) {
        QVariantList formats;
        for (const auto &fmt : *magnifier_color_formats) formats.append(QVariantList{fmt.name, fmt.template_string, fmt.enabled});
        snap["magnifier_color_formats"] = formats;
    }
    if (has_attr("clipboard_separator_combo")) snap["clipboard_separator"] = clipboard_separator_value(this);
    if (auto *editor = attr<TrayMenuEditor>("tray_menu_editor")) snap["tray_menu_editor"] = tray_layout::serialize(editor->entries());
    if (clipboard_special_paste_entries) {
        QVariantList entries;
        for (const auto &[key, enabled] : *clipboard_special_paste_entries) entries.append(QVariant(QVariantList{key, enabled}));
        snap["clipboard_special_paste_entries"] = entries;
    }
    for (const char *name : {"_clip_font_combo", "_clip_opacity_combo"})
        if (auto *combo = attr<QComboBox>(name)) snap[name] = combo->currentData();
    if (clip_theme_name) snap["_clip_theme_name"] = *clip_theme_name;
    return snap;
}

bool SettingsDialog::has_unsaved_changes() const {
    if (!settings_snapshot_) return false;
    return snapshot_settings() != *settings_snapshot_;
}

void SettingsDialog::closeEvent(QCloseEvent *event) {
    apply_settings();
    event->accept();
}

SettingsDialog::ViewState SettingsDialog::view_state() const {
    ViewState state;
    state.stack_index = content_stack->currentIndex();
    state.route_key = current_route_;
    if (auto *scroll = qobject_cast<QScrollArea *>(content_stack->currentWidget())) state.scroll = scroll->verticalScrollBar()->value();
    if (isVisible()) state.position = pos();
    return state;
}

void SettingsDialog::restore_view_state(const ViewState &state) {
    if (state.position) move(*state.position);
    if (isVisible()) open_view(state);
    else pending_view_ = state;
}

void SettingsDialog::open_view(const ViewState &state) {
    if (state.stack_index == 7) open_developer_page();
    else on_nav_changed(state.stack_index, state.route_key);
    // The page lays out once shown.
    QPointer<QScrollArea> scroll(qobject_cast<QScrollArea *>(content_stack->currentWidget()));
    const int value = state.scroll;
    QTimer::singleShot(0, this, [scroll, value] {
        if (scroll) scroll->verticalScrollBar()->setValue(value);
    });
}

void SettingsDialog::apply_taskbar_icon() {
    const QString icon_path = ResourceManager::get_resource_path(QString::fromUtf8("svg/托盘.svg"));
    if (!QFileInfo::exists(icon_path)) return;
    QPixmap pix(32, 32);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    QIcon(icon_path).paint(&painter, 0, 0, 32, 32);
    painter.end();
#ifdef Q_OS_WIN
    // The previous icon is released once the window holds the new one.
    static HICON current = nullptr;
    HICON hicon = pix.toImage().toHICON();
    if (!hicon) return;
    const auto hwnd = reinterpret_cast<HWND>(winId());
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hicon));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hicon));
    if (current) DestroyIcon(current);
    current = hicon;
#else
    setWindowIcon(QIcon(pix));
#endif
}

// ── Refresh ──

void SettingsDialog::refresh_behavior_controls(bool defaults, const QString &prefix, const std::optional<std::set<QString>> &keys) {
    for (const auto &[key, control] : behavior_controls) {
        if (!control) continue;
        if (keys && !keys->count(key)) continue;
        if (!keys && !key.startsWith(prefix)) continue;
        const QVariant default_value = config_manager->app_defaults().value(key);
        QVariant value;
        if (defaults) value = default_value;
        else if (key.startsWith("mouse_capture_")) value = get_capture_mouse_binding(config_manager, key.mid(QString("mouse_capture_").size()));
        else if (key.startsWith("mouse_pin_")) value = get_pin_mouse_binding(config_manager, key.mid(QString("mouse_pin_").size()));
        else value = config_manager->get_app_setting(key, default_value);
        if (auto *editor = qobject_cast<MouseBindingEditor *>(control)) {
            editor->setBinding(value.toString());
        } else if (auto *combo = qobject_cast<QComboBox *>(control)) {
            const int index = combo->findData(value);
            combo->setCurrentIndex(index >= 0 ? index : combo->findData(default_value));
        } else {
            set_checked(control, value.toBool());
        }
    }
}

void SettingsDialog::refresh_settings() {
    BatchEdit batch(batch_editing_);
    refresh_behavior_controls();
    refresh_screen_annotation_hotkey();
    for (const auto &[function, edits] : global_hotkey_edit_rows(this)) {
        if (std::all_of(edits.begin(), edits.end(), [](HotkeyEdit *edit) { return !edit; })) continue;
        const auto values = config_manager->get_global_hotkeys(function);
        for (int slot = 0; slot < static_cast<int>(edits.size()); ++slot)
            if (edits[slot]) edits[slot]->setText(values[slot]);
    }

    // In-app shortcuts.
    for (const auto &[cfg_key, edit] : inapp_edits) {
        QString value = config_manager->get_inapp_shortcut(cfg_key);
        if (cfg_key == "inapp_pin_reset_size" && is_inapp_mouse_shortcut(value)) value = "";
        edit->setText(is_reserved_inapp_shortcut(value) ? QString() : value);
    }
    select_data(attr<QComboBox>("cursor_move_combo"), config_manager->get_inapp_cursor_move_mode());
    select_data(attr<QComboBox>("clipboard_pick_combo"), config_manager->get_inapp_clipboard_pick_mode());
    if (auto *combo = attr<QComboBox>("capture_engine_combo")) combo->setCurrentIndex(CAPTURE_ENGINE_CHOICES.indexOf(config_manager->get_capture_engine()));

    if (auto *spin = attr<QSpinBox>("ignore_top_pixels_spinbox")) spin->setValue(static_cast<int>(config_manager->get_long_stitch_ignore_top_pixels()));
    if (auto *combo = attr<QComboBox>("smart_mode_combo")) combo->setCurrentIndex(SMART_SELECTION_MODES.indexOf(config_manager->get_smart_selection_mode()));
    if (auto *toggle = attr_widget("smart_animation_toggle")) set_checked(toggle, config_manager->get_smart_selection_animation());
    if (auto *toggle = attr_widget("smart_auto_exclude_toggle")) set_checked(toggle, config_manager->get_smart_selection_auto_exclude());
    if (smart_selection_excluded_programs) smart_selection_excluded_programs = config_manager->get_smart_selection_excluded_programs();
    if (auto *toggle = attr_widget("ocr_copy_directly_toggle")) set_checked(toggle, config_manager->get_ocr_copy_directly_enabled());
    if (auto *toggle = attr_widget("barcode_copy_single_toggle")) set_checked(toggle, config_manager->get_barcode_copy_single_enabled());
    if (auto *toggle = attr_widget("cross_tool_selection_toggle")) set_checked(toggle, config_manager->get_cross_tool_selection_enabled());
    if (auto *combo = attr<QComboBox>("shift_line_angle_combo")) combo->setCurrentIndex(SHIFT_LINE_ANGLES.indexOf(config_manager->get_shift_line_angle()));
    if (auto *toggle = attr_widget("text_always_on_top_toggle")) set_checked(toggle, config_manager->get_text_always_on_top_enabled());

    if (auto *toggle = attr_widget("save_toggle")) set_checked(toggle, config_manager->get_screenshot_save_enabled());
    if (auto *toggle = attr_widget("screenshot_pin_save_toggle")) set_checked(toggle, config_manager->get_screenshot_pin_save_enabled());
    if (auto *toggle = attr_widget("screenshot_save_original_toggle")) set_checked(toggle, config_manager->get_screenshot_save_original_enabled());
    if (auto *toggle = attr_widget("clipboard_file_reference_toggle")) set_checked(toggle, config_manager->get_clipboard_file_reference_enabled());
    if (auto *toggle = attr_widget("watermark_auto_toggle")) set_checked(toggle, config_manager->get_screenshot_watermark_auto());
    if (auto *label = attr_widget("save_path_lbl")) set_text(label, config_manager->get_screenshot_save_path());
    if (auto *combo = attr<QComboBox>("screenshot_format_combo"))
        combo->setCurrentIndex(std::max<int>(0, QStringList{"PNG", "JPG", "BMP", "WEBP", "PDF"}.indexOf(config_manager->get_screenshot_format().toUpper())));
    select_data(attr<QComboBox>("save_dialog_style_combo"), config_manager->get_save_dialog_style());
    if (auto *slider = attr<ValueSlider>("screenshot_quality_slider")) slider->setValue(std::clamp(config_manager->get_screenshot_quality(), 1, 100));
    select_data(attr<QComboBox>("png_compression_combo"), config_manager->get_png_compression());
    select_data(attr<QComboBox>("pdf_page_size_combo"), config_manager->get_pdf_page_size());
    if (has_attr("upload_group")) refresh_upload_group(this);
    for (const auto &[attr_name, key] : {std::make_pair("magnifier_enabled_toggle", "magnifier_enabled"), std::make_pair("magnifier_grid_toggle", "magnifier_grid"),
                                         std::make_pair("magnifier_selection_toggle", "magnifier_selection"), std::make_pair("magnifier_hint_toggle", "magnifier_hint")})
        if (auto *toggle = attr_widget(attr_name)) set_checked(toggle, config_manager->get_app_setting(key).toBool());
    if (save_filename_patterns) save_filename_patterns = file_names::load(*config_manager);
    for (auto &[key, folder] : save_folders) folder = config_manager->get_app_setting(key).toString();
    show_save_choices(this);
    if (magnifier_color_formats) magnifier_color_formats = color_formats::load(config_manager);
    if (auto *editor = attr<TrayMenuEditor>("tray_menu_editor")) editor->set_entries(tray_layout::load(*config_manager));
    if (auto *toggle = attr_widget("ocr_enable_toggle")) set_checked(toggle, config_manager->get_ocr_enabled());
    fill_ocr_engines(this, config_manager->get_ocr_engine(), config_manager->get_ppocr_model());
    select_data(attr<QComboBox>("ocr_result_position_combo"), config_manager->get_ocr_result_position());

    select_data(attr<QComboBox>("translation_provider_combo"), config_manager->get_translation_provider());
    // Every provider's credentials and switches reload from the declarations.
    if (provider_field_widgets) provider_fields::load_into(config_manager, provider_fields::all_fields(*translation_registry), *provider_field_widgets);
    select_data(attr<QComboBox>("translation_target_combo"), config_manager->get_saved_translation_target_lang());
    select_data(attr<QComboBox>("screenshot_translate_mode_combo"), config_manager->get_screenshot_translate_mode());
    if (auto *toggle = attr_widget("split_sentences_toggle")) set_checked(toggle, config_manager->get_translation_split_sentences());
    if (auto *toggle = attr_widget("preserve_formatting_toggle")) set_checked(toggle, config_manager->get_translation_preserve_formatting());
    if (auto *toggle = attr_widget("translation_auto_close_toggle")) set_checked(toggle, config_manager->get_translation_popup_auto_close());
    select_speech_voices(this, config_manager->get_speech_voices());

    if (auto *toggle = attr_widget("log_toggle")) set_checked(toggle, config_manager->get_log_enabled());
    if (auto *combo = attr<QComboBox>("log_level_combo")) combo->setCurrentText(config_manager->get_log_level());
    if (auto *combo = attr<QComboBox>("log_retention_combo")) {
        int index = combo->findData(config_manager->get_log_retention_days());
        if (index < 0) index = combo->findData(7);
        if (index >= 0) combo->setCurrentIndex(index);
    }
    if (auto *label = attr_widget("path_lbl")) set_text(label, config_manager->get_log_dir());

    if (auto *toggle = attr_widget("clipboard_enabled_toggle")) set_checked(toggle, config_manager->get_clipboard_enabled());
    if (auto *spin = attr<QSpinBox>("clipboard_history_limit_spin")) spin->setValue(static_cast<int>(config_manager->get_clipboard_history_limit()));
    select_clipboard_separator(this, config_manager->get_clipboard_multi_paste_separator());
    if (clipboard_special_paste_entries) clipboard_special_paste_entries = special_paste::load(config_manager);

    // The Store build's switch follows Windows, not the settings.
    if (auto *toggle = attr_widget("autostart_toggle"); toggle && !uses_startup_task()) set_checked(toggle, config_manager->get_autostart_enabled());
    if (auto *toggle = attr_widget("run_as_admin_toggle")) set_checked(toggle, config_manager->get_run_as_admin());
    if (auto *toggle = attr_widget("show_main_window_toggle")) set_checked(toggle, config_manager->get_show_main_window());
    if (auto *toggle = attr_widget("auto_update_toggle")) set_checked(toggle, config_manager->get_auto_update());
    if (auto *toggle = attr_widget("pin_auto_toolbar_toggle")) set_checked(toggle, config_manager->get_pin_auto_toolbar());
    select_data(attr<QComboBox>("language_combo"), config_manager->get_language("ja"));

    // Preload switches (defaults from the app defaults).
    for (const char *key : {"preload_screenshot", "preload_toolbar", "preload_ocr", "preload_settings", "preload_clipboard"})
        if (auto *toggle = attr_widget(QString(key) + "_toggle")) set_checked(toggle, config_manager->get_app_setting(key).toBool());
    if (auto *toggle = attr_widget("info_hide_on_drag_toggle")) set_checked(toggle, config_manager->get_screenshot_info_hide_on_drag());

    // Clipboard appearance: also shows what was changed in the clipboard window itself.
    if (auto *button = attr_widget("_clip_theme_btn")) {
        clip_theme_name = config_manager->get_clipboard_theme();
        apply_clip_theme_btn_style(button, *clip_theme_name);
    }
    if (auto *combo = attr<QComboBox>("_clip_font_combo"); combo && combo->findData(config_manager->get_clipboard_font_size()) >= 0)
        combo->setCurrentIndex(combo->findData(config_manager->get_clipboard_font_size()));
    if (auto *combo = attr<QComboBox>("_clip_opacity_combo"); combo && combo->findData(config_manager->get_clipboard_window_opacity()) >= 0)
        combo->setCurrentIndex(combo->findData(config_manager->get_clipboard_window_opacity()));
    select_data(attr<QComboBox>("_color_picker_style_combo"), config_manager->get_color_picker_style());

    refresh_appearance_controls(&SettingsDialog::runtime_appearance);
}

QVariant SettingsDialog::runtime_appearance(const QString &key) {
    if (key == "ui_theme_mode") return ui_theme_mode_value(get_ui_theme()->mode());
    if (key == "ui_scale_percent") return get_ui_scale().percent();
    if (key == "dialog_scale_percent") return get_dialog_scale().percent();
    auto &theme = get_theme();
    if (key == "theme_color") return theme.theme_color();
    if (key == "mask_color") return theme.mask_color();
    if (key == "selection_border_width") return theme.selection_border_width();
    if (key == "selection_handle_style") return theme.selection_handle_style();
    if (key == "selection_handle_size") return theme.selection_handle_size();
    return {};
}

std::function<QVariant(const QString &)> SettingsDialog::configured_appearance(ToolSettingsManager *config) {
    return [config](const QString &key) -> QVariant {
        if (key == "ui_theme_mode") return ui_theme_mode_value(coerce_ui_theme_mode(config->get_ui_theme_mode()));
        if (key == "ui_scale_percent" || key == "dialog_scale_percent") return UIScaleManager::normalize_percent(config->get_app_setting(key));
        if (key == "theme_color") {
            const QColor color(config->get_app_setting(key).toString());
            return color.isValid() ? color : QColor(config->app_defaults().value(key).toString());
        }
        if (key == "mask_color")
            return QColor(config->get_mask_color_r(), config->get_mask_color_g(), config->get_mask_color_b());
        if (key == "selection_border_width") return ThemeManager::clamp_border_width(config->get_app_setting(key));
        return config->get_app_setting(key);
    };
}

void SettingsDialog::refresh_appearance_controls(const std::function<QVariant(const QString &)> &value_of) {
    for (const auto &[attr_name, key] : {std::make_pair("_ui_theme_combo", "ui_theme_mode"), std::make_pair("_ui_scale_combo", "ui_scale_percent"),
                                         std::make_pair("_dialog_scale_combo", "dialog_scale_percent"), std::make_pair("_selection_border_combo", "selection_border_width"),
                                         std::make_pair("_selection_handle_combo", "selection_handle_style"),
                                         std::make_pair("_selection_handle_size_combo", "selection_handle_size")})
        select_data(attr<QComboBox>(attr_name), value_of(key));
    if (has_attr("_theme_color_btn")) {
        appearance_theme_color = value_of("theme_color").value<QColor>();
        update_color_btn(attr_widget("_theme_color_btn"), *appearance_theme_color);
    }
    if (has_attr("_mask_color_btn")) {
        const QColor mc = value_of("mask_color").value<QColor>();
        appearance_mask_color = QColor(mc.red(), mc.green(), mc.blue());
        update_color_btn(attr_widget("_mask_color_btn"), *appearance_mask_color);
    }
}

void SettingsDialog::apply_clipboard_appearance() {
    auto *config = config_manager;
    auto *clip_theme = clipboard::get_theme_manager();
    if (clip_theme_name) {
        config->set_clipboard_theme(*clip_theme_name);
        if (clip_theme->get_current_theme().name != *clip_theme_name) clip_theme->set_theme(*clip_theme_name);
    }
    if (auto *combo = attr<QComboBox>("_clip_font_combo"); combo && combo->currentData().isValid()) {
        const qint64 size = combo->currentData().toLongLong();
        if (size != config->get_clipboard_font_size()) {
            config->set_clipboard_font_size(size);
            clip_theme->notify_font_size_changed(static_cast<int>(size));
        }
    }
    if (auto *combo = attr<QComboBox>("_clip_opacity_combo"); combo && combo->currentData().isValid()) {
        const qint64 percent = combo->currentData().toLongLong();
        if (percent != config->get_clipboard_window_opacity()) {
            config->set_clipboard_window_opacity(percent);
            clip_theme->notify_opacity_changed(static_cast<int>(percent));
        }
    }
}

// ── Import ──

void SettingsDialog::load_imported_settings(const QVariantMap &values) {
    auto *config = config_manager;
    // Pages not yet built would later be built from the real configuration and miss the import.
    build_all_pages();
    {
        QTemporaryDir tmp;
        auto preview = settings_transfer::preview_config(config, values, tmp.filePath("import.ini"));
        config_manager = preview.config.get();
        try {
            BatchEdit batch(batch_editing_);
            refresh_settings();
            refresh_appearance_controls(configured_appearance(preview.config.get()));
        } catch (...) {
            config_manager = config;
            throw;
        }
        config_manager = config;
    }
    // The upload targets have no control of their own to fill: the list is read again from what was just written.
    for (const char *key : {"upload_targets", "upload_default_target"}) {
        const QVariant value = values.value(ToolSettingsManager::app_setting_path(key));
        if (value.typeId() == QMetaType::QString) config_manager->set_app_setting(key, value.toString());
    }
    if (has_attr("upload_group")) refresh_upload_group(this);
    // No control shows the toolbar layouts. Absent from the file, or not text (edited by hand):
    // the current layout stays.
    for (const auto &key : toolbar_layout::setting_keys()) {
        const QVariant layout = values.value(ToolSettingsManager::app_setting_path(key));
        if (layout.typeId() == QMetaType::QString) config_manager->set_app_setting(key, layout.toString());
    }
    apply_settings();
}

}
