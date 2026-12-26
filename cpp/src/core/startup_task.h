#pragma once
#include <QObject>
#include <QString>
#include <functional>
#include <optional>

namespace jietuba::startup_task {
// The Store package's sign-in entry, the StartupTask its manifest declares. Windows keeps its state;
// once the user turns it off in Windows, only the user can turn it back on.
inline constexpr wchar_t TASK_ID[] = L"JietubaStartup";
// StartupTaskState's values, Unavailable when the system gave no answer, and NeedsApproval for a macOS
// login item the user has yet to allow.
enum class State { Disabled, DisabledByUser, Enabled, DisabledByPolicy, EnabledByPolicy, Unavailable, NeedsApproval };
// The switch shows and changes what the system keeps: the Store build's task, or the macOS login item.
bool in_use();
// Windows starts the program at sign-in.
bool is_on(State state);
// The program cannot change it: the user or a policy decides, or Windows gave no answer.
bool is_locked(State state);
// Why a switch showing the state cannot be changed, or what is left for the user to do; empty otherwise.
QString locked_reason(State state);
// Each call waits for Windows, so it runs off the UI thread. Failures are logged and read as Unavailable.
State query();
// A packaged desktop program is enabled without a prompt, unless the user or a policy turned it off.
State enable();
State disable();
struct Backend {
    std::function<State()> query, enable, disable;
};
// Tests replace the calls to Windows; nullopt restores them.
void set_backend_for_test(std::optional<Backend> backend);
}

namespace jietuba {
// A switch's view of the startup task. Reads and changes run on worker threads, and only the latest
// call's answer is reported, so a read that started before a change cannot undo it.
class StartupTaskSwitch : public QObject {
    Q_OBJECT
public:
    explicit StartupTaskSwitch(QObject *parent = nullptr);
    // Skipped while a change runs: its answer is newer.
    void refresh();
    // Ignored while another change runs; that change's answer resets the switch.
    void set_on(bool on);
    // What a switch the user flipped asks for. Nothing happens before Windows has answered or when the
    // state already matches; a locked task is not changed, and its state is reported again to reset the switch.
    void request(bool on);
    // The last state reported; nullopt until Windows answers.
    std::optional<startup_task::State> state() const { return state_; }
signals:
    void state_changed(jietuba::startup_task::State state);
private:
    void run(std::function<startup_task::State()> call, bool change);
    std::optional<startup_task::State> state_;
    int latest_call_ = 0;
    bool changing_ = false;
};
}
