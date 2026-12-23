#pragma once
#include <QPoint>
#include <QString>
#include <functional>
#include <memory>

namespace jietuba::mac {
// Calls moved and button (left, right or middle) on the GUI thread for the mouse over any program's windows,
// in screen points, until the returned handle is dropped. Watching the mouse needs no permission.
std::shared_ptr<void> watch_pointer(std::function<void(const QPoint &)> moved,
                                    std::function<void(const QString &, bool, const QPoint &)> button);
}
