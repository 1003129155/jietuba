#include "core/permissions.h"
#include <QtGlobal>
#include <mutex>
#include <utility>

namespace jietuba::permissions {
namespace {
std::function<void(Kind)> &guide() {
    static std::function<void(Kind)> value;
    return value;
}

std::mutex probe_mutex;
std::function<bool(Kind)> &probe() {
    static std::function<bool(Kind)> value;
    return value;
}
}

#ifdef Q_OS_MACOS
// Implemented in mac_permissions.mm.
bool system_allowed(Kind kind);
#else
static bool system_allowed(Kind) { return true; }
void ask_system(Kind) {}
void open_settings(Kind) {}
#endif

bool allowed(Kind kind) {
    std::function<bool(Kind)> replaced;
    {
        const std::lock_guard lock(probe_mutex);
        replaced = probe();
    }
    return replaced ? replaced(kind) : system_allowed(kind);
}

bool ensure(Kind kind) {
    if (allowed(kind)) return true;
    if (guide()) {
        guide()(kind);
    } else {
        ask_system(kind);
        open_settings(kind);
    }
    return false;
}

void set_guide(std::function<void(Kind)> value) { guide() = std::move(value); }

void set_allowed_for_test(std::function<bool(Kind)> value) {
    const std::lock_guard lock(probe_mutex);
    probe() = std::move(value);
}
}
