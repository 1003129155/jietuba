#pragma once
#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QImage>
#include <functional>

namespace jietuba {
// An uncompressed AVI of one Format_BGR888 picture, which stands in for a camera.
inline QByteArray video_of(const QImage &picture, int frames) {
    QByteArray pixels;
    const int line = (picture.width() * 3 + 3) & ~3;
    for (int y = picture.height() - 1; y >= 0; --y) pixels += QByteArray(reinterpret_cast<const char *>(picture.constScanLine(y)), picture.width() * 3).leftJustified(line, '\0');
    const auto packed = [](const std::function<void(QDataStream &)> &write) {
        QByteArray bytes;
        QDataStream stream(&bytes, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        write(stream);
        return bytes;
    };
    const auto chunk = [&](const char *id, const QByteArray &data) { return QByteArray(id, 4) + packed([&](QDataStream &out) { out << quint32(data.size()); }) + data + QByteArray(data.size() % 2, '\0'); };
    const auto list = [&](const char *id, const QByteArray &data) { return chunk("LIST", QByteArray(id, 4) + data); };
    const quint32 size = quint32(pixels.size()), width = quint32(picture.width()), height = quint32(picture.height()), count = quint32(frames);
    const auto header = packed([&](QDataStream &out) { out << quint32(33333) << size * 30 << quint32(0) << quint32(0x10) << count << quint32(0) << quint32(1) << size << width << height << quint32(0) << quint32(0) << quint32(0) << quint32(0); });
    const auto stream = "vidsDIB " + packed([&](QDataStream &out) { out << quint32(0) << quint32(0) << quint32(0) << quint32(1) << quint32(30) << quint32(0) << count << size << quint32(0xffffffff) << quint32(0) << quint16(0) << quint16(0) << quint16(width) << quint16(height); });
    const auto format = packed([&](QDataStream &out) { out << quint32(40) << width << height << quint16(1) << quint16(24) << quint32(0) << size << quint32(0) << quint32(0) << quint32(0) << quint32(0); });
    QByteArray movie, index;
    for (int i = 0; i < frames; ++i) {
        index += "00db" + packed([&](QDataStream &out) { out << quint32(0x10) << quint32(4 + movie.size()) << size; });
        movie += chunk("00db", pixels);
    }
    return chunk("RIFF", "AVI " + list("hdrl", chunk("avih", header) + list("strl", chunk("strh", stream) + chunk("strf", format))) + list("movi", movie) + chunk("idx1", index));
}
}
