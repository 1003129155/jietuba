#include "collage/collage_import.h"
#include "core/image_files.h"
#include <QBuffer>
#include <QCollator>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QTemporaryDir>
#include <QUrl>
#include <algorithm>

namespace jietuba::collage {
namespace {
void count_failure(ImportResult &result, ReadFailure failure) {
    if (failure == ReadFailure::TooLarge) ++result.too_large;
    else if (failure == ReadFailure::NoRoom) ++result.no_room;
    else ++result.unreadable;
}

void note_unsupported(ImportResult &result, const QString &path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    const QString kind = suffix.isEmpty() ? QString() : "." + suffix;
    ++result.unsupported_files;
    if (!result.unsupported_kinds.contains(kind)) result.unsupported_kinds.append(kind);
}

void add_file(ImportResult &result, const QString &path, qint64 &room) {
    if (!is_image_file_name(path)) {
        note_unsupported(result, path);
        return;
    }
    if (result.no_room > 0) {
        ++result.no_room;
        return;
    }
    ReadFailure failure = ReadFailure::None;
    const QImage image = read_image_file(path, &failure, room);
    if (image.isNull()) {
        count_failure(result, failure);
        return;
    }
    room -= qint64(image.width()) * image.height();
    result.images.append({QFileInfo(path).fileName(), image});
}

QImage read_with(QImageReader &reader, ReadFailure *failure, qint64 room) {
    if (failure) *failure = ReadFailure::None;
    reader.setAutoTransform(true);
    reader.setDecideFormatFromContent(true);
    reader.setAllocationLimit(int(READ_LIMIT_BYTES >> 20));
    // 头里的尺寸已经超限就不读了，免得白白分配。
    const QSize size = reader.size();
    if (size.isValid() && qint64(size.width()) * size.height() > READ_LIMIT_PIXELS) {
        if (failure) *failure = ReadFailure::TooLarge;
        return {};
    }
    if (size.isValid() && qint64(size.width()) * size.height() > room) {
        if (failure) *failure = ReadFailure::NoRoom;
        return {};
    }
    QImage image = reader.read();
    if (image.isNull()) {
        if (failure) *failure = ReadFailure::Unreadable;
        return {};
    }
    // 有的格式读完才知道尺寸。
    if (qint64(image.width()) * image.height() > room) {
        if (failure) *failure = ReadFailure::NoRoom;
        return {};
    }
    // 调色板、灰度等格式统一成 32 位，合成和取色都按它算。
    const QImage::Format wanted = image.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    if (image.format() != wanted && image.format() != QImage::Format_ARGB32_Premultiplied) image = image.convertToFormat(wanted);
    image.setDevicePixelRatio(1);
    return image;
}
}

QImage read_image_file(const QString &path, ReadFailure *failure, qint64 room) {
    QImageReader reader(path);
    return read_with(reader, failure, room);
}

QImage read_image_bytes(const QByteArray &bytes, ReadFailure *failure, qint64 room) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    return read_with(reader, failure, room);
}

QString open_dialog_filter() {
    QStringList patterns;
    for (const auto &suffix : image_file_suffixes()) patterns.append("*." + suffix);
    return QString("Images (%1);;All files (*)").arg(patterns.join(' '));
}

ImportResult import_files(const QStringList &paths, qint64 room, const std::atomic<bool> *cancel) {
    ImportResult result;
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    const auto canceled = [cancel] { return cancel && cancel->load(); };
    for (const auto &path : paths) {
        if (canceled()) break;
        const QFileInfo info(path);
        // 排队时被删掉、移走，或所在的盘断开了。
        if (!info.exists()) {
            ++result.unreadable;
            continue;
        }
        if (info.isDir()) {
            QStringList names = QDir(path).entryList(QDir::Files | QDir::Readable, QDir::Name);
            std::sort(names.begin(), names.end(), [&collator](const QString &a, const QString &b) { return collator.compare(a, b) < 0; });
            // 文件夹里的杂物不算「不支持」，只取图片。
            for (const auto &name : names) {
                if (canceled()) break;
                if (is_image_file_name(name)) add_file(result, QDir(path).filePath(name), room);
            }
        } else {
            add_file(result, path, room);
        }
    }
    return result;
}

