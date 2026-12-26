#pragma once
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QStringList>

// A worker process that is told what to do and answers in JSON lines. The end of its input
// asks it to finish, so none outlives the application.
namespace jietuba {
class WorkerLink : public QObject {
    Q_OBJECT
public:
    // How long a worker that was let go may take before it is killed.
    static constexpr int GRACE = 5000;
    explicit WorkerLink(QObject *parent = nullptr) : QObject(parent) {}
    ~WorkerLink() override { release(); }
    void start(const QStringList &command);
    void send(const QJsonObject &command);
    // Asks the process to finish and still hears what it reports.
    void end_input();
    // Ends the input and hears nothing more; the process finishes on its own.
    void release();
    bool running() const { return !process_.isNull(); }
    // Processes that were let go and are not over yet.
    int leaving() const { return leaving_; }
    qint64 process_id() const { return process_ ? process_->processId() : 0; }
signals:
    void received(const QString &event, const QJsonObject &data);
    // The process has ended by itself, after its last event.
    void ended();
    // A process that was let go is over, and with it its hold on files.
    void gone();
private:
    void read();
    QPointer<QProcess> process_;
    QByteArray pending_;
    int leaving_ = 0;
};
}
