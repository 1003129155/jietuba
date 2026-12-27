#pragma once
#include "gif/worker_link.h"
#include <QImage>
#include <QObject>
#include <QSharedMemory>
#include <QSize>
#include <QStringList>
#include <QTimer>
#include <memory>

// Pictures of one camera, read by a process of its own (video/camera_worker). Each is asked for once the one before
// it has been handed on, so none pile up when drawing is slow.
namespace jietuba {
class CameraFeed : public QObject {
    Q_OBJECT
public:
    // The largest picture that can be asked for.
    static constexpr QSize MAX_SIZE{1280, 1280};
    // A camera that opens but delivers nothing is given up after this.
    static constexpr int TIMEOUT = 10000;
    explicit CameraFeed(QStringList command, QObject *parent = nullptr);
    // May fail before it returns.
    void start(const QString &camera_id);
    // Ends the process, and with it the camera's light.
    void stop();
    bool running() const { return worker_.running(); }
    // Of the pictures from now on, in pixels.
    void set_shape(const QSize &size, bool mirror);
signals:
    void picture(const QImage &image);
    void failed(const QString &code, const QString &message);
private:
    // Once no process of an earlier camera is left: it may be the same camera, which only one can read.
    void launch();
    void ask();
    void received(const QString &event, const QJsonObject &data);
    void fail(const QString &code, const QString &message);
    QStringList command_;
    // Until launched.
    QString camera_id_;
    WorkerLink worker_;
    QString memory_name_;
    std::unique_ptr<QSharedMemory> memory_;
    QTimer timeout_;
    QSize size_{MAX_SIZE};
    bool mirror_ = false;
};
}
