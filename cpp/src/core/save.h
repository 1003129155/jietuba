#pragma once
#include "core/save_locations.h"
#include <QByteArray>
#include <QImage>
#include <QList>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <functional>
#include <optional>
#include <utility>

class QIODevice;

namespace jietuba {
class ToolSettingsManager;

// How an image is encoded on its way out. Every way of saving takes one, read from the settings
// on the thread that starts the save: SaveService::options() or SaveOptions::from_settings.
struct SaveOptions {
    static constexpr int DEFAULT_PDF_DPI = 300;
    // zlib level 1, 6 or 9 of a PNG: faster, the default, smaller.
    enum class PngCompression { Low, Medium, High };
    enum class PdfPageSize { Image, A4Portrait, A4Landscape };
    // QImageWriter's 0-100 for JPG and WebP, -1 for the format's default.
    int quality = -1;
    PngCompression png = PngCompression::Medium;
    PdfPageSize pdf_page = PdfPageSize::Image;
    // The resolution of the PDF's drawing space; an image-sized page is the image's pixels at this dpi.
    int pdf_dpi = DEFAULT_PDF_DPI;
    static SaveOptions from_settings(const ToolSettingsManager &config);
    // The values of the png_compression and pdf_page_size settings.
    static PngCompression png_level(const QString &value);
    static PdfPageSize pdf_page_size(const QString &value);
};

// How an exit saves an image without asking.
struct DirectSave {
    QString folder;
    QString format;
    SaveOptions options;
    // Whether the image without annotations or watermark is saved beside it.
    bool original = false;
    // As auto-save does.
    static DirectSave automatic(const ToolSettingsManager &config);
    // As Quick Save does: like auto-save unless it has settings of its own. The command line's folder comes first.
    static DirectSave quick(const ToolSettingsManager &config);
};

// One page of a PDF: its size and where the rows from source_y on go, in points.
struct PdfPageSlice {
    QSizeF page;
    QRectF target;
    int source_y = 0;
    int source_rows = 0;
};

class SaveService {
public:
    static constexpr int DEFAULT_PDF_DPI = SaveOptions::DEFAULT_PDF_DPI;
    explicit SaveService(ToolSettingsManager &config) : config_manager(config) {}
    ToolSettingsManager &config_manager;
    QString get_default_directory() const;
    // The folder a save into directory goes to: the default one when directory is empty or relative.
    QString save_folder(const QString &directory) const;
    // filename in the folder a file dialog for this kind starts in.
    QString suggest_path(const QString &filename, save_locations::Kind kind = save_locations::Image) const;
    // The options auto-save's settings give.
    SaveOptions options() const { return SaveOptions::from_settings(config_manager); }
    // A supplied path must come from reserve_save_path. Only reserved files are removed on failure.
    std::pair<bool, std::optional<QString>> save_qimage(const QImage &image, QString directory, QString prefix, QString suffix,
        QString image_format, const SaveOptions &options, QString reserved_path = {}) const;
    std::optional<QString> save_qimage_async(const QImage &image, QString directory, QString prefix, QString suffix,
        QString image_format, const SaveOptions &options, std::function<void(bool, QString)> callback = {}) const;
    QString reserve_save_path(QString directory = {}, QString prefix = {}, QString suffix = {}, QString image_format = "PNG") const;
    static QString format_for_size(QString image_format, int width, int height, const SaveOptions &options);
    static std::optional<QString> save_beside(const QImage &image, const QString &saved_path, const QString &tag, const SaveOptions &options);
    // Saves original beside saved_path in the background when how asks for it. The caller passes a null
    // image when nothing was drawn over what it saved.
    void save_original_beside(const QImage &original, const QString &saved_path, const DirectSave &how) const;
    // Formats without a quality ignore options.quality. An empty image_format is taken from the path's suffix.
    // JPG and BMP have no alpha: what is transparent is saved on white, as in a PDF.
    static bool save_qimage_to_path(const QImage &image, const QString &target_path, QString image_format, const SaveOptions &options);
    static bool save_reserved_image(const QImage &image, const QString &reserved_path, QString image_format, const SaveOptions &options);
    static bool save_encoded_file(const QByteArray &bytes, const QString &target_path);
    static bool copy_animation_file(const QString &source_path, const QString &target_path);
    static bool write_pdf(const QImage &image, QIODevice &device, const SaveOptions &options);
    // The bytes save_qimage_to_path writes for the same arguments; empty on failure.
    static QByteArray encode_image(const QImage &image, QString image_format, const SaveOptions &options);
    // JPG and WebP take a quality; PNG and BMP are lossless and PDF has no quality setting.
    static bool format_has_quality(QString image_format);
    // The highest quality whose bytes fit in max_bytes, with those bytes; quality 1 when even
    // that does not fit. Size mostly grows with quality, so a binary search needs about 7 encodes.
    static std::pair<int, QByteArray> encode_within(const QImage &image, QString image_format, qint64 max_bytes, const SaveOptions &options);
    // Resized to size with smooth filtering; the image itself when size is empty or unchanged.
    static QImage scale_for_save(const QImage &image, const QSize &size);
    // Rows first_row on (rows of them, or all the rest) on white, without alpha.
    static QImage flatten_on_white(const QImage &image, int first_row = 0, int rows = -1);
    // The pages a PDF of an image this big gets. An image-sized page holds all of it. An A4 page keeps a 10 mm
    // margin and the image at 96 dpi, shrunk (never enlarged) to the page's width; what is taller than a page
    // is cut into pages of the same width, each from the top, the last one holding what is left.
    static QList<PdfPageSlice> pdf_layout(const QSize &image_size, const SaveOptions &options);
    static QString normalize_format(QString image_format);
    // The format a save dialog was answered with: the extension typed, else the chosen filter's.
    static QString format_from_save_path(const QString &file_path, const QString &selected_filter);
    static QString claim_first_free(const QString &stem, const QString &ext);
    static void cleanup_failed_placeholder(const QString &path);
private:
    QString compose_path(QString directory, const QString &prefix, const QString &suffix, const QString &format) const;
};
}
