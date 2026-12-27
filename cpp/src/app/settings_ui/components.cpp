#include "app/settings_ui/components.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/search.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include "ui/fluent_lite/inputs.h"
#include <QCoreApplication>
#include <QPainter>
#include <QResizeEvent>
#include <QStackedWidget>

namespace jietuba {
namespace {
// The content of a page paints the colour it lies on itself. Not opaque, for the reason given at NavContent.
class PageContent : public QWidget {
public:
    explicit PageContent(QWidget *parent) : QWidget(parent) {
        // The dialog's style sheet would otherwise give it an opaque background.
        set_own_style(this, "background: transparent;");
        connect(get_ui_theme(), &UIThemeManager::theme_changed, this, [this] { update(); });
    }
protected:
    // Blended like the window's own layer: the colours mixed beforehand can come out one step off.
    void paintEvent(QPaintEvent *event) override {
        const auto &tokens = ui_tokens(this);
        QPainter painter(this);
        painter.fillRect(event->rect(), css_color(tokens.page_background));
        painter.fillRect(event->rect(), css_color(tokens.layer));
    }
};
}

ComboBox *choice_combo(SettingsDialog *dialog, SettingCard *card, const QString &key, const std::vector<std::pair<QString, QVariant>> &items,
                       const std::optional<QVariant> &current) {
    auto *config = dialog->config_manager;
    auto *combo = new ComboBox(card->controlContainer);
    for (const auto &[label, value] : items) combo->addItem(label, value);
    int index = combo->findData(current ? *current : config->get_app_setting(key));
    if (index < 0) index = combo->findData(config->app_defaults().value(key));
    combo->setCurrentIndex(std::max(0, index));
    dialog->behavior_controls.emplace_back(key, combo);
    card->addControl(combo);
    return combo;
}

SwitchSettingCard *add_switch_card(SettingsDialog *dialog, SettingsCardGroup *grp, const IconSource &icon, const char *title, const char *desc, const QString &key) {
    auto *card = new SwitchSettingCard(icon, dialog->tr_text(title), desc ? dialog->tr_text(desc) : QString(), grp);
    card->setChecked(dialog->config_manager->get_app_setting(key).toBool());
    dialog->behavior_controls.emplace_back(key, card);
    grp->addSettingCard(card);
    return card;
}

SwitchSettingCard *add_attr_switch_card(SettingsDialog *dialog, SettingsCardGroup *grp, FluentIcon icon, const char *title, const char *desc, bool checked,
                                        const QString &attr, void (ToolSettingsManager::*changed)(bool)) {
    auto *card = new SwitchSettingCard(icon, dialog->tr_text(title), dialog->tr_text(desc), grp);
    card->setChecked(checked);
    dialog->set_attr(attr, card);
    grp->addSettingCard(card);
    // A change made elsewhere moves this card and its saved state only: a pending save neither undoes it nor drops other edits.
    if (changed) QObject::connect(dialog->config_manager, changed, card, [dialog, card, attr](bool on) {
        const QSignalBlocker blocker(card);
        card->setChecked(on);
        dialog->update_snapshot(attr, on);
    });
    return card;
}

ComboBox *add_combo_card(SettingsDialog *dialog, SettingsCardGroup *grp, FluentIcon icon, const char *title, const char *content, const QString &attr,
                         const std::vector<std::pair<QString, QVariant>> &items, const QVariant &current) {
    auto *card = new SettingCard(icon, dialog->tr_text(title), content ? dialog->tr_text(content) : QString(), grp);
    auto *combo = new ComboBox(card->controlContainer);
    for (const auto &[label, value] : items) combo->addItem(label, value);
    combo->setCurrentIndex(std::max(0, combo->findData(current)));
    dialog->set_attr(attr, combo);
    card->addControl(combo);
    grp->addSettingCard(card);
    return combo;
}

std::pair<QScrollArea *, QWidget *> page_scroll_area(SettingsDialog *dialog) {
    auto *area = new QScrollArea(dialog ? dialog->content_stack : nullptr);
    // Keep the card width steady when switching pages. The dialog hides the disabled handle.
    area->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    area->setWidgetResizable(true);
    area->setStyleSheet("QScrollArea { border: none; background: transparent; }");
    auto *content = new PageContent(area->viewport());
    // Laid out at the width the page is shown at, so that the line breaks found then hold.
    if (dialog && dialog->content_stack) {
        area->resize(dialog->content_stack->size());
        QResizeEvent resized(area->size(), QSize());
        QCoreApplication::sendEvent(area, &resized);
        content->resize(area->viewport()->size());
    }
    return {area, content};
}

QLabel *row_label(QWidget *parent, const QString &text) {
    auto *label = new QLabel(text, parent);
    apply_theme_text_style(label, 14, false, "font-weight: 500;");
    mark_search_row(parent, label);
    return label;
}
}
