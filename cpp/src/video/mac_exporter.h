#pragma once
#include "core/native.h"
#include <QByteArray>
#include <QImage>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace jietuba::video {
// Writes part of a recorded MP4 to a new file, changed as the task says. Run once; cancel() works from any thread.
class MacExporter {
public:
    // The event's name and its data as JSON. What it throws ends the export.
    using Listener = std::function<void(const char *, const QByteArray &)>;
    // Copies the task; throws WorkerError when it makes no sense.
    explicit MacExporter(const JbVideoExportTask &task);
    void cancel() { cancelled_ = true; }
    // Reports "progress" (part, 0 to 1), then "complete" or "cancelled"; without "complete" no file is left behind.
    // Throws WorkerError.
    void run(const Listener &listener);
private:
    // False when cancelled.
    bool write(bool hardware, const Listener &listener) const;

    const std::string source_, output_;
    const int64_t start_, end_;
    const double rate_;
    const int fps_, bitrate_;
    const bool audio_, hardware_;
    std::vector<QImage> images_;
    const std::vector<JbVideoMark> marks_;
    std::atomic_bool cancelled_ = false;
};
}
