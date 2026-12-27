#pragma once
#include "core/input_engine.h"
#include <functional>
#include <memory>

// The macOS side of input::InputHooks, implemented in mac_input_hooks.mm. An event tap on its own thread
// decides about each event while the engine has to intercept any; it needs the accessibility and input
// monitoring permissions and is installed as soon as they are given. Watching the mouse needs neither
// permission and no tap.
namespace jietuba::mac {
class InputTap {
public:
    using Run = std::function<void(input::Engine &, input::Events &)>;
    // Runs on the locked engine and queues what it emits. Without may_wait it gives up, returning false,
    // when the lock does not come free at once: no system event waits for this program.
    using WithEngine = std::function<bool(const Run &, bool may_wait)>;
    // GUI thread, as the destructor.
    explicit InputTap(WithEngine with_engine);
    ~InputTap();
    InputTap(const InputTap &) = delete;
    InputTap &operator=(const InputTap &) = delete;
    // Looks again at what the engine needs; any thread.
    void sync();
    void set_test_marker(uintptr_t marker);
    bool installed() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}
