#include "core/save.h"
#include "core/background_tasks.h"
#include "core/file_names.h"
#include "core/logger.h"
#include "core/save_locations.h"
#include "settings/tool_settings.h"
#include <algorithm>
#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
#include <QPainter>
#include <QPageLayout>
#include <QPdfWriter>
#include <QRegularExpression>
#include <QSaveFile>
#include <QDebug>
#include <stdexcept>
#include <system_error>
#include <cerrno>
#include <fcntl.h>
#ifdef Q_OS_WIN
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif

namespace jietuba {
SaveOptions SaveOptions::from_settings(const ToolSettingsManager &config) {
    SaveOptions options;
    options.quality = std::clamp(config.get_screenshot_quality(), 1, 100);
    options.png = png_level(config.get_png_compression());
    options.pdf_page = pdf_page_size(config.get_pdf_page_size());
    return options;
}

DirectSave DirectSave::automatic(const ToolSettingsManager &config) {
    return {config.get_screenshot_save_path(), config.get_screenshot_format(), SaveOptions::from_settings(config), config.get_screenshot_save_original_enabled()};
}

DirectSave DirectSave::quick(const ToolSettingsManager &config) {
    auto how = automatic(config);
    if (config.get_quick_save_mode() != "custom") return how;
    if (const QString own = config.get_quick_save_path(); !config.save_folder_overridden() && ToolSettingsManager::is_absolute_save_path(own)) how.folder = own;
    how.format = config.get_quick_save_format();
    how.options.quality = std::clamp(config.get_quick_save_quality(), 1, 100);
    how.options.png = SaveOptions::png_level(config.get_quick_save_png_compression());
    how.options.pdf_page = SaveOptions::pdf_page_size(config.get_quick_save_pdf_page_size());
    how.original = config.get_quick_save_original_enabled();
    return how;
}

SaveOptions::PngCompression SaveOptions::png_level(const QString &value) {
    return value == "low" ? PngCompression::Low : value == "high" ? PngCompression::High : PngCompression::Medium;
}

SaveOptions::PdfPageSize SaveOptions::pdf_page_size(const QString &value) {
    return value == "a4_portrait" ? PdfPageSize::A4Portrait : value == "a4_landscape" ? PdfPageSize::A4Landscape : PdfPageSize::Image;
}

namespace {
// QImageWriter takes a PNG compression of c as zlib level c * 9 / 91, not as the level itself: these give levels 1, 6 and 9.
int png_compression_argument(SaveOptions::PngCompression compression) {
    switch (compression) {
    case SaveOptions::PngCompression::Low: return 11;
    case SaveOptions::PngCompression::High: return 91;
    case SaveOptions::PngCompression::Medium: break;
    }
    return 61;
}

// The JPG and BMP writers ignore alpha and write a transparent pixel's colour channels as they are, mostly black.
bool write_raster(QImageWriter &writer, const QImage &image, const QString &format, const SaveOptions &options) {
    if (format == "PNG") writer.setCompression(png_compression_argument(options.png));
    else if (SaveService::format_has_quality(format)) writer.setQuality(options.quality);
    if ((format == "JPG" || format == "BMP") && image.hasAlphaChannel()) return writer.write(SaveService::flatten_on_white(image));
    return writer.write(image);
}

// Only a file with content is replaced through a temporary file, so a failed save keeps it. A new or
// reserved empty file is written in place: the final rename would fail while another program has it open.
// A failed save leaves the path as it was.
template <typename Write>
bool write_file(const QString &path, Write write) {
    const QFileInfo info(path);
    if (info.size() > 0) {
        QSaveFile file(path);
        file.setDirectWriteFallback(false);
        return file.open(QIODevice::WriteOnly) && write(file) && file.commit();
    }
    const bool existed = info.exists();
    QFile file(path);
    bool ok = file.open(QIODevice::WriteOnly) && write(file) && file.flush();
    file.close();
    ok = ok && file.error() == QFileDevice::NoError;
    if (!ok && existed) QFile::resize(path, 0);
    else if (!ok) QFile::remove(path);
    return ok;
}

// The PDF paint engine ignores failed writes, and QFile clears its error on the next one.
class PdfOutput final : public QIODevice {
public:
    explicit PdfOutput(QIODevice &destination) : destination_(destination) { open(WriteOnly | Unbuffered); }
    bool failed = false;
private:
    qint64 readData(char *, qint64) override { return -1; }
    qint64 writeData(const char *data, qint64 size) override {
        if (failed || destination_.write(data, size) != size) {
            failed = true;
            return -1;
        }
        return size;
    }
    QIODevice &destination_;
};

constexpr double POINTS_PER_MM = 72.0 / 25.4;
constexpr double A4_SHORT_SIDE = 210 * POINTS_PER_MM;
constexpr double A4_LONG_SIDE = 297 * POINTS_PER_MM;
constexpr double A4_MARGIN = 10 * POINTS_PER_MM;
// Images are placed on an A4 page as they would show at 96 dpi.
constexpr double POINTS_PER_PIXEL = 72.0 / 96.0;
constexpr double LAYOUT_EPSILON = 1e-6;
}

QString SaveService::get_default_directory() const { return config_manager.get_screenshot_save_path(); }
QString SaveService::save_folder(const QString &directory) const {
    return directory.isEmpty() || !ToolSettingsManager::is_absolute_save_path(directory) ? get_default_directory() : directory;
}

QString SaveService::suggest_path(const QString &filename, save_locations::Kind kind) const {
    return QDir(save_locations::dialog_folder(config_manager, kind)).filePath(filename);
}
QString SaveService::normalize_format(QString format) {
    if (format.isEmpty()) format = "PNG";
    format = format.trimmed();
    while (format.startsWith('.')) format.remove(0, 1);
    format = format.toUpper();
    return format == "JPEG" ? "JPG" : format;
}
QString SaveService::format_from_save_path(const QString &file_path, const QString &selected_filter) {
    const auto ext = QFileInfo(file_path).suffix();
    if (!ext.isEmpty()) return ext.toUpper();
    // The first extension of the filter, e.g. "JPEG (*.jpg *.jpeg)" -> "jpg".
    static const QRegularExpression pattern(R"(\*\.(\w+))");
    const auto match = pattern.match(selected_filter);
    if (match.hasMatch()) return match.captured(1).toUpper();
    return "PNG";
}
QString SaveService::format_for_size(QString format, int width, int height, const SaveOptions &options) {
    format = normalize_format(format);
    // An A4 page scales and splits the image, so only an image-sized page has a longest side.
    const bool image_sized_pdf = format == "PDF" && options.pdf_page == SaveOptions::PdfPageSize::Image;
    const qint64 limit = format == "JPG" ? 65500 : format == "WEBP" ? 16383 : image_sized_pdf ? qint64(200) * options.pdf_dpi : -1;
    return limit != -1 && std::max(width, height) > limit ? "PNG" : format;
}
QString SaveService::claim_first_free(const QString &stem, const QString &ext) {
    for (int index = 0; index < 10000; ++index) {
        const auto path = stem + (index ? "_" + QString::number(index) : "") + ext;
        int fd = -1;
#ifdef Q_OS_WIN
        const int error = _wsopen_s(&fd, reinterpret_cast<const wchar_t *>(path.utf16()),
            _O_CREAT | _O_EXCL | _O_WRONLY, _SH_DENYNO, _S_IREAD | _S_IWRITE);
#else
        fd = ::open(path.toUtf8().constData(), O_CREAT | O_EXCL | O_WRONLY, 0777);
        const int error = fd < 0 ? errno : 0;
#endif
        if (fd >= 0) {
#ifdef Q_OS_WIN
            _close(fd);
#else
            ::close(fd);
#endif
            return path;
        }
        if (error != EEXIST) throw std::runtime_error("Unable to reserve screenshot filename");
    }
    throw std::runtime_error("No free screenshot filename after 10000 attempts");
}
QString SaveService::compose_path(QString directory, const QString &prefix, const QString &suffix, const QString &format) const {
    directory = save_folder(directory);
    if (!QDir().mkpath(directory)) throw std::runtime_error("Unable to create screenshot directory");
    const auto kind = prefix == "pinned" ? file_names::Pin : prefix.isEmpty() ? file_names::Screenshot : file_names::LongScreenshot;
    const auto filename = file_names::stem(config_manager, kind, prefix) + (suffix.isEmpty() ? QString() : "_" + suffix) + "." + normalize_format(format).toLower();
    const int dot = filename.lastIndexOf('.');
    return claim_first_free(QDir(directory).filePath(filename.left(dot)), filename.mid(dot));
}
QString SaveService::reserve_save_path(QString directory, QString prefix, QString suffix, QString format) const {
    // The only entry point that still throws: the clipboard delivery reserves a name up front and
    // catches to degrade to "no file reference". Everything below turns the same failures into a
    // plain false, because a throw from inside a Qt slot ends the process.
    return compose_path(directory, prefix, suffix, format);
}
void SaveService::cleanup_failed_placeholder(const QString &path) {
    const QFileInfo file(path);
    if (file.exists() && file.size() == 0) QFile::remove(path);
}
QImage SaveService::flatten_on_white(const QImage &image, int first_row, int rows) {
    const QRect band(0, first_row, image.width(), rows < 0 ? image.height() - first_row : rows);
    if (!image.hasAlphaChannel()) return (band == image.rect() ? image : image.copy(band)).convertToFormat(QImage::Format_RGB32);
    QImage flattened(band.size(), QImage::Format_RGB32);
    if (flattened.isNull()) return {};
    flattened.fill(0xffffffff);
    QPainter painter(&flattened);
    // Both rectangles are in pixels. A point target would shrink high-DPI pins to their logical size.
    painter.drawImage(flattened.rect(), image, band);
    painter.end();
    return flattened;
}
QList<PdfPageSlice> SaveService::pdf_layout(const QSize &size, const SaveOptions &options) {
    if (size.isEmpty()) return {};
    if (options.pdf_page == SaveOptions::PdfPageSize::Image) {
        const double dpi = std::max(72, options.pdf_dpi);
        const QSizeF page(size.width() * 72.0 / dpi, size.height() * 72.0 / dpi);
        return {{page, QRectF(QPointF(0, 0), page), 0, size.height()}};
    }
    const bool landscape = options.pdf_page == SaveOptions::PdfPageSize::A4Landscape;
    const QSizeF page(landscape ? A4_LONG_SIDE : A4_SHORT_SIDE, landscape ? A4_SHORT_SIDE : A4_LONG_SIDE);
    const double printable_width = page.width() - 2 * A4_MARGIN, printable_height = page.height() - 2 * A4_MARGIN;
    const double scale = std::min(1.0, printable_width / (size.width() * POINTS_PER_PIXEL));
    const double points_per_pixel = POINTS_PER_PIXEL * scale;
    const double width = size.width() * points_per_pixel;
    const double left = A4_MARGIN + (printable_width - width) / 2;
    const double height = size.height() * points_per_pixel;
    if (height <= printable_height + LAYOUT_EPSILON) {
        const double top = A4_MARGIN + (printable_height - height) / 2;
        return {{page, QRectF(left, top, width, height), 0, size.height()}};
    }
    const int rows_per_page = std::max(1, static_cast<int>(std::floor(printable_height / points_per_pixel + LAYOUT_EPSILON)));
    QList<PdfPageSlice> pages;
    for (int row = 0; row < size.height(); row += rows_per_page) {
        const int rows = std::min(rows_per_page, size.height() - row);
        pages.append({page, QRectF(left, A4_MARGIN, width, rows * points_per_pixel), row, rows});
    }
    return pages;
}
bool SaveService::write_pdf(const QImage &image, QIODevice &device, const SaveOptions &options) {
    const auto pages = pdf_layout(image.size(), options);
    if (pages.isEmpty() || !device.isWritable()) return false;
    PdfOutput output(device);
    QPdfWriter writer(&output);
    const int dpi = std::max(72, options.pdf_dpi);
    const bool image_sized = options.pdf_page == SaveOptions::PdfPageSize::Image;
    writer.setResolution(dpi);
    if (image_sized) {
        if (!writer.setPageSize(QPageSize(pages.first().page, QPageSize::Point, "Screenshot")) ||
            !writer.setPageMargins(QMarginsF(0, 0, 0, 0), QPageLayout::Point)) return false;
    } else {
        const bool landscape = options.pdf_page == SaveOptions::PdfPageSize::A4Landscape;
        if (!writer.setPageLayout(QPageLayout(QPageSize(QPageSize::A4), landscape ? QPageLayout::Landscape : QPageLayout::Portrait,
                                              QMarginsF(0, 0, 0, 0)))) return false;
    }
    writer.setCreator("jietuba");
    QPainter painter(&writer);
    if (!painter.isActive() || output.failed) return false;
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    // Without it a colour image is embedded as JPEG, which blurs the text of a screenshot.
    painter.setRenderHint(QPainter::LosslessImageRendering);
    const double dots_per_point = dpi / 72.0;
    for (int index = 0; index < pages.size(); ++index) {
        if (index > 0 && (!writer.newPage() || output.failed)) return false;
        const auto &slice = pages.at(index);
        const QRectF target = image_sized ? QRectF(0, 0, writer.width(), writer.height())
                                          : QRectF(slice.target.x() * dots_per_point, slice.target.y() * dots_per_point,
                                                   slice.target.width() * dots_per_point, slice.target.height() * dots_per_point);
        // Flattened a page at a time: a long image is not copied whole for its pages.
        const auto band = flatten_on_white(image, slice.source_y, slice.source_rows);
        if (band.isNull()) return false;
        painter.drawImage(target, band);
        if (output.failed) return false;
    }
    return painter.end() && !output.failed;
}
bool SaveService::save_qimage_to_path(const QImage &image, const QString &path, QString format, const SaveOptions &options) {
    if (image.isNull()) return false;
    if (format.isEmpty()) {
        const auto dot = QFileInfo(path).fileName().lastIndexOf('.');
        format = dot < 0 ? "PNG" : QFileInfo(path).fileName().mid(dot);
    }
    format = normalize_format(format);
    return write_file(path, [&](QIODevice &file) {
        if (format == "PDF") return write_pdf(image, file, options);
        QImageWriter writer(&file, format.toLatin1());
        return write_raster(writer, image, format, options);
    });
}
bool SaveService::save_reserved_image(const QImage &image, const QString &path, QString format, const SaveOptions &options) {
    const bool success = save_qimage_to_path(image, path, format, options);
    if (!success) cleanup_failed_placeholder(path);
    return success;
}
bool SaveService::save_encoded_file(const QByteArray &bytes, const QString &path) {
    return !bytes.isEmpty() && write_file(path, [&](QIODevice &file) { return file.write(bytes) == bytes.size(); });
}
bool SaveService::copy_animation_file(const QString &source_path, const QString &path) {
    QFile source(source_path);
    if (!source.open(QIODevice::ReadOnly)) return false;
    const qint64 size = source.size();
    if (size <= 0) return false;
    return write_file(path, [&](QIODevice &file) {
        QByteArray buffer(1024 * 1024, Qt::Uninitialized);
        qint64 copied = 0;
        while (copied < size) {
            const auto count = source.read(buffer.data(), std::min<qint64>(buffer.size(), size - copied));
            if (count <= 0 || file.write(buffer.constData(), count) != count) return false;
            copied += count;
        }
        return source.error() == QFileDevice::NoError && source.atEnd();
    });
}
QByteArray SaveService::encode_image(const QImage &image, QString format, const SaveOptions &options) {
    if (image.isNull()) return {};
    format = normalize_format(format);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    bool success;
    if (format == "PDF") {
        success = write_pdf(image, buffer, options);
    } else {
        QImageWriter writer(&buffer, format.toLatin1());
        success = write_raster(writer, image, format, options);
    }
    buffer.close();
    return success ? bytes : QByteArray();
}
bool SaveService::format_has_quality(QString format) {
    format = normalize_format(format);
    return format == "JPG" || format == "WEBP";
}
std::pair<int, QByteArray> SaveService::encode_within(const QImage &image, QString format, qint64 max_bytes, const SaveOptions &options) {
    int low = 1, high = 100, best = -1;
    SaveOptions probe = options;
    QByteArray best_bytes, lowest_bytes;
    while (low <= high) {
        const int quality = (low + high) / 2;
        probe.quality = quality;
        auto bytes = encode_image(image, format, probe);
        if (bytes.isEmpty()) return {quality, {}};
        if (bytes.size() <= max_bytes) {
            best = quality;
            best_bytes = std::move(bytes);
            low = quality + 1;
        } else {
            if (quality == 1) lowest_bytes = std::move(bytes);
            high = quality - 1;
        }
    }
    if (best > 0) return {best, best_bytes};
    probe.quality = 1;
    return {1, lowest_bytes.isEmpty() ? encode_image(image, format, probe) : lowest_bytes};
}
QImage SaveService::scale_for_save(const QImage &image, const QSize &size) {
    if (image.isNull() || size.isEmpty() || size == image.size()) return image;
    return image.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}
std::pair<bool, std::optional<QString>> SaveService::save_qimage(const QImage &image, QString directory,
    QString prefix, QString suffix, QString format, const SaveOptions &options, QString target) const {
    if (image.isNull()) return {false, std::nullopt};
    if (target.isEmpty()) {
        format = format_for_size(format, image.width(), image.height(), options);
        // An unwritable folder or an exhausted name pool is a failed save, not a crash:
        // finish() runs synchronously from the confirm button and nothing above catches.
        try {
            target = compose_path(directory, prefix, suffix, format);
        } catch (const std::exception &error) {
            log_warning(T("保存失败: 无法确定文件名 ({e})", {{"e", QString::fromUtf8(error.what())}}), "Save");
            return {false, std::nullopt};
        }
    }
    return {save_reserved_image(image, target, format, options), target};
}
std::optional<QString> SaveService::save_qimage_async(const QImage &image, QString directory, QString prefix,
    QString suffix, QString format, const SaveOptions &options, std::function<void(bool, QString)> callback) const {
    if (image.isNull()) return std::nullopt;
    format = format_for_size(format, image.width(), image.height(), options);
    QString path;
    try {
        path = compose_path(directory, prefix, suffix, format);
    } catch (const std::exception &error) {
        // No path, no worker: the caller treats an empty return as "the save did not start".
        log_warning(T("保存失败: 无法确定文件名 ({e})", {{"e", QString::fromUtf8(error.what())}}), "Save");
        return std::nullopt;
    }
    // As in Python, callback executes on the worker thread. No borrowed service
    // or config pointer crosses the boundary; cancellation/lifecycle remains explicit.
    // The pixels are shared, not copied: the worker only reads them, and a change on this side detaches.
    // So the image must own its pixels, not wrap a buffer that is freed while the worker runs.
    // A background task, so an update and the end of the process wait for it.
    try {
        background_tasks::start_thread([image, path, format, options, callback = std::move(callback)] {
            try {
                const auto success = save_reserved_image(image, path, format, options);
                if (callback) callback(success, path);
            } catch (...) {
                // Python's background-task wrapper captures worker exceptions.
                qWarning() << "Screenshot save worker/callback failed";
            }
        }, "SaveImage");
    } catch (const std::runtime_error &error) {
        // No new task starts while an update is being prepared.
        log_warning(T("保存失败 {target_path}: {exc}", {{"target_path", path}, {"exc", QString::fromUtf8(error.what())}}), "Save");
        cleanup_failed_placeholder(path);
        return std::nullopt;
    }
    return path;
}
std::optional<QString> SaveService::save_beside(const QImage &image, const QString &saved, const QString &tag, const SaveOptions &options) {
    if (image.isNull() || saved.isEmpty()) return std::nullopt;
    const auto filename = QFileInfo(saved).fileName();
    const int dot = filename.lastIndexOf('.');
    const bool has_ext = dot > 0;
    const auto stem = has_ext ? saved.left(saved.size() - filename.size() + dot) : saved;
    const auto ext = has_ext ? filename.mid(dot) : QString();
    QString target;
    try {
        target = claim_first_free(stem + "_" + tag, ext);
    } catch (const std::exception &error) {
        // The original is a side copy of a save that already succeeded; never fail the caller over it.
        log_warning(T("保存失败: 无法为原图确定文件名 ({e})", {{"e", QString::fromUtf8(error.what())}}), "Save");
        return std::nullopt;
    }
    return save_reserved_image(image, target, {}, options) ? std::optional<QString>(target) : std::nullopt;
}

void SaveService::save_original_beside(const QImage &original, const QString &saved_path, const DirectSave &how) const {
    if (original.isNull() || saved_path.isEmpty() || !how.original) return;
    const auto suffix = file_names::load(config_manager).at(file_names::OriginalSuffix);
    const auto save = [original, saved_path, suffix, options = how.options] { save_beside(original, saved_path, suffix, options); };
    try {
        background_tasks::start_thread(save, "SaveOriginal");
    } catch (const std::runtime_error &) {
        // No new thread starts while an update is being prepared.
        save();
    }
}
}
