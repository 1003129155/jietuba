#pragma once
#include "clipboard/ui/group_icon.h"
#include <QString>
#include <QWidget>

// The group icon picker: a tab of line icons, the emoji category tabs, emoji input and the preset grid.
namespace jietuba::clipboard {
class ManageDialog;

// Key of the line icons in the dialog's emoji_group_order and emoji_groups, where they come first.
const QString &LINE_ICON_GROUP();
void create_group_icon_picker(ManageDialog *dialog, const QString &current_icon);
QString emoji_tab_style(bool active, const QWidget *dialog = nullptr);
QString emoji_btn_style(const QWidget *dialog = nullptr);
void switch_emoji_group(ManageDialog *dialog, int group_idx);
// The first character after leading spaces, as a whole grapheme cluster: ❤️, 🧔‍♂️, 👍🏽 and flags
// span several code points.
QString first_icon_cluster(const QString &text);
// Makes this the form's icon, in the preview and, for an emoji, in the input field.
void choose_group_icon(ManageDialog *dialog, const QString &icon);
// Keeps only the first non-space character; an emptied field goes back to the group type's default.
void on_icon_input_changed(ManageDialog *dialog, const QString &text);

// The preview tile of the current group icon.
class IconPreview : public GroupIconLabel {
    Q_OBJECT
public:
    explicit IconPreview(const QString &icon);
    Q_INVOKABLE void _apply_theme();
};
}
