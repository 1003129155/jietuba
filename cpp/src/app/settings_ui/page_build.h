#pragma once
#include <coroutine>
#include <exception>
#include <utility>

class QWidget;

namespace jietuba {
// A settings page under construction. Its builder is a coroutine that pauses between groups with
// `co_await next_piece`, so that a page takes shape a piece at a time without holding up the window; at each
// pause the controls registered so far are complete.
class PageBuild {
public:
    struct promise_type {
        QWidget *page = nullptr;
        std::exception_ptr error;
        PageBuild get_return_object() { return PageBuild(std::coroutine_handle<promise_type>::from_promise(*this)); }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void return_value(QWidget *widget) { page = widget; }
        void unhandled_exception() { error = std::current_exception(); }
    };

    PageBuild(PageBuild &&other) noexcept : handle_(std::exchange(other.handle_, {})) {}
    PageBuild &operator=(PageBuild &&other) noexcept {
        std::swap(handle_, other.handle_);
        return *this;
    }
    ~PageBuild() {
        if (handle_) handle_.destroy();
    }
    bool done() const { return handle_.done(); }
    // Builds the next piece; true while there are more.
    bool step() {
        if (!handle_.done()) handle_.resume();
        if (handle_.promise().error) std::rethrow_exception(std::exchange(handle_.promise().error, {}));
        return !handle_.done();
    }
    // Builds what is left and returns the page.
    QWidget *finish() {
        while (step()) {}
        return handle_.promise().page;
    }
private:
    explicit PageBuild(std::coroutine_handle<promise_type> handle) : handle_(handle) {}
    std::coroutine_handle<promise_type> handle_;
};

inline constexpr std::suspend_always next_piece{};
}
