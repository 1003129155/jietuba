#pragma once
#include <QStringList>

namespace jietuba {
// The image formats this build reads, by extension: lower case, without the dot. Written out rather than asked
// of the image plugins, which costs a first-use delay.
const QStringList &image_file_suffixes();
// By name alone, so thousands of files are sorted at once.
bool is_image_file_name(const QString &file);
}
