#include "ocr/dylib_version.h"
#include <QByteArray>
#include <QtEndian>

namespace jietuba {
namespace {
constexpr quint32 FAT_MAGIC = 0xcafebabe;   // big-endian header
constexpr quint32 MACHO_MAGIC_64 = 0xfeedfacf;
constexpr quint32 CPU_ARM64 = 0x0100000c;
constexpr quint32 ID_DYLIB = 0xd;

QByteArray read_at(QIODevice &file, qint64 offset, qint64 size) {
    if (!file.seek(offset)) return {};
    const QByteArray bytes = file.read(size);
    return bytes.size() == size ? bytes : QByteArray();
}

quint32 little(const QByteArray &bytes, qsizetype at) { return qFromLittleEndian<quint32>(bytes.constData() + at); }
quint32 big(const QByteArray &bytes, qsizetype at) { return qFromBigEndian<quint32>(bytes.constData() + at); }

// Where the arm64 slice of a universal file starts; 0 for a thin one, -1 when it has no arm64 slice.
qint64 arm64_offset(QIODevice &file) {
    const QByteArray header = read_at(file, 0, 8);
    if (header.isEmpty() || big(header, 0) != FAT_MAGIC) return 0;
    const quint32 count = big(header, 4);
    for (quint32 i = 0; i < count && i < 32; ++i) {
        const QByteArray arch = read_at(file, 8 + 20 * qint64(i), 20);
        if (arch.isEmpty()) break;
        if (big(arch, 0) == CPU_ARM64) return big(arch, 8);
    }
    return -1;
}
}

std::optional<quint32> arm64_dylib_version(QIODevice &file) {
    const qint64 base = arm64_offset(file);
    if (base < 0) return std::nullopt;
    const QByteArray header = read_at(file, base, 32);
    if (header.isEmpty() || little(header, 0) != MACHO_MAGIC_64 || little(header, 4) != CPU_ARM64) return std::nullopt;
    const quint32 count = little(header, 16), size = little(header, 20);
    if (size > 1024 * 1024) return std::nullopt;
    const QByteArray commands = read_at(file, base + 32, size);
    qsizetype at = 0;
    for (quint32 i = 0; i < count && at + 8 <= commands.size(); ++i) {
        const quint32 length = little(commands, at + 4);
        if (length < 8 || at + qsizetype(length) > commands.size()) break;
        // dylib_command: cmd, cmdsize, name, timestamp, current_version, compatibility_version.
        if (little(commands, at) == ID_DYLIB && length >= 24) return little(commands, at + 16);
        at += length;
    }
    return std::nullopt;
}
}
