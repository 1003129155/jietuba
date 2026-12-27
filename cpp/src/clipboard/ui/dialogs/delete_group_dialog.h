#pragma once
#include <QtTypes>
#include <optional>

class QWidget;

namespace jietuba::clipboard {
class ClipboardManager;

struct DeleteGroupChoice {
    // The group its items go to; none for the clipboard history.
    std::optional<qint64> move_to;
};
// Asks before a group is deleted and, when it has items and another group takes all of them, where they go.
// None when cancelled.
std::optional<DeleteGroupChoice> ask_delete_group(QWidget *parent, ClipboardManager &manager, qint64 group_id);
}