bool may_have_images(const QMimeData *mime) {
    if (mime->hasUrls() || mime->hasImage()) return true;
    const auto *own = dynamic_cast<const DragOutMimeData *>(mime);
    if (!own) return false;
    const auto &made = own->content().made_files;
    // 现成的文件和资源管理器拖来的一样，先收下再说：查它是不是文件夹要碰磁盘，网络盘断开时会卡住。
    return !own->content().files.isEmpty() ||
           std::any_of(made.begin(), made.end(), [](const DragOutFile &file) { return is_image_file_name(file.name); });
}

MimeContent take_mime(const QMimeData *mime) {
    MimeContent content;
    if (!mime) return content;
    // 本程序里拖出来的（钉图、剪贴板）：文件走自己的格式，不在网址列表里。只有一张图时直接用位图，
    // 钉图的文件可能是 JPG，会丢掉透明。
    if (const auto *own = dynamic_cast<const DragOutMimeData *>(mime)) {
        const auto &dragged = own->content();
        if (dragged.image.valid() && dragged.files.size() + dragged.made_files.size() <= 1) {
            content.has_image = true;
            content.pending = dragged.image;
        } else {
            content.paths = dragged.files;
            content.made_files = dragged.made_files;
        }
        return content;
    }
    for (const auto &url : mime->urls())
        if (url.isLocalFile()) content.paths.append(url.toLocalFile());
    if (!content.paths.isEmpty()) return content;
    // 系统剪贴板里的 PNG：取位图会当场解码，大图要几十毫秒，所以只拿原始数据。
    for (const char *format : {"application/x-qt-windows-mime;value=\"PNG\"", "image/png"}) {
        if (!mime->hasFormat(format)) continue;
        content.encoded = mime->data(format);
        if (content.encoded.startsWith("\x89PNG")) {
            content.has_image = true;
            return content;
        }
        content.encoded.clear();
    }
    if (mime->hasImage()) {
        content.has_image = true;
        content.image = qvariant_cast<QImage>(mime->imageData());
    }
    return content;
}

namespace {
// 解码那边出了错就当没有图。
QImage wait_for(const std::shared_future<QImage> &image) {
    try {
        return image.get();
    } catch (const std::exception &) {
        return {};
    }
}
}

ImportResult read_mime(const MimeContent &content, const QString &fallback_name, qint64 room, const std::atomic<bool> *cancel) {
    if (!content.made_files.isEmpty()) {
        // 写进临时目录，读完就删。每个文件单独一层，重名也不会互相盖掉。
        const QTemporaryDir folder;
        // 建不出来时它的路径是空的，拼出来会落到当前目录。
        if (!folder.isValid()) {
            auto result = import_files(content.paths, room, cancel);
            result.unreadable += int(content.made_files.size());
            return result;
        }
        ImportResult skipped;
        QStringList paths = content.paths;
        for (int i = 0; i < content.made_files.size(); ++i) {
            if (cancel && cancel->load()) return {};
            const auto &file = content.made_files[i];
            const QDir own(folder.filePath(QString::number(i)));
            const QString path = own.filePath(file.name);
            if (!is_image_file_name(file.name)) {
                note_unsupported(skipped, file.name);
                continue;
            }
            // 一张写不出来（剪贴板里那条刚被删掉）只算它自己读不出来，其余照常。
            try {
                if (own.mkpath(".")) file.write(path);
            } catch (const std::exception &) {
            }
            paths.append(path);
        }
        auto result = import_files(paths, room, cancel);
        for (const auto &kind : std::as_const(skipped.unsupported_kinds))
            if (!result.unsupported_kinds.contains(kind)) result.unsupported_kinds.append(kind);
        result.unsupported_files += skipped.unsupported_files;
        return result;
    }
    if (!content.paths.isEmpty()) return import_files(content.paths, room, cancel);
    ImportResult result;
    if (!content.has_image) return result;
    ReadFailure failure = ReadFailure::None;
    const QImage image = content.pending.valid() ? wait_for(content.pending) : content.encoded.isEmpty() ? content.image : read_image_bytes(content.encoded, &failure, room);
    if (!image.isNull()) result.images.append({fallback_name, image});
    else count_failure(result, failure);
    return result;
}

QString timed_name(const QString &label, const QDateTime &when) { return label + " " + when.toString("HH:mm:ss"); }
}
