#include "core/image_files.h"
#include <QFileInfo>

namespace jietuba {
const QStringList &image_file_suffixes() {
    static const QStringList suffixes{"png", "jpg", "jpeg", "webp", "bmp", "gif", "tif", "tiff", "jfif", "jpe", "dib", "ico",
                                      "cur", "svg", "svgz", "pbm", "pgm", "ppm", "wbmp", "xbm", "xpm"};
    return suffixes;
}

bool is_image_file_name(const QString &file) { return image_file_suffixes().contains(QFileInfo(file).suffix().toLower()); }
}
