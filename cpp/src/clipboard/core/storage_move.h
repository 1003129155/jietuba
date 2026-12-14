#pragma once
#include <QString>
#include <functional>

namespace jietuba::clipboard {
struct StorageMoveResult {
    bool committed;
    QString error; // After a commit, only cleanup can fail.
};

// The source must be closed. Activate opens the new database and persists its
// location, leaving it closed on failure. Both callbacks run on the caller's thread.
StorageMoveResult move_storage(const QString &source_db, const QString &target_dir,
                               const std::function<bool(const QString &)> &activate,
                               const std::function<void(qint64, qint64)> &progress = {});
}
