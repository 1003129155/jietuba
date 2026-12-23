#include "core/i18n.h"
#include "core/input_hub.h"
#include "core/resource_manager.h"
#include "core/shortcut_manager.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/inapp_key_edit.h"
#include "ui/key_chip.h"
#include "app/settings_ui/components.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/group_rows.h"
#include "app/settings_ui/mouse_binding_editor.h"
#include "app/settings_ui/pages.h"
#include "app/settings_ui/search.h"
#include <functional>
#include <map>

namespace jietuba {
namespace {
// Row icons shared with the keyboard page's in-app shortcuts, naming each row's action.
IconSource quick_capture_icon(const QString &action) {
    static const QMap<QString, IconSource> icons{
        {"pin", inapp_icon("inapp_pin")}, {"copy", inapp_icon("inapp_confirm")}, {"copy_pin", inapp_icon("inapp_copy_pin")},
        {"ocr", inapp_icon("inapp_text_recognize")}, {"translate", inapp_icon("inapp_translate")}, {"edit", FluentIcon::Edit},
        {"scan_code", QString::fromUtf8("扫码.svg")},
        {"long_screenshot", QString::fromUtf8("长截图.svg")},
        {"formula_recognize", QStringLiteral("formula.svg")},
    };
    return icons.value(action);
}

IconSource capture_mouse_icon(const QString &action) {
    static const QMap<QString, IconSource> icons{
        {"copy", inapp_icon("inapp_confirm")}, {"pin", inapp_icon("inapp_pin")}, {"save", inapp_icon("inapp_save")},
        {"quick_save", inapp_icon("inapp_quick_save")}, {"close", FluentIcon::Close},
        {"formula_recognize", inapp_icon("inapp_formula_recognize")},
    };
    return icons.value(action);
}

IconSource pin_mouse_icon(const QString &action) {
    // The toolbar's close icon has a red disc; as a tinted row icon the disc and its white
    // cross would merge into one shape, so the plain cross is used.
    static const QMap<QString, IconSource> icons{
        {"zoom", FluentIcon::Search}, {"fine_zoom", FluentIcon::Search}, {"opacity", FluentIcon::Transparent}, {"close", FluentIcon::Close},
        {"reset", inapp_icon("inapp_pin_reset_size")}, {"thumbnail", inapp_icon("inapp_thumbnail")}, {"region", QString::fromUtf8("选择.svg")},
        {"drag_out", FluentIcon::Send}, {"copy_text", inapp_icon("inapp_copy_pin_text")}, {"multi_select", FluentIcon::Check},
    };
    return icons.value(action);
}

IconSource clipboard_mouse_icon(const QString &action) {
    static const QMap<QString, IconSource> icons{{"paste", FluentIcon::Paste}, {"pin", FluentIcon::Pin}, {"quick_edit", FluentIcon::Edit}, {"menu", FluentIcon::Layout}};
    return icons.value(action);
}

// Python str.title(): each run of letters starts upper case.
QString title_case(const QString &text) {
    QString result = text;
    bool start = true;
    for (auto &c : result) {
        if (c.isLetter()) {
            c = start ? c.toUpper() : c.toLower();
            start = false;
        } else {
            start = true;
        }
    }
    return result;
}

const QStringList INAPP_MODIFIERS = {"", "ctrl", "shift", "alt", "ctrl+shift", "ctrl+alt", "shift+alt", "ctrl+shift+alt"};
// Global gestures need a modifier. Win combinations come first: Ctrl / Shift / Alt alone
// plus a drag are common operations and easy to trigger by accident.
#ifdef Q_OS_MACOS
// Control and Option lead: Control alone with the left button is the right click.
const QStringList GLOBAL_MODIFIERS = {"", "alt+win", "win", "ctrl+win", "shift+win", "ctrl+alt", "ctrl+shift", "shift+alt", "ctrl", "shift", "alt"};
#else
const QStringList GLOBAL_MODIFIERS = {"", "win", "ctrl+win", "shift+win", "alt+win", "ctrl+alt", "ctrl+shift", "shift+alt", "ctrl", "shift", "alt"};
#endif

QString modifier_label(const QString &value) {
#ifdef Q_OS_MACOS
    return format_shortcut_text(value);
#else
    return title_case(value);
#endif
}

using Gestures = std::vector<std::pair<QString, const char *>>;
const std::map<QString, Gestures> &MOUSE_GESTURES() {
    static const std::map<QString, Gestures> gestures{
        {"wheel", {{"wheel", "Mouse Wheel"}}},
        {"drag", {{"dragleft", "Left Drag"}, {"dragmiddle", "Middle Drag"}, {"dragright", "Right Drag"}}},
        {"click",
         {{"left", "Left Click"},
          {"middle", "Middle Click"},
          {"right", "Right Click"},
          {"doubleleft", "Left Double-click"},
          {"doublemiddle", "Middle Double-click"},
          {"doubleright", "Right Double-click"}}},
        // The capture canvas's left click does selection and annotation, so it is not offered;
        // right has no double click, or a single click would wait for the double-click timeout.
        {"capture", {{"middle", "Middle Click"}, {"right", "Right Click"}, {"doubleleft", "Left Double-click"}}},
        {"global",
         {{"dragleft", "Left Drag"},
          {"dragmiddle", "Middle Drag"},
          {"dragright", "Right Drag"},
          {"dragx1", "Back Button Drag"},
          {"dragx2", "Forward Button Drag"}}},
    };
    return gestures;
}

const char *gesture_label(const QString &value) {
    for (const auto &[kind, gestures] : MOUSE_GESTURES())
        for (const auto &[gesture, label] : gestures)
            if (gesture == value) return label;
    return nullptr;
}

// The row card of an action: icon, title and the binding editor.
void add_mouse_row(SettingsDialog *dialog, SettingsCardGroup *group, const MouseAction &action, const QString &key_prefix,
                   IconSource (*action_icons)(const QString &), QString (*binding_getter)(const ToolSettingsManager *, const QString &)) {
    auto *card = new WhiteCard(group);
    auto *row = card_row_layout(card);
    const auto icon = action_icons(action.key);
    row->addWidget(new IconBadge(std::holds_alternative<std::monostate>(icon) ? icon : icon_ref(icon), QString(), card, 20, 20, false));
    auto *label = row_label(card, dialog->tr_text(action.label));
    label->setWordWrap(true);
    row->addWidget(label, 1);
    auto *editor = new MouseBindingEditor(action.kind, card);
    editor->setFixedWidth(dialog_scaled(320));
    editor->setBinding(binding_getter(dialog->config_manager, action.key));
    // The long screenshot window takes these from the programs under it, as the global gestures do.
    if (key_prefix == "mouse_long_") editor->ask_permission_when_bound();
    dialog->behavior_controls.emplace_back(key_prefix + action.key, editor);
    row->addWidget(editor);
    group->addSettingCard(card);
}


QString normalized_mouse_binding(const QString &binding) {
    QStringList parts;
    for (const auto &part : binding.toLower().split('+'))
        if (!part.isEmpty()) parts.append(part == "mousemiddle" ? "middle" : part);
    return parts.join("+");
}

// A mouse binding as the settings page names it.
QString mouse_binding_text(SettingsDialog *dialog, const QString &binding) {
    QStringList parts = normalized_mouse_binding(binding).split('+');
    const QString gesture = parts.takeLast();
    const QString modifier_text = format_shortcut_text(parts.join("+"));
    const char *label = gesture_label(gesture);
    const QString gesture_text = label ? dialog->tr_text(label) : dialog->tr_text(gesture.toUtf8().constData());
    return modifier_text.isEmpty() ? gesture_text : modifier_text + " + " + gesture_text;
}
}

MouseBindingEditor::MouseBindingEditor(const QString &kind, QWidget *parent) : QWidget(parent), modifier_required_(kind == "global") {
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(dialog_scaled(8));
    modifiers = new ComboBox(this);
    for (const auto &value : kind == "global" ? GLOBAL_MODIFIERS : INAPP_MODIFIERS) {
        const QString label = !value.isEmpty() ? modifier_label(value) : (kind == "global" ? QString::fromUtf8("—") : settings_tr("No Modifier"));
        modifiers->addItem(label, value);
    }
    gesture = new ComboBox(this);
    gesture->addItem(settings_tr("No Action"), QString());
    for (const auto &[value, label] : MOUSE_GESTURES().at(kind)) gesture->addItem(settings_tr(label), value);
    auto *plus = new QLabel("+", this);
    plus->setAlignment(Qt::AlignCenter);
    apply_theme_text_style(plus, 14, false, {}, true);
    // Both sides share the spare width, so the plus sign sits in the same column on every row.
    layout->addWidget(modifiers, 1);
    layout->addWidget(plus);
    layout->addWidget(gesture, 1);
    if (modifier_required_) {
        connect(gesture, &QComboBox::currentIndexChanged, this, &MouseBindingEditor::pair_modifiers);
        connect(modifiers, &QComboBox::currentIndexChanged, this, &MouseBindingEditor::pair_gesture);
        ask_permission_when_bound();
    }
}

void MouseBindingEditor::ask_permission_when_bound() {
    // activated: the user's own choices only, never a saved binding being shown.
    for (auto *combo : {modifiers, gesture})
        connect(combo, &QComboBox::activated, this, [this] {
            if (!gesture->currentData().toString().isEmpty()) ensure_input_permission();
        });
}

void MouseBindingEditor::pair_modifiers() {
    const int index = gesture->currentData().toString().isEmpty() ? 0 : 1;
    if (modifiers->currentData().toString().isEmpty() != (index == 0)) modifiers->setCurrentIndex(index);
    pair_gesture();
}

void MouseBindingEditor::pair_gesture() {
    if (modifiers->currentData().toString().isEmpty() && gesture->currentIndex()) gesture->setCurrentIndex(0);
#ifdef Q_OS_MACOS
    if (modifiers->currentData().toString() == "win" && gesture->currentData().toString() == "dragleft") modifiers->setCurrentIndex(modifiers->findData("alt+win"));
#endif
}

QString MouseBindingEditor::currentData() const {
    const QString gesture_value = gesture->currentData().toString();
    const QString modifier_value = modifiers->currentData().toString();
    return !gesture_value.isEmpty() && !modifier_value.isEmpty() ? modifier_value + "+" + gesture_value : gesture_value;
}

void MouseBindingEditor::setBinding(const QString &binding) {
    const QStringList parts = binding.toLower().split('+');
    const QStringList held = parts.mid(0, parts.size() - 1);
    QStringList ordered;
    for (const auto &key : QUICK_CAPTURE_MODIFIERS)
        if (held.contains(key)) ordered.append(key);
    int modifier_index = modifiers->findData(ordered.join("+"));
    int gesture_index = gesture->findData(parts.last());
    // Spellings missing from the options show as unset, never as another gesture.
    if (modifier_index < 0 || gesture_index < 0 || (modifier_required_ && (modifier_index != 0) != (gesture_index != 0))) modifier_index = gesture_index = 0;
    modifiers->setCurrentIndex(modifier_index);
    gesture->setCurrentIndex(gesture_index);
}

PageBuild create_mouse_page(SettingsDialog *dialog) {
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));
    struct Window {
        const char *title;
        const std::vector<MouseAction> &actions;
        QString prefix;
        IconSource (*icons)(const QString &);
        QString (*getter)(const ToolSettingsManager *, const QString &);
        bool pin;
    };
    const std::vector<Window> windows{
        // Its own entry, not the tray's: the group title is also a navigation item, which needs a shorter Japanese name.
        {"Global Mouse Shortcuts", QUICK_CAPTURE_ACTIONS(), "quick_capture_", quick_capture_icon, get_quick_capture_binding, false},
        {"Screenshot Window", CAPTURE_MOUSE_ACTIONS(), "mouse_capture_", capture_mouse_icon, get_capture_mouse_binding, false},
        {"Long Screenshot Window", LONG_SCREENSHOT_MOUSE_ACTIONS(), "mouse_long_", capture_mouse_icon, get_long_screenshot_mouse_binding, false},
        {"Pinned Window", PIN_MOUSE_ACTIONS(), "mouse_pin_", pin_mouse_icon, get_pin_mouse_binding, true},
        {"Clipboard Window", CLIPBOARD_MOUSE_ACTIONS(), "mouse_clipboard_", clipboard_mouse_icon, get_clipboard_mouse_binding, false},
    };
    for (const auto &window : windows) {
        auto *group = new SettingsCardGroup(i18n_tr(window.title, "ShortcutTabs"), view);
        for (const auto &action : window.actions) {
            add_mouse_row(dialog, group, action, window.prefix, window.icons, window.getter);
            co_await next_piece;
        }
        // The pin page's "Edit" button scrolls to this group.
        if (window.pin) dialog->set_attr("mouse_pin_group", group);
        layout->addWidget(group);
        co_await next_piece;
    }
    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}

