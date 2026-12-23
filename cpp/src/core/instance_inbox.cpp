#include "core/instance_inbox.h"
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QThread>
#include <iterator>
#include <utility>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "core/mac_system.h"
#include <cstdlib>
#endif

namespace jietuba {
namespace {
// A capture is waited for less than files to pin: past this the process captures by itself.
const RouteOptions ONCE_ROUTE{3000, 1000, 50, {}};

#ifdef Q_OS_WIN
// The class and the marker earlier builds use, so they and this one reach each other's inbox.
constexpr wchar_t INBOX_CLASS[] = L"jietuba.PinRequest";
// Marks a WM_COPYDATA message as a request.
constexpr ULONG_PTR REQUEST_MAGIC = 0x4A544250;
// Large enough for the longest request parse_request takes.
constexpr DWORD MAX_PAYLOAD = 4 * 1024 * 1024;

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW *>(lparam)->lpCreateParams));
    } else if (message == WM_COPYDATA) {
        auto *inbox = reinterpret_cast<InstanceInbox *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        const auto *data = reinterpret_cast<COPYDATASTRUCT *>(lparam);
        if (!inbox || !data || data->dwData != REQUEST_MAGIC || !data->lpData || data->cbData > MAX_PAYLOAD) return FALSE;
        return inbox->receive(QByteArray(static_cast<const char *>(data->lpData), static_cast<qsizetype>(data->cbData))) ? TRUE : FALSE;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

std::wstring mutex_name(const QString &instance_name) { return (QStringLiteral("Local\\jietuba.primary.") + instance_name).toStdWString(); }
#endif
}

QString own_instance_name() {
#ifdef Q_OS_WIN
    wchar_t path[MAX_PATH * 4] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    return QFileInfo(QString::fromWCharArray(path, static_cast<int>(length))).fileName().toLower();
#else
    return QFile::decodeName(getprogname()).toLower();
#endif
}

QString capture_once_inbox_name(const QString &instance_name) { return instance_name + QStringLiteral("#once"); }

#ifdef Q_OS_WIN
InstanceInbox::InstanceInbox(const QString &name) {
    WNDCLASSEXW window_class = {sizeof(window_class)};
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = INBOX_CLASS;
    // A second inbox in one process finds the class registered already.
    RegisterClassExW(&window_class);
    const std::wstring title = name.toStdWString();
    HWND window = CreateWindowExW(0, INBOX_CLASS, title.c_str(), 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, window_class.hInstance, this);
    window_ = window;
    // An instance running as administrator still takes requests from the user's ordinary processes.
    if (window) ChangeWindowMessageFilterEx(window, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
}

InstanceInbox::~InstanceInbox() {
    if (window_) DestroyWindow(static_cast<HWND>(window_));
}
#else
InstanceInbox::InstanceInbox(const QString &name) : window_(mac::open_port(name, [this](const QByteArray &payload) { return receive(payload); })) {}

InstanceInbox::~InstanceInbox() { mac::close_port(window_); }
#endif

namespace {
bool asks_for_capture_or_clipboard(const InstanceRequest &request) { return !std::holds_alternative<PinFiles>(request.action); }
}

void InstanceInbox::set_handler(std::function<void(const InstanceRequest &)> handler) {
    handler_ = std::move(handler);
    auto pending = std::exchange(pending_, {});
    if (handler_)
        for (const auto &request : pending) handler_(request);
}

bool InstanceInbox::receive(const QByteArray &payload) {
    const auto request = parse_request(payload);
    if (!request) return false;
    if (!seen_.remember(request->id)) return true;
    if (handler_) {
        handler_(*request);
        return true;
    }
    if (asks_for_capture_or_clipboard(*request)) std::erase_if(pending_, asks_for_capture_or_clipboard);
    pending_.push_back(*request);
    return true;
}

#ifdef Q_OS_WIN
SendResult send_request(const QString &inbox_name, const InstanceRequest &request, unsigned timeout_ms) {
    const std::wstring name = inbox_name.toStdWString();
    HWND window = FindWindowExW(HWND_MESSAGE, nullptr, INBOX_CLASS, name.c_str());
    if (!window) return SendResult::NoWindow;
    // So the instance may bring a window of its own forward in answer.
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id) AllowSetForegroundWindow(process_id);
    QByteArray payload = pack_request(request);
    COPYDATASTRUCT data = {REQUEST_MAGIC, static_cast<DWORD>(payload.size()), payload.data()};
    DWORD_PTR answer = 0;
    if (!SendMessageTimeoutW(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG, timeout_ms, &answer)) return SendResult::Failed;
    return answer ? SendResult::Delivered : SendResult::Failed;
}
#else
SendResult send_request(const QString &inbox_name, const InstanceRequest &request, unsigned timeout_ms) {
    switch (mac::send_to_port(inbox_name, pack_request(request), timeout_ms)) {
    case mac::PortSend::NoPort: return SendResult::NoWindow;
    case mac::PortSend::Delivered: return SendResult::Delivered;
    case mac::PortSend::Failed: break;
    }
    return SendResult::Failed;
}
#endif

