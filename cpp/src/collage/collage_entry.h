#pragma once
#include "collage/collage_document.h"
#include <QDateTime>
#include <QImage>
#include <QList>
#include <QString>

// 各处「加入拼图」入口共用：给图起带来源的名字，打开拼图窗口并把图放进去。
namespace jietuba::collage_entry {

enum class Source { Screenshot, Pin, Clipboard };

// 带来源和时间的名字，如「截图 12:03:45」。
QString image_name(Source source, const QDateTime &when = QDateTime::currentDateTime());
// 打开拼图窗口（没开就新开，开着就提到前面）。
void open_window();
// 打开拼图窗口并加入这些图，按给的顺序；空图跳过。
void add_images(const QList<QImage> &images, Source source);
inline void add_image(const QImage &image, Source source) { add_images({image}, source); }

// 打开拼图窗口并加入剪贴板历史里的这些图，在后台读。
void add_clipboard_items(const QList<qint64> &ids);

// 剪贴板历史里有了新图：窗口开着就刷新它的候选条。
void clipboard_image_recorded();
}
