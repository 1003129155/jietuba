#pragma once
#include <QNativeIpcKey>
#include <QString>

// Naming memory shared with a worker process.
namespace jietuba {
QNativeIpcKey shared_memory_key(const QString &name);
// To be called once both sides are attached or the memory is given up: on macOS it otherwise stays until the system
// restarts. Those attached keep it.
void drop_shared_memory_name(const QString &name);
}
