#pragma once
#include <QImage>
#include <QString>

namespace mac_test {
// A QuickTime video of one picture, which stands in for a camera.
bool write_video(const QString &path, const QImage &picture, int frames);
}
