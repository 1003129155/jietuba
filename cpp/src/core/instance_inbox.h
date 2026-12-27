#pragma once
#include "core/instance_request.h"
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <functional>
#include <vector>

// Handing requests from a new process to the running instance. The resident instance, the primary one,
// holds a named mutex for as long as it lives and owns a message-only window, its inbox; a process
// started with --pin, --capture or --pin-clipboard sends its request there as a WM_COPYDATA message.
// Qt Network is not linked, and the window needs neither Qt nor a running event loop.
// On macOS the inbox is a named message port of the main run loop, and a lock file stands for the mutex.
namespace jietuba {
// The window's name and the mutex's suffix: this executable's file name in lower case, so the
// lightweight and the full build each reach only their own instance.
QString own_instance_name();

// The inbox of a process started for one capture or clipboard pin while no instance ran. Only requests
// that would start such a process themselves look for it, so the resident instance started meanwhile gets
// every other one.
QString capture_once_inbox_name(const QString &instance_name = own_instance_name());

// A message window that takes requests. Messages are delivered where the window was made, by whatever
// message loop that thread runs; Qt's event loop does.
class InstanceInbox {
public:
    explicit InstanceInbox(const QString &name);
    ~InstanceInbox();
    InstanceInbox(const InstanceInbox &) = delete;
    InstanceInbox &operator=(const InstanceInbox &) = delete;
    bool valid() const { return window_ != nullptr; }
    // Requests received before this was called are delivered now, in order: every file pin, and of the
    // captures and clipboard pins only the last, as repeats of one key press.
    void set_handler(std::function<void(const InstanceRequest &)> handler);
    // The message's payload; false when it is not a request. A request whose id was seen before
    // (the sender timed out and sent it again) is accepted and ignored.
    bool receive(const QByteArray &payload);
private:
    void *window_ = nullptr;
    std::function<void(const InstanceRequest &)> handler_;
    std::vector<InstanceRequest> pending_;
    RecentRequestIds seen_;
};

enum class SendResult {
    // No instance has the window.
    NoWindow,
    // The window did not take the message within the time, or refused it.
    Failed,
    Delivered,
};
// One message to the inbox named inbox_name; waits at most timeout_ms for the answer.
SendResult send_request(const QString &inbox_name, const InstanceRequest &request, unsigned timeout_ms);

// Which process is the primary instance. The holder keeps the mutex until it exits.
class PrimaryInstance {
public:
    explicit PrimaryInstance(const QString &instance_name = own_instance_name());
    ~PrimaryInstance();
    PrimaryInstance(const PrimaryInstance &) = delete;
    PrimaryInstance &operator=(const PrimaryInstance &) = delete;
    // Takes the mutex, waiting up to wait_ms for the holder to let go or end; true once held.
    // A mutex another instance made out of reach (an elevated one) counts as held by someone else.
    bool try_claim(unsigned wait_ms);
    // Only on the thread that claimed.
    void release();
    bool holds() const { return held_; }
private:
    void *mutex_ = nullptr;
    QString name_;
    bool held_ = false;
};

struct RouteOptions {
    unsigned deadline_ms = 10000;
    unsigned send_timeout_ms = 3000;
    unsigned poll_ms = 50;
    // With admin mode on: starts the elevated instance in place of this process; true when it
    // was started and its inbox is to be waited for.
    std::function<bool()> start_elevated;
};
enum class RequestRoute {
    // The primary instance took the request; this process ends.
    Delivered,
    // Nobody was running: this process holds the mutex and is the primary instance.
    Primary,
    // The instance running did not answer within the deadline (it is stuck, or it is starting
    // and never came up).
    TimedOut,
};
// Tries until the deadline: the inbox of the running instance gets the request; with no inbox,
// a free mutex makes this process the primary instance, and a held one means that instance is
// still starting.
RequestRoute route_request(PrimaryInstance &primary, const InstanceRequest &request, const RouteOptions &options = {}, const QString &instance_name = own_instance_name());
// A capture or a clipboard pin goes to the resident instance, waited for a few seconds while it starts, or
// with none to a capture-once process still running; false when neither took it. This process never keeps
// the mutex.
bool hand_over_once_request(PrimaryInstance &primary, const InstanceRequest &request, const QString &instance_name = own_instance_name());
}
