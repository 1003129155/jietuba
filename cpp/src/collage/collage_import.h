#pragma once
#include "collage/collage_document.h"
#include "core/drag_out.h"
#include <QDateTime>
#include <QMimeData>
#include <QStringList>
#include <atomic>
#include <future>

// 把文件、文件夹和剪贴板内容读成拼图的图片。
namespace jietuba::collage {

// 读一张图允许的最大解码内存（按 4 字节一像素算）。Qt 默认只给 256 MB，约 6700 万像素以上的图读不出来；
// 放宽到 1 GB（约 2.7 亿像素），拼图合成最多 2 GB，单张图占一半以内。
constexpr qint64 READ_LIMIT_BYTES = qint64(1024) * 1024 * 1024;
constexpr qint64 READ_LIMIT_PIXELS = READ_LIMIT_BYTES / 4;

// 一张拼图里所有图加起来的上限：和合成能输出的最大画布一样大（2 GB，约 5.3 亿像素）。
// 按像素而不按张数算：截图能放几百张，大照片二十来张就到头。
constexpr qint64 MAX_TOTAL_PIXELS = qint64(2048) * 1024 * 1024 / 4;

enum class ReadFailure { None, Unreadable, TooLarge, NoRoom };
// 按拼图的规则读一张图：按 EXIF 方向转正，统一成 32 位格式，设备像素比归一。读不出来时返回空图，原因写进 failure。
// 超过 room 个像素的不解码，原因是 NoRoom。
QImage read_image_file(const QString &path, ReadFailure *failure = nullptr, qint64 room = MAX_TOTAL_PIXELS);

// 同样的规则解一份已编码的图片数据（剪贴板里的 PNG）。
QImage read_image_bytes(const QByteArray &bytes, ReadFailure *failure = nullptr, qint64 room = MAX_TOTAL_PIXELS);

struct ImportResult {
    QList<NewImage> images;
    // 看扩展名是图片，但读不出来的个数。
    int unreadable = 0;
    // 看扩展名是图片，但像素数超过 READ_LIMIT_PIXELS、没有读的个数。
    int too_large = 0;
    // 拼图已经放满、没有加进来的个数。
    int no_room = 0;
    // 不是图片的文件，按扩展名（如「.txt」）归类，没有扩展名的记空字符串；每类只记一次。
    QStringList unsupported_kinds;
    int unsupported_files = 0;
    bool is_empty() const { return images.isEmpty() && unreadable == 0 && too_large == 0 && no_room == 0 && unsupported_files == 0; }
};

// 「添加图片」对话框的过滤器：图片一组，另有「所有文件」。
QString open_dialog_filter();

// 按给的顺序读这些路径；文件夹展开成其中的图片（不进子文件夹，按名字的自然顺序）。图片按 EXIF 方向转正。
// 加起来超过 room 个像素时，从放不下的那张起都不读。cancel 在每张图之前查看一次，窗口关了就不再读。
ImportResult import_files(const QStringList &paths, qint64 room = MAX_TOTAL_PIXELS, const std::atomic<bool> *cancel = nullptr);

// 剪贴板或拖放的内容。take_mime 只在界面线程取出路径或原始数据，读文件和解码留给 read_mime，可以在后台跑。
struct MimeContent {
    QStringList paths;
    // 已编码的图片（PNG）；没有这种数据时 image 是系统给的位图。
    QByteArray encoded;
    QImage image;
    bool has_image = false;
    // 从本程序拖来的：还在解码的图、要先写出来才有的文件，等待和写盘都留给 read_mime。
    std::shared_future<QImage> pending;
    QList<DragOutFile> made_files;
};
MimeContent take_mime(const QMimeData *mime);
// 拖进来的内容里可能有图：不读取，只看格式和文件名。
bool may_have_images(const QMimeData *mime);
// 本地文件走 import_files，否则是一张命名为 fallback_name 的图。
ImportResult read_mime(const MimeContent &content, const QString &fallback_name, qint64 room = MAX_TOTAL_PIXELS, const std::atomic<bool> *cancel = nullptr);

// 带来源的名字，如「截图 12:03:45」。
QString timed_name(const QString &label, const QDateTime &when = QDateTime::currentDateTime());
}
