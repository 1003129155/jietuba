#include "clipboard/ui/dialogs/delete_group_dialog.h"
#include "clipboard/core/manager.h"
#include "core/i18n.h"
#include "core/qt_utils.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QPushButton>
#include <QVBoxLayout>

namespace jietuba::clipboard {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "DeleteGroupDialog"); }
}

std::optional<DeleteGroupChoice> ask_delete_group(QWidget *parent, ClipboardManager &manager, qint64 group_id) {
    const auto groups = manager.get_groups();
    const auto contents = manager.group_contents(group_id);
    QString name;
    for (const auto &group : groups)
        if (group.id == group_id) name = group.name;

    GuardedDialog<StandardDialog> guarded(parent, tr_text("Confirm Delete"), QString());
    auto *dialog = guarded.get();
    QString message = tr_text("Are you sure you want to delete \"{name}\"?").replace("{name}", name);
    const qint64 limit = get_tool_settings_manager()->get_clipboard_history_limit();
    const QString loss = limit > 0 && contents.count > limit
                             ? tr_text("The history keeps {n} items at most; older ones in this group will be deleted.").replace("{n}", QString::number(limit))
                             : QString();
    ComboBox *target = nullptr;
    if (contents.count > 0 && contents.accepted_by.isEmpty()) {
        message += "\n" + tr_text("Items in the group will be moved back to clipboard history.");
        if (!loss.isEmpty()) message += "\n" + loss;
    } else if (contents.count > 0) {
        message += "\n" + tr_text("Move its items ({n}) to:").replace("{n}", QString::number(contents.count));
        target = new ComboBox(dialog);
        target->setObjectName("delete_group_target");
        // A long group name is cut short in the box rather than widening the dialog.
        target->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        target->addItem(tr_text("Clipboard History"));
        for (const auto &group : groups)
            if (contents.accepted_by.contains(group.id)) target->addItem(group.name, group.id);
        dialog->content_layout()->addWidget(target);
        if (!loss.isEmpty()) {
            auto *note = new QLabel(loss, dialog);
            note->setObjectName("delete_group_loss");
            note->setWordWrap(true);
            const auto apply_theme = [note] {
                set_own_style(note, QString("color: %1; font: %2px %3; background: transparent;").arg(ui_tokens(note).fg_muted).arg(dialog_scaled(13)).arg(FONT_FAMILY));
            };
            apply_theme();
            QObject::connect(get_ui_theme(), &UIThemeManager::theme_changed, note, apply_theme);
            // The dialog keeps its size when another group is picked.
            auto keep = note->sizePolicy();
            keep.setRetainSizeWhenHidden(true);
            note->setSizePolicy(keep);
            dialog->content_layout()->addWidget(note);
            QObject::connect(target, &QComboBox::currentIndexChanged, note, [note](int index) { note->setVisible(index == 0); });
        }
    }
    // The name is the user's own text.
    dialog->label->setTextFormat(Qt::PlainText);
    dialog->label->setText(message);
    auto *delete_button = dialog->button_box->addButton(tr_text("Delete"), QDialogButtonBox::YesRole);
    auto *cancel_button = dialog->button_box->addButton(tr_text("Cancel"), QDialogButtonBox::NoRole);
    QObject::connect(delete_button, &QPushButton::clicked, dialog, &QDialog::accept);
    QObject::connect(cancel_button, &QPushButton::clicked, dialog, &QDialog::reject);
    configure_dialog_controls(*dialog);
    if (exec_dialog(dialog) != QDialog::Accepted || !guarded) return std::nullopt;
    DeleteGroupChoice choice;
    if (target && target->currentIndex() > 0) choice.move_to = target->currentData().toLongLong();
    return choice;
}
}
