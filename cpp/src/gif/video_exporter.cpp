#include "gif/video_exporter.h"
#include "gif/video_player.h"
#include <QFile>
#include <QJsonArray>

namespace jietuba {
namespace {
QJsonObject image_json(const QImage &image) {
    const auto pixels = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    // Four bytes a pixel, so the lines have no padding.
    const auto bytes = QByteArray::fromRawData(reinterpret_cast<const char *>(pixels.constBits()), pixels.sizeInBytes());
    return {{"width", pixels.width()}, {"height", pixels.height()}, {"rgba", QString::fromLatin1(bytes.toBase64())}};
}
}

VideoExporter::VideoExporter(QObject *parent, QStringList worker_command)
    : QObject(parent), worker_command_(worker_command.isEmpty() ? player_worker_command() : std::move(worker_command)), link_(this) {
    connect(&link_, &WorkerLink::received, this, &VideoExporter::on_received);
    connect(&link_, &WorkerLink::ended, this, [this] {
        // A slow process may not answer in time and is killed; that is still what was asked for.
        if (cancelling_) emit cancelled();
        else emit failed("process_crashed", "The export process ended unexpectedly");
    });
}

void VideoExporter::start(const VideoExport &task) {
    output_ = task.output;
    cancelling_ = false;
    QJsonArray images, marks;
    for (const auto &image : task.pictures.images) images.append(image_json(image));
    for (const auto &mark : task.pictures.marks) marks.append(QJsonArray{mark.start, mark.end, mark.image, mark.position.x(), mark.position.y()});
    link_.start(worker_command_ + QStringList{"export"});
    link_.send({{"source", task.source}, {"output", task.output}, {"start", task.start}, {"end", task.end}, {"rate", task.rate}, {"fps", task.fps},
                {"bitrate", task.bitrate}, {"audio", task.audio}, {"hardware", task.hardware}, {"images", images}, {"marks", marks}});
}

void VideoExporter::cancel() {
    if (!active() || cancelling_) return;
    cancelling_ = true;
    link_.end_input();
}

void VideoExporter::on_received(const QString &event, const QJsonObject &data) {
    if (event == "progress") {
        emit progress(data.value("part").toDouble());
        return;
    }
    // Whatever else it says is its last word.
    link_.release();
    if (event == "complete" && cancelling_) QFile::remove(output_);
    if (event == "complete" && !cancelling_) emit completed(output_);
    else if (event == "complete" || event == "cancelled") emit cancelled();
    else emit failed(data.value("code").toString("backend"), data.value("message").toString());
}
}
