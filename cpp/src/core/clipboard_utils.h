#pragma once
#include "core/save.h"
#include <QImage>
#include <QString>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace jietuba {
class ToolSettingsManager;

// Copies image to the clipboard: on Windows CF_DIBV5 + PNG, retrying while
// another program holds the clipboard. A non-empty file_reference adds the file (CF_HDROP; a file URL
// on macOS) in the same transaction, so listeners see one change, not two. The file must exist.
void copy_image_to_clipboard(const QImage &image, const QString &file_reference = {});

// Background progress of one delivery; join() returns once clipboard and save are both done.
class Delivery {
public:
    explicit Delivery(int parts) : pending_(parts) {}
    void part_done();
    bool join(std::optional<double> timeout_seconds = std::nullopt);
    bool is_alive();
private:
    std::mutex lock_;
    std::condition_variable done_;
    int pending_;
};

struct SaveKwargs {
    QString directory;
    QString prefix;
    QString image_format = "PNG";
    // Auto-save's when unset.
    std::optional<SaveOptions> options;
};

// Why a background save wrote no file, or a copy did not get into the clipboard history.
enum class SaveFailure {
    // The save folder is not there and could not be made.
    Folder,
    // No file could be written in the folder, as on a full disk or without permission.
    Write,
    // The clipboard history could not take a copy.
    History,
    // The same on a full disk.
    HistoryDiskFull,
};
// Told on the main thread of every background save that wrote no file. The capture is gone by then, so only
// the application can show it; the core stays without UI.
void set_save_failure_handler(std::function<void(SaveFailure)> handler);
// Passes a failure to that handler, from any thread.
void report_save_failure(SaveFailure failure);

// Copies and/or saves in the background so callers never wait for encoding.
// Clipboard writes share one queue, so consecutive captures leave the last one.
// With both copy and save, the save path is reserved first (an empty file) so
// CF_HDROP can go out with the bitmap without waiting for the file to be written.
// On macOS the file's address goes out only if the file is written soon after the picture is encoded.
// original, when given, is saved beside the file with the configured original-image suffix.
std::shared_ptr<Delivery> deliver_image_async(const QImage &image, bool copy_to_clipboard = true, std::shared_ptr<SaveService> save_service = nullptr,
                                              const SaveKwargs &save_kwargs = {}, bool write_file_reference = true, const QImage &original = QImage());
// Waits for queued clipboard writes; called before exit so the last capture lands.
bool wait_for_clipboard_writes(std::optional<double> timeout_seconds = std::nullopt);
// Whether deliver_screenshot saves to the save folder at this moment ("capture" or "pin").
bool auto_save_enabled(ToolSettingsManager *config_manager, const QString &trigger);
// The exit of every capture. trigger is the auto-save moment: "capture" or "pin", "copy_save" to always save,
// as Quick Save does, or "none" to save only under the command line's save folder.
// original is the image before annotations or watermark, saved too when enabled.
std::shared_ptr<Delivery> deliver_screenshot(const QImage &image, ToolSettingsManager *config_manager, bool copy_to_clipboard = true,
                                             const QString &trigger = "capture", const QString &file_prefix = {}, const QImage &original = QImage(),
                                             std::shared_ptr<SaveService> save_service = nullptr);
// Must be called on the main thread before the first background delivery (the relay lives there).
void ensure_main_thread_clipboard();

QByteArray build_dibv5(const QImage &image);
QByteArray build_png(const QImage &image);
QByteArray build_hdrop(const QString &path);
}
