#include "gif/worker_link.h"
#include "core/logger.h"
#include <QJsonDocument>
#include <QTimer>

namespace jietuba {
void WorkerLink::start(const QStringList &command) {
    release();
    pending_.clear();
    process_ = new QProcess;
    connect(process_, &QProcess::readyReadStandardOutput, this, &WorkerLink::read);
    const auto over = [this] {
        read();
        // An event may have led to this worker being let go.
        if (!process_) return;
        release();
        emit ended();
    };
    connect(process_, &QProcess::finished, this, over);
    connect(process_, &QProcess::errorOccurred, this, [over](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) over();
    });
    process_->start(command.value(0), command.mid(1));
}

void WorkerLink::send(const QJsonObject &command) {
    if (process_) process_->write(QJsonDocument(command).toJson(QJsonDocument::Compact) + "\n");
}

void WorkerLink::end_input() {
    if (!process_) return;
    process_->closeWriteChannel();
    QTimer::singleShot(GRACE, process_.data(), &QProcess::kill);
}

void WorkerLink::release() {
    auto *process = process_.data();
    if (!process) return;
    process_ = nullptr;
    process->disconnect(this);
    // What the worker had to say about its encoder or a failure.
    const auto finish = [process] {
        const auto notes = QString::fromUtf8(process->readAllStandardError()).trimmed();
        if (!notes.isEmpty()) log_info("Video worker:\n" + notes.right(4000), "GIF");
        process->deleteLater();
    };
    if (process->state() == QProcess::NotRunning) {
        finish();
        return;
    }
    connect(process, &QProcess::finished, process, finish);
    ++leaving_;
    connect(process, &QProcess::finished, this, [this] {
        --leaving_;
        emit gone();
    });
    process->closeWriteChannel();
    QTimer::singleShot(GRACE, process, &QProcess::kill);
}

void WorkerLink::read() {
    pending_ += process_->readAllStandardOutput();
    for (qsizetype end = pending_.indexOf('\n'); end >= 0; end = pending_.indexOf('\n')) {
        const auto message = QJsonDocument::fromJson(pending_.left(end)).object();
        pending_.remove(0, end + 1);
        const auto event = message.value("event").toString();
        if (event.isEmpty()) continue;
        const auto *process = process_.data();
        emit received(event, message.value("data").toObject());
        // The receiver may have let this worker go or started another one.
        if (!process || process != process_) return;
    }
}
}