PrimaryInstance::PrimaryInstance(const QString &instance_name) : name_(instance_name) {}

#ifdef Q_OS_WIN
PrimaryInstance::~PrimaryInstance() {
    release();
    if (mutex_) CloseHandle(static_cast<HANDLE>(mutex_));
}

bool PrimaryInstance::try_claim(unsigned wait_ms) {
    if (held_) return true;
    if (!mutex_) mutex_ = CreateMutexW(nullptr, FALSE, mutex_name(name_).c_str());
    // No handle: the mutex belongs to a process this one may not open.
    if (!mutex_) return false;
    const DWORD result = WaitForSingleObject(static_cast<HANDLE>(mutex_), wait_ms);
    // An abandoned mutex is the holder having ended, which is what is waited for.
    held_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    return held_;
}

void PrimaryInstance::release() {
    if (held_ && mutex_) ReleaseMutex(static_cast<HANDLE>(mutex_));
    held_ = false;
}
#else
// A lock file stands in for the mutex; one left by a process that ended is taken over.
PrimaryInstance::~PrimaryInstance() {
    release();
    delete static_cast<QLockFile *>(mutex_);
}

bool PrimaryInstance::try_claim(unsigned wait_ms) {
    if (held_) return true;
    if (!mutex_) {
        auto *lock = new QLockFile(QDir::temp().filePath("jietuba.primary." + name_ + ".lock"));
        lock->setStaleLockTime(0);
        mutex_ = lock;
    }
    held_ = static_cast<QLockFile *>(mutex_)->tryLock(static_cast<int>(wait_ms));
    return held_;
}

void PrimaryInstance::release() {
    if (held_) static_cast<QLockFile *>(mutex_)->unlock();
    held_ = false;
}
#endif

RequestRoute route_request(PrimaryInstance &primary, const InstanceRequest &request, const RouteOptions &options, const QString &instance_name) {
    const QDeadlineTimer deadline(options.deadline_ms);
    bool elevated_started = false;
    while (!deadline.hasExpired()) {
        if (send_request(instance_name, request, options.send_timeout_ms) == SendResult::Delivered) return RequestRoute::Delivered;
        if (primary.try_claim(0)) {
            if (!options.start_elevated || elevated_started) return RequestRoute::Primary;
            // The elevated instance claims the mutex itself, so it is let go first.
            elevated_started = true;
            primary.release();
            if (options.start_elevated()) continue;
            if (primary.try_claim(0)) return RequestRoute::Primary;
        }
        QThread::msleep(options.poll_ms);
    }
    return RequestRoute::TimedOut;
}

bool hand_over_once_request(PrimaryInstance &primary, const InstanceRequest &request, const QString &instance_name) {
    const bool delivered = route_request(primary, request, ONCE_ROUTE, instance_name) == RequestRoute::Delivered ||
                           send_request(capture_once_inbox_name(instance_name), request, ONCE_ROUTE.send_timeout_ms) == SendResult::Delivered;
    primary.release();
    return delivered;
}
}
