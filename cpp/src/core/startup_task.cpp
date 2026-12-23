#include <QtSystemDetection>
#ifdef Q_OS_WIN
// C++/WinRT first: Qt's keyword macros must not reach its headers.
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.h>
#endif
#include "core/startup_task.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/package_identity.h"
#ifndef Q_OS_WIN
#include "core/mac_system.h"
#endif
#include <QThread>
#include <memory>

namespace jietuba::startup_task {
namespace {
std::optional<Backend> &test_backend() {
    static std::optional<Backend> backend;
    return backend;
}

QString state_name(State state) {
    switch (state) {
    case State::Disabled: return "Disabled";
    case State::DisabledByUser: return "DisabledByUser";
    case State::Enabled: return "Enabled";
    case State::DisabledByPolicy: return "DisabledByPolicy";
    case State::EnabledByPolicy: return "EnabledByPolicy";
    case State::NeedsApproval: return "NeedsApproval";
    case State::Unavailable: break;
    }
    return "Unavailable";
}

#ifdef Q_OS_WIN
using winrt::Windows::ApplicationModel::StartupTask;
using winrt::Windows::ApplicationModel::StartupTaskState;

State from_windows(StartupTaskState state) {
    switch (state) {
    case StartupTaskState::Disabled: return State::Disabled;
    case StartupTaskState::DisabledByUser: return State::DisabledByUser;
    case StartupTaskState::Enabled: return State::Enabled;
    case StartupTaskState::DisabledByPolicy: return State::DisabledByPolicy;
    case StartupTaskState::EnabledByPolicy: return State::EnabledByPolicy;
    }
    return State::Unavailable;
}

// Blocking waits are not allowed on the UI thread's single-threaded apartment; worker threads
// join the multithreaded one. Tests never reach Windows: without a backend they read Unavailable.
template <typename Call> State call_windows(const char *what, Call call) {
    if (!test_sandbox_dir().isEmpty()) return State::Unavailable;
    try {
        return from_windows(call(StartupTask::GetAsync(TASK_ID).get()));
    } catch (const winrt::hresult_error &e) {
        log_exception(QString("StartupTask %1 failed: 0x%2 %3")
                          .arg(what)
                          .arg(static_cast<quint32>(static_cast<int32_t>(e.code())), 8, 16, QChar('0'))
                          .arg(QString::fromWCharArray(e.message().c_str())),
                      T("设置开机自启"));
    } catch (const std::exception &e) {
        log_exception(e, T("设置开机自启"));
    }
    return State::Unavailable;
}
#else
// The login item is real state of the computer, which tests leave alone.
State call_mac(mac::LoginItem (*call)()) {
    if (!test_sandbox_dir().isEmpty()) return State::Unavailable;
    switch (call()) {
    case mac::LoginItem::On: return State::Enabled;
    case mac::LoginItem::Off: return State::Disabled;
    case mac::LoginItem::NeedsApproval: return State::NeedsApproval;
    case mac::LoginItem::Unavailable: break;
    }
    return State::Unavailable;
}
#endif
}

bool in_use() {
#ifndef Q_OS_WIN
    return true;
#else
    return is_packaged();
#endif
}

bool is_on(State state) { return state == State::Enabled || state == State::EnabledByPolicy; }

bool is_locked(State state) { return state != State::Disabled && state != State::Enabled && state != State::NeedsApproval; }

QString locked_reason(State state) {
    switch (state) {
    case State::DisabledByUser:
        return i18n_tr("Turned off in Windows' Startup apps, so it will not start at sign-in. Turn it back on in Settings > Apps > Startup.", "StartupTask");
    case State::DisabledByPolicy:
    case State::EnabledByPolicy: return i18n_tr("Set by your organization's policy and cannot be changed here.", "StartupTask");
    case State::NeedsApproval: return i18n_tr("Waiting for your approval. Allow jietuba in System Settings > General > Login Items.", "StartupTask");
    default: return {};
    }
}

State query() {
    if (test_backend()) return test_backend()->query();
#ifdef Q_OS_WIN
    return call_windows("GetAsync", [](const StartupTask &task) { return task.State(); });
#else
    return call_mac(&mac::login_item);
#endif
}

State enable() {
#ifdef Q_OS_WIN
    const State state = test_backend() ? test_backend()->enable() : call_windows("RequestEnableAsync", [](const StartupTask &task) { return task.RequestEnableAsync().get(); });
#else
    const State state = test_backend() ? test_backend()->enable() : call_mac(&mac::register_login_item);
#endif
    log_info(T("已请求开启开机自启任务，当前状态: {state}", {{"state", state_name(state)}}), "StartupTask");
    return state;
}

State disable() {
#ifdef Q_OS_WIN
    const State state = test_backend() ? test_backend()->disable() : call_windows("Disable", [](const StartupTask &task) {
        task.Disable();
        return task.State();
    });
#else
    const State state = test_backend() ? test_backend()->disable() : call_mac(&mac::unregister_login_item);
#endif
    log_info(T("已关闭开机自启任务，当前状态: {state}", {{"state", state_name(state)}}), "StartupTask");
    return state;
}

void set_backend_for_test(std::optional<Backend> backend) { test_backend() = std::move(backend); }
}

namespace jietuba {
using startup_task::State;

StartupTaskSwitch::StartupTaskSwitch(QObject *parent) : QObject(parent) {}

void StartupTaskSwitch::refresh() {
    if (!changing_) run(startup_task::query, false);
}

void StartupTaskSwitch::set_on(bool on) {
    if (changing_) return;
    changing_ = true;
    run(on ? startup_task::enable : startup_task::disable, true);
}

void StartupTaskSwitch::request(bool on) {
    if (!state_ || on == startup_task::is_on(*state_)) return;
    if (startup_task::is_locked(*state_)) emit state_changed(*state_);
    else set_on(on);
}

void StartupTaskSwitch::run(std::function<State()> call, bool change) {
    const int id = ++latest_call_;
    auto answer = std::make_shared<State>(State::Unavailable);
    auto *thread = QThread::create([call = std::move(call), answer] { *answer = call(); });
    connect(thread, &QThread::finished, this, [this, id, change, answer] {
        if (change) changing_ = false;
        if (id != latest_call_) return;
        state_ = *answer;
        emit state_changed(*answer);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
}