std::vector<std::tuple<QString, QString, QStringList>> mouse_binding_conflicts(SettingsDialog *dialog) {
    std::vector<std::tuple<QString, QString, QStringList>> conflicts;
    struct Domain {
        QString prefix;
        QString inapp_group;
        const char *context_source;
        const std::vector<MouseAction> &actions;
    };
    const std::vector<Domain> domains{
        {"quick_capture_", "", "Global Mouse Shortcuts", QUICK_CAPTURE_ACTIONS()},
        {"mouse_capture_", "screenshot", "Screenshot Shortcuts", CAPTURE_MOUSE_ACTIONS()},
        {"mouse_long_", "long_screenshot", "Long Screenshot Shortcuts", LONG_SCREENSHOT_MOUSE_ACTIONS()},
        {"mouse_pin_", "pin", "Pin Shortcuts", PIN_MOUSE_ACTIONS()},
        {"mouse_clipboard_", "clipboard", "Clipboard Shortcuts", CLIPBOARD_MOUSE_ACTIONS()},
    };
    for (const auto &domain : domains) {
        // Bindings in first-seen order, with their owners in the page's row order.
        std::vector<std::pair<QString, QStringList>> owners_by_binding;
        const auto owners_of = [&owners_by_binding](const QString &binding) -> QStringList & {
            for (auto &entry : owners_by_binding)
                if (entry.first == binding) return entry.second;
            owners_by_binding.emplace_back(binding, QStringList());
            return owners_by_binding.back().second;
        };
        for (const auto &action : domain.actions) {
            auto *control = qobject_cast<MouseBindingEditor *>(dialog->behavior_control(domain.prefix + action.key));
            if (!control) continue;
            const QString binding = normalized_mouse_binding(control->currentData());
            if (binding.isEmpty()) continue;
            owners_of(binding).append(QString("%1 (%2)").arg(dialog->tr_text(action.label), dialog->tr_text("Mouse Shortcuts")));
        }
        for (const auto &[key, edit] : dialog->inapp_edits) {
            // The global domain has no in-app group (None in the reference), so nothing joins it.
            if (domain.inapp_group.isEmpty() || dialog->inapp_groups.value(key) != domain.inapp_group) continue;
            const QString raw_binding = edit->text();
            const QString binding = normalized_mouse_binding(raw_binding);
            if (is_inapp_mouse_shortcut(raw_binding) && !binding.isEmpty())
                owners_of(binding).append(QString("%1 (%2)").arg(inapp_label(dialog, key), dialog->tr_text("In-App Shortcuts")));
        }
        for (const auto &[binding, owners] : owners_by_binding) {
            if (owners.size() > 1) conflicts.emplace_back(dialog->tr_text(domain.context_source), mouse_binding_text(dialog, binding), owners);
        }
    }
    return conflicts;
}

QString mouse_binding_conflict_message(SettingsDialog *dialog, const std::optional<std::vector<std::tuple<QString, QString, QStringList>>> &given) {
    const auto conflicts = given ? *given : mouse_binding_conflicts(dialog);
    QStringList lines{dialog->tr_text("The following shortcuts conflict:"), ""};
    for (const auto &[context, binding, owners] : conflicts) lines.append(QString::fromUtf8("• %1 · %2: %3").arg(context, binding, owners.join(" / ")));
    lines.append("");
    lines.append(dialog->tr_text("The new shortcut was not saved."));
    return lines.join("\n");
}
}
