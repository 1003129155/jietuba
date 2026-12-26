#include "gif/camera_feed.h"
#include "core/logger.h"
#include "core/shared_memory.h"
#include <QUuid>
#include <utility>

namespace jietuba {
CameraFeed::CameraFeed(QStringList command, QObject *parent) : QObject(parent), command_(std::move(command)) {
    timeout_.setSingleShot(true);
    timeout_.setInterval(TIMEOUT);
    connect(&timeout_, &QTimer::timeout, this, [this] { fail("camera", "No picture arrived"); });
    connect(&worker_, &WorkerLink::received, this, &CameraFeed::received);
    connect(&worker_, &WorkerLink::gone, this, &CameraFeed::launch);
    connect(&worker_, &WorkerLink::ended, this, [this] { fail("camera", "The camera process ended"); });
}

void CameraFeed::start(const QString &camera_id) {
    stop();
    camera_id_ = camera_id;
    timeout_.start();
    launch();
}

void CameraFeed::launch() {
    if (camera_id_.isEmpty() || worker_.leaving()) return;
    memory_name_ = "jietuba-camera-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    memory_ = std::make_unique<QSharedMemory>(shared_memory_key(memory_name_));
    if (!memory_->create(qsizetype(MAX_SIZE.width()) * MAX_SIZE.height() * 4)) {
        fail("camera", "Shared memory: " + memory_->errorString());
        return;
    }
    worker_.start(command_ + QStringList{std::exchange(camera_id_, {}), memory_name_});
    // It may have failed to start.
    if (running()) ask();
}

void CameraFeed::stop() {
    timeout_.stop();
    camera_id_.clear();
    worker_.release();
    // The process may have ended before it could.
    if (memory_) drop_shared_memory_name(memory_name_);
    memory_.reset();
}

void CameraFeed::set_shape(const QSize &size, bool mirror) {
    size_ = size.boundedTo(MAX_SIZE) == size ? size : size.scaled(MAX_SIZE, Qt::KeepAspectRatio);
    mirror_ = mirror;
}

void CameraFeed::ask() {
    worker_.send({{"command", "picture"}, {"width", size_.width()}, {"height", size_.height()}, {"mirror", mirror_}});
    timeout_.start();
}

void CameraFeed::received(const QString &event, const QJsonObject &data) {
    if (event == "error") {
        fail(data.value("code").toString(), data.value("message").toString());
        return;
    }
    const QSize size(data.value("width").toInt(), data.value("height").toInt());
    if (event != "picture" || !memory_ || size.isEmpty() || size.boundedTo(MAX_SIZE) != size) return;
    const QImage image = QImage(static_cast<const uchar *>(memory_->constData()), size.width(), size.height(), size.width() * 4, QImage::Format_RGB32).copy();
    ask();
    emit picture(image);
}

void CameraFeed::fail(const QString &code, const QString &message) {
    log_warning(T("摄像头出错: {code}: {message}", {{"code", code}, {"message", message}}), "Video");
    stop();
    emit failed(code, message);
}
}
