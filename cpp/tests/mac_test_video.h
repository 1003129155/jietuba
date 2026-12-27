#pragma once
#include <QImage>
#include <QString>
#include <utility>
#include <vector>

namespace mac_test {
// A QuickTime video of one picture, which stands in for a camera.
bool write_video(const QString &path, const QImage &picture, int frames);

// What is in a video file. Times are in 100 ns units.
struct Video {
    qint64 duration = 0;
    std::vector<std::pair<qint64, QImage>> pictures;
    // At 48 kHz.
    qint64 sound_frames = 0;
};
Video read_video(const QString &path);
}
