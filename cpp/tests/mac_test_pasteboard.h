#pragma once
#include <QByteArray>
#include <QSize>
#include <QString>
#include <QStringList>

// The system pasteboard, read by the tests: under the offscreen platform QClipboard is a private one.
namespace mac_test {
QString pasteboard_text();
// The pixel size of the image on it; empty without one.
QSize pasteboard_image_size();
QStringList pasteboard_files();
void clear_pasteboard();
// Text plus one more type holding data.
bool write_text_with_type(const QString &text, const char *type, const QByteArray &data);
}
