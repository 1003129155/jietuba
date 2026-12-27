#pragma once
#include <QIODevice>
#include <optional>

namespace jietuba {
// The current version (major << 16 | minor << 8 | patch) of the arm64 code in a Mach-O dynamic
// library, thin or universal, read without loading it; nullopt for anything else.
std::optional<quint32> arm64_dylib_version(QIODevice &file);
}
