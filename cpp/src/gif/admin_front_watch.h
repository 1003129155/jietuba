#pragma once
#include <QObject>
#include <functional>
#include <memory>

namespace jietuba {
// Tells when an administrator program is in front of an ordinary instance: Windows keeps the keys typed there from it.
// Looking takes a thread of its own that nothing waits for, since security software can make it slow; at worst nothing is told.
class AdminFrontWatch : public QObject {
    Q_OBJECT
public:
    explicit AdminFrontWatch(QObject *parent = nullptr);
    ~AdminFrontWatch() override;
    void start();
    void set_paused(bool paused);
    void stop();
    // Replaced in tests; called on the thread. The process in front, 0 for none, and whether a process is elevated.
    std::function<quint32()> front_process;
    std::function<bool(quint32 pid)> is_elevated;
    // Between two looks, in milliseconds.
    int interval = 1000;
signals:
    // Once per start.
    void found();
private:
    struct State;
    std::shared_ptr<State> state_;
};
}
