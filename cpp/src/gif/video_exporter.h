#pragma once
#include "gif/worker_link.h"
#include <QImage>
#include <QPoint>
#include <QStringList>
#include <vector>

// Writes part of a recorded MP4 to a new file, at another speed, without its sound or with
// pictures drawn over it, in a process of its own. Times are in 100 ns units of the recording.
namespace jietuba {
// images[image] with its top-left corner at position on the pictures from start up to end.
struct VideoMark {
    qint64 start = 0, end = 0;
    int image = 0;
    QPoint position;
};

struct VideoExport {
    QString source, output;
    qint64 start = 0, end = 0;
    double rate = 1.0;
    int fps = 30, bitrate = 0;
    bool audio = true, hardware = true;
    std::vector<QImage> images;
    std::vector<VideoMark> marks;
};

class VideoExporter : public QObject {
    Q_OBJECT
public:
    // worker_command is an injection point for automated tests.
    explicit VideoExporter(QObject *parent = nullptr, QStringList worker_command = {});
    // Exactly one of completed, cancelled and failed follows, unless this is deleted first.
    // Only completed leaves an output file; a process that crashes or is killed may leave an unfinished one.
    void start(const VideoExport &task);
    // completed no longer follows, even if the file was just finished.
    void cancel();
    bool active() const { return link_.running(); }
signals:
    // From 0 to 1.
    void progress(double part);
    void completed(const QString &output);
    void cancelled();
    void failed(const QString &code, const QString &message);
private:
    void on_received(const QString &event, const QJsonObject &data);

    QStringList worker_command_;
    WorkerLink link_;
    QString output_;
    bool cancelling_ = false;
};
}
