#pragma once
#include "core/permissions.h"
#include <QString>
#include <QStringList>
#include <functional>

class QDialog;

namespace jietuba {
// The permission as the system's privacy list names it.
QString permission_name(permissions::Kind kind);
// For the user's own click: asks the system where it can still ask, which also puts the program on the
// list, then opens the page with the switch.
void request_permission(permissions::Kind kind);
// One window that says what the permission is for and follows its state. It closes itself once allowed,
// except for screen recording, which works only after the program is opened again. Asking again brings the
// open one forward; asking for another permission replaces it.
QDialog *show_permission_guide(permissions::Kind kind);
// Starts opening the program again after it has ended, then asks it to quit; false when it cannot.
bool reopen_program();
// Arguments for /bin/sh: run "opener -n bundle" once process pid has ended, and nothing if it is still
// there after that many tenths of a second.
QStringList reopen_arguments(qint64 pid, const QString &bundle, const QString &opener, int tenths);
// permissions::ensure shows the guide from now on; quit ends the program for the reopen button.
void install_permission_guide(std::function<void()> quit);
}
