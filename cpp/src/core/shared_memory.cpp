#include "core/shared_memory.h"
#include <QSharedMemory>
#ifndef Q_OS_WIN
#include <QFile>
#include <sys/mman.h>
#endif

namespace jietuba {
#ifdef Q_OS_WIN
QNativeIpcKey shared_memory_key(const QString &name) { return QSharedMemory::legacyNativeKey(name); }
void drop_shared_memory_name(const QString &) {}
#else
// The other type is limited to 4 MB on macOS.
QNativeIpcKey shared_memory_key(const QString &name) { return QSharedMemory::legacyNativeKey(name, QNativeIpcKey::Type::PosixRealtime); }
void drop_shared_memory_name(const QString &name) { shm_unlink(QFile::encodeName(shared_memory_key(name).nativeKey()).constData()); }
#endif
}
