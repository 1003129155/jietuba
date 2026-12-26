#include "capture/msaa_element_finder.h"
#include <QPointer>
#include <QScopeGuard>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <list>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#ifdef Q_OS_WIN
#include <windows.h>
#include <oleacc.h>
#include <uiautomation.h>
#include <wrl/client.h>
#elif defined(Q_OS_MACOS)
#include "capture/mac_element_finder.h"
#endif

namespace jietuba {
namespace {
using Rect = std::array<int, 4>;
using Clock = std::chrono::steady_clock;
using Elements = std::vector<MSAAElementSnapshot>;
bool contains(const Rect &r, int x, int y) { return r[0] <= x && x < r[2] && r[1] <= y && y < r[3]; }
long long area(const Rect &r) { return static_cast<long long>(r[2] - r[0]) * (r[3] - r[1]); }
}

std::vector<MSAAElementSnapshot> element_levels(const std::vector<ElementFrame> &frames, int x, int y) {
    Elements result;
    for (size_t i = 0; i < frames.size(); ++i) {
        Rect rect = frames[i].rect;
        for (size_t outer = i + 1; outer < frames.size(); ++outer) {
            if (!frames[outer].clips) continue;
            const auto &clip = frames[outer].rect;
            rect = {(std::max)(rect[0], clip[0]), (std::max)(rect[1], clip[1]), (std::min)(rect[2], clip[2]), (std::min)(rect[3], clip[3])};
        }
        if (!contains(rect, x, y) || std::any_of(result.begin(), result.end(), [&](const auto &level) { return level.rect == rect; })) continue;
        result.push_back({rect, static_cast<int>(result.size())});
    }
    return result;
}

bool element_in_window(const std::array<int, 4> &window, const std::array<int, 4> &surface) {
    // Frames are rounded from fractions, and a surface may be a sheet or popover inside its window.
    constexpr int SLACK = 2;
    return surface[0] >= window[0] - SLACK && surface[1] >= window[1] - SLACK && surface[2] <= window[2] + SLACK && surface[3] <= window[3] + SLACK;
}

struct MSAARequest {
    quintptr hwnd;
    int x, y;
    std::shared_ptr<MSAASession> session;
    quint64 sequence;
    bool settle = false, parents = false;
    double elapsed_ms = 0;
};
struct MSAAReply {
    MSAARequest request;
    Elements answer;
    QString error;
};
struct MSAASession {
    std::mutex lock;
    std::deque<MSAAReply> replies;
    std::set<quintptr> checked_windows, slow_windows;
    std::function<void()> notify;
    MSAAQuery query;
    std::atomic<bool> cancelled{false};
    std::atomic<quint64> latest{0};
};

namespace {
#ifdef Q_OS_WIN
using Microsoft::WRL::ComPtr;
struct Variant {
    VARIANT value;
    Variant() { VariantInit(&value); }
    ~Variant() { VariantClear(&value); }
};
VARIANT child_variant(long child) {
    VARIANT result;
    VariantInit(&result);
    result.vt = VT_I4;
    result.lVal = child;
    return result;
}
std::optional<Rect> location(IAccessible *node, long child = 0) {
    long left = 0, top = 0, width = 0, height = 0;
    if (!node || FAILED(node->accLocation(&left, &top, &width, &height, child_variant(child))) || width <= 0 || height <= 0)
        return std::nullopt;
    return Rect{static_cast<int>(left), static_cast<int>(top), static_cast<int>(left + width), static_cast<int>(top + height)};
}
struct Hit {
    ComPtr<IAccessible> node;
    long child = 0;
};
class MSAABackend {
public:
    MSAABackend() {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) throw std::runtime_error("CoInitializeEx failed");
    }
    ~MSAABackend() {
        automation_.Reset();
        CoUninitialize();
    }
    Elements query(const MSAARequest &request) {
        auto session = request.session;
        const auto hwnd = reinterpret_cast<HWND>(request.hwnd);
        bool slow = false, first = false;
        {
            std::lock_guard guard(session->lock);
            slow = session->slow_windows.count(request.hwnd) != 0;
            first = session->checked_windows.insert(request.hwnd).second;
        }
        if (slow || IsHungAppWindow(hwnd) || over_scroll_bar_control(hwnd, request.x, request.y))
            return native_chain(hwnd, request.x, request.y);
        if (first) {
            DWORD_PTR reply = 0;
            if (!SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_BLOCK | SMTO_ABORTIFHUNG, 50, &reply)) {
                std::lock_guard guard(session->lock);
                session->slow_windows.insert(request.hwnd);
                return native_chain(hwnd, request.x, request.y);
            }
        }
        const auto begin = Clock::now();
        const auto mark_slow = qScopeGuard([&] {
            if (!request.parents && Clock::now() - begin > std::chrono::milliseconds(300)) {
                std::lock_guard guard(session->lock);
                session->slow_windows.insert(request.hwnd);
            }
        });
        Elements result;
        try {
            auto root_node = root(hwnd);
            if (!root_node) return native_chain(hwnd, request.x, request.y);
            auto hit_node = hit(root_node.Get(), request.x, request.y);
            wchar_t class_name[256]{};
            GetClassNameW(hwnd, class_name, 256);
            const QString name = QString::fromWCharArray(class_name);
            const bool browser = name.startsWith("Chrome_WidgetWin") || name.startsWith("MozillaWindowClass");
            if (browser) {
                // Chromium answers a point away from its last hit from the cached tree, often with an
                // outer pane that reports no children, and has the exact hit ready about 10 ms later.
                const auto first_rect = location(hit_node.node.Get(), hit_node.child);
                std::this_thread::sleep_for(std::chrono::milliseconds(BROWSER_SETTLE_MS));
                try {
                    auto second = hit(root_node.Get(), request.x, request.y);
                    const auto second_rect = location(second.node.Get(), second.child);
                    if (second_rect && second_rect != first_rect && contains(*second_rect, request.x, request.y)
                        && (!first_rect || child_count(second.node.Get()) == 0 || area(*second_rect) < area(*first_rect)))
                        hit_node = std::move(second);
                } catch (const std::exception &) {}
            }
            auto rect = location(hit_node.node.Get(), hit_node.child);
            if (browser && rect) {
                if (auto rendered = renderer_hit(hwnd, *rect, hit_node.child, request.x, request.y)) {
                    root_node = rendered->first;
                    hit_node = std::move(rendered->second);
                    rect = location(hit_node.node.Get(), hit_node.child);
                }
            }
            // The leaf must be the first level of the parent chain, or a refresh that drops a
            // location-less hit (an inactive Chromium tree) replaces the chain and the frame flickers.
            if (request.parents) result = parents(root_node.Get(), hit_node, request.x, request.y);
            else if (rect && contains(*rect, request.x, request.y)) result.push_back({*rect, 0});
            else result = parents(root_node.Get(), hit_node, request.x, request.y, 1);
        } catch (const std::exception &) {
            result = native_chain(hwnd, request.x, request.y);
        }
        return result;
    }
    // Window rectangles under the point, innermost first; asks the windows' owners nothing.
    static Elements native_chain(HWND hwnd, int x, int y) {
        Elements result;
        std::set<HWND> seen;
        for (int depth = 0; depth < MAX_DEPTH; ++depth) {
            if (!seen.insert(hwnd).second) break;
            RECT rect{};
            if (!GetWindowRect(hwnd, &rect)) break;
            Rect bounds{rect.left, rect.top, rect.right, rect.bottom};
            if (contains(bounds, x, y)) result.push_back({bounds, 0});
            POINT point{x, y};
            if (!ScreenToClient(hwnd, &point)) break;
            const auto child = ChildWindowFromPointEx(hwnd, point, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
            if (!child || child == hwnd) break;
            hwnd = child;
        }
        std::reverse(result.begin(), result.end());
        for (int i = 0; i < static_cast<int>(result.size()); ++i) result[i].order = i;
        return result;
    }
private:
    static constexpr int MAX_DEPTH = 31;
    static constexpr int BROWSER_SETTLE_MS = 8;
    static ComPtr<IAccessible> root(HWND hwnd) {
        ComPtr<IAccessible> result;
        AccessibleObjectFromWindow(hwnd, OBJID_WINDOW, __uuidof(IAccessible), reinterpret_cast<void **>(result.GetAddressOf()));
        return result;
    }
    static long child_count(IAccessible *node) {
        long count = -1;
        node->get_accChildCount(&count);
        return count;
    }
    static Hit hit(IAccessible *root_node, int x, int y) {
        Hit result{root_node, 0};
        std::set<IAccessible *> seen;
        // Holding every node visited keeps a released node's address from being taken by a later one.
        std::vector<ComPtr<IAccessible>> visited;
        for (int depth = 0; depth < MAX_DEPTH; ++depth) {
            if (!seen.insert(result.node.Get()).second) break;
            visited.push_back(result.node);
            Variant answer;
            if (FAILED(result.node->accHitTest(x, y, &answer.value))) throw std::runtime_error("accHitTest failed");
            if (answer.value.vt == VT_EMPTY || answer.value.vt == VT_I4) {
                result.child = answer.value.vt == VT_I4 ? answer.value.lVal : 0;
                return result;
            }
            ComPtr<IAccessible> next;
            if (answer.value.vt != VT_DISPATCH || !answer.value.pdispVal
                || FAILED(answer.value.pdispVal->QueryInterface(IID_PPV_ARGS(&next))))
                throw std::runtime_error("accHitTest returned no accessible object");
            result.node = std::move(next);
        }
        return result;
    }
    static Elements parents(IAccessible *root_node, Hit node, int x, int y, size_t limit = SIZE_MAX) {
        const auto root_rect = location(root_node);
        const auto deadline = Clock::now() + std::chrono::milliseconds(40);
        Elements result;
        std::set<std::pair<IAccessible *, long>> seen;
        // Holding every node visited keeps a released node's address from being taken by a later one.
        std::vector<ComPtr<IAccessible>> visited;
        for (int depth = 0; depth < MAX_DEPTH; ++depth) {
            if (result.size() >= limit || (!result.empty() && Clock::now() > deadline)) break;
            if (!seen.emplace(node.node.Get(), node.child).second) break;
            visited.push_back(node.node);
            const auto rect = location(node.node.Get(), node.child);
            if (rect && contains(*rect, x, y) && std::none_of(result.begin(), result.end(), [&](const auto &r) { return r.rect == *rect; }))
                result.push_back({*rect, static_cast<int>(result.size())});
            if ((rect && root_rect && *rect == *root_rect) || (node.node.Get() == root_node && node.child == 0)) break;
            if (node.child) node.child = 0;
            else {
                ComPtr<IDispatch> parent;
                ComPtr<IAccessible> accessible;
                if (FAILED(node.node->get_accParent(&parent)) || !parent || FAILED(parent.As(&accessible))) break;
                node.node = std::move(accessible);
            }
        }
        return result;
    }
    // MSAA reads a scroll bar control through USER32's GetScrollBarInfo(OBJID_CLIENT), which follows a pointer
    // valid only in the control's own process: for another process's control the read faults in this one.
    // RealGetWindowClass also names a scroll bar superclassed under another class name.
    static bool over_scroll_bar_control(HWND hwnd, int x, int y) {
        std::set<HWND> seen;
        for (int depth = 0; depth < MAX_DEPTH && hwnd && seen.insert(hwnd).second; ++depth) {
            wchar_t name[16]{};
            RealGetWindowClassW(hwnd, name, 16);
            if (QString::fromWCharArray(name) == "ScrollBar") return true;
            POINT point{x, y};
            if (!ScreenToClient(hwnd, &point)) break;
            hwnd = ChildWindowFromPointEx(hwnd, point, CWP_SKIPINVISIBLE);
        }
        return false;
    }
    static bool is_renderer(HWND hwnd, const Rect &coarse) {
        wchar_t name[256]{};
        GetClassNameW(hwnd, name, 256);
        RECT rect{};
        return QString::fromWCharArray(name) == "Chrome_RenderWidgetHostHWND" && GetWindowRect(hwnd, &rect)
            && coarse == Rect{rect.left, rect.top, rect.right, rect.bottom};
    }
    static HWND find_renderer(HWND hwnd, const Rect &coarse, int x, int y) {
        const HWND top = hwnd;
        std::set<HWND> seen;
        for (int depth = 0; depth < MAX_DEPTH; ++depth) {
            if (!seen.insert(hwnd).second) break;
            POINT point{x, y};
            if (!ScreenToClient(hwnd, &point)) break;
            // A transparent renderer still owns the accessibility tree.
            const auto child = ChildWindowFromPointEx(hwnd, point, CWP_SKIPINVISIBLE);
            if (!child || child == hwnd) break;
            hwnd = child;
            if (is_renderer(hwnd, coarse)) return hwnd;
        }
        // Some Electron builds keep the renderer window hidden; it still serves the tree.
        // Only an unambiguous match is used, since hidden browser tabs share the same bounds.
        struct Search { const Rect *coarse; std::vector<HWND> found; } search{&coarse, {}};
        EnumChildWindows(top, [](HWND child, LPARAM param) -> BOOL {
            auto *s = reinterpret_cast<Search *>(param);
            if (is_renderer(child, *s->coarse)) s->found.push_back(child);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&search));
        return search.found.size() == 1 ? search.found.front() : nullptr;
    }
    // Chromium builds its web tree only after a UI Automation client asks for content;
    // MSAA calls alone leave the document without a location.
    bool wake_renderer(HWND renderer) {
        if (!woken_.insert(renderer).second) return false;
        if (!automation_ && FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation_))))
            return false;
        ComPtr<IUIAutomationElement> element;
        ComPtr<IUIAutomationCondition> condition;
        ComPtr<IUIAutomationElementArray> children;
        return SUCCEEDED(automation_->ElementFromHandle(renderer, &element)) && element
            && SUCCEEDED(automation_->CreateTrueCondition(&condition))
            && SUCCEEDED(element->FindAll(TreeScope_Children, condition.Get(), &children));
    }
    std::optional<std::pair<ComPtr<IAccessible>, Hit>> renderer_hit(HWND hwnd, const Rect &coarse, long child_id, int x, int y) {
        if (child_id) return std::nullopt;
        RECT client{};
        POINT origin{};
        if (!GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &origin)
            || coarse != Rect{origin.x, origin.y, origin.x + client.right, origin.y + client.bottom}) return std::nullopt;
        const HWND renderer_hwnd = find_renderer(hwnd, coarse, x, y);
        if (!renderer_hwnd) return std::nullopt;
        auto renderer = root(renderer_hwnd);
        if (!renderer) return std::nullopt;
        bool inactive = false;
        const auto attempt = [&]() -> std::optional<Hit> {
            try {
                auto candidate = hit(renderer.Get(), x, y);
                const auto bounds = location(candidate.node.Get(), candidate.child);
                inactive = !bounds;
                if (bounds && contains(*bounds, x, y) && coarse[0] <= (*bounds)[0] && coarse[1] <= (*bounds)[1]
                    && (*bounds)[2] <= coarse[2] && (*bounds)[3] <= coarse[3])
                    return candidate;
            } catch (const std::exception &) {}
            return std::nullopt;
        };
        auto found = attempt();
        if (!found && inactive && wake_renderer(renderer_hwnd)) {
            // The tree arrives about 50 ms later; waiting here lets the first frame use it.
            const auto deadline = Clock::now() + std::chrono::milliseconds(150);
            const auto settled = [&] { return found && location(found->node.Get(), found->child) != coarse; };
            while (!settled() && Clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                found = attempt();
            }
        }
        if (!found) return std::nullopt;
        return std::make_pair(std::move(renderer), std::move(*found));
    }
    ComPtr<IUIAutomation> automation_;
    std::set<HWND> woken_;
};
// The process owning a window: its executable's file name, and whether it has crashed since. This
// process is left unnamed, so its own windows are never excluded or reported.
struct TargetProcess {
    explicit TargetProcess(DWORD id) {
        if (!id || id == GetCurrentProcessId()) return;
        handle = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
        std::array<wchar_t, 1024> path{};
        DWORD size = static_cast<DWORD>(path.size());
        if (handle && QueryFullProcessImageNameW(handle, 0, path.data(), &size))
            program = QString::fromWCharArray(path.data(), static_cast<int>(size)).section('\\', -1);
    }
    ~TargetProcess() {
        if (handle) CloseHandle(handle);
    }
    TargetProcess(const TargetProcess &) = delete;
    TargetProcess &operator=(const TargetProcess &) = delete;
    // Ended with an exception status, as a crash leaves it; a normal exit or a kill does not count, nor -1,
    // which programs exit with on their own. A call into a process that ends can return before the process is
    // signalled; its window is gone by then.
    bool crashed(HWND window) const {
        DWORD code = 0;
        if (!handle || WaitForSingleObject(handle, IsWindow(window) ? 0 : 200) != WAIT_OBJECT_0 || !GetExitCodeProcess(handle, &code)) return false;
        return ((code & 0xC0000000) == 0xC0000000 && code != 0xFFFFFFFF) || code == STATUS_BREAKPOINT;
    }
    HANDLE handle = nullptr;
    QString program;
};
#endif

class PointService {
public:
    static PointService &instance() {
        // A stuck provider must not prevent process exit.
        static auto *service = new PointService;
        return *service;
    }
    void submit(MSAARequest request) {
        {
            std::lock_guard guard(lock_);
            if (request.session->cancelled) return;
            request.session->latest = request.sequence;
            queue_.erase(std::remove_if(queue_.begin(), queue_.end(), [&](const auto &old) {
                return old.session == request.session || old.session->cancelled;
            }), queue_.end());
            queue_.push_back(std::move(request));
        }
        condition_.notify_one();
    }
private:
    // Cross-process accessibility calls have no timeout. A call outlasting STALL is answered from window
    // rectangles, its process gets no further calls until it returns, and another thread takes its place.
    // One outlasting TROUBLE has held the program's interface that long, and the program is reported.
    static constexpr auto STALL = std::chrono::milliseconds(500);
    static constexpr auto TROUBLE = std::chrono::seconds(5);
    static constexpr int THREADS = 2, MAX_THREADS = 8;
    struct Call {
        MSAARequest request;
        quint32 process = 0;
        QString program;
        Clock::time_point begin;
        bool stalled = false, reported = false;
        bool watched() const { return !stalled || (!reported && !program.isEmpty()); }
    };
    PointService() {
        std::lock_guard guard(lock_);
        for (int i = 0; i < THREADS; ++i) start_thread();
#ifdef Q_OS_WIN
        std::thread([this] { watch(); }).detach();
#endif
    }
    void start_thread() {
        ++threads_;
        std::thread([this] { run(); }).detach();
    }
    int stalled_calls() const {
        return static_cast<int>(std::count_if(calls_.begin(), calls_.end(), [](const Call &call) { return call.stalled; }));
    }
    static void deliver(MSAARequest request, Elements answer, QString error) {
        auto session = request.session;
        std::lock_guard guard(session->lock);
        if (!session->cancelled && request.sequence == session->latest) {
            session->replies.push_back({std::move(request), std::move(answer), std::move(error)});
            if (session->notify) session->notify();
        }
    }
    void run() {
#ifdef Q_OS_WIN
        std::unique_ptr<MSAABackend> backend;
        try { backend = std::make_unique<MSAABackend>(); } catch (const std::exception &) {}
#endif
        while (true) {
            MSAARequest request;
            {
                std::unique_lock guard(lock_);
                condition_.wait(guard, [this] { return !queue_.empty(); });
                request = std::move(queue_.front());
                queue_.pop_front();
            }
            auto session = request.session;
            if (session->cancelled || request.sequence != session->latest) continue;
            Elements answer;
            QString error;
            const auto begin = Clock::now();
            std::optional<std::list<Call>::iterator> call;
#ifdef Q_OS_WIN
            std::optional<TargetProcess> target;
#endif
            try {
                if (session->query) answer = session->query(request.hwnd, request.x, request.y, request.parents);
#ifdef Q_OS_WIN
                else {
                    const auto hwnd = reinterpret_cast<HWND>(request.hwnd);
                    DWORD process = 0;
                    GetWindowThreadProcessId(hwnd, &process);
                    target.emplace(process);
                    bool window_only = ElementExclusions::instance().excludes(target->program);
                    if (!window_only) {
                        std::lock_guard guard(lock_);
                        window_only = process && std::any_of(calls_.begin(), calls_.end(), [&](const Call &other) {
                            return other.stalled && other.process == process;
                        });
                        if (!window_only) call = calls_.insert(calls_.end(), {request, static_cast<quint32>(process), target->program, begin});
                    }
                    if (call) watched_.notify_one();
                    if (window_only) answer = MSAABackend::native_chain(hwnd, request.x, request.y);
                    else {
                        if (!backend) backend = std::make_unique<MSAABackend>();
                        answer = backend->query(request);
                    }
                }
#elif defined(Q_OS_MACOS)
                else {
                    bool silent = false;
                    {
                        std::lock_guard guard(session->lock);
                        silent = session->slow_windows.count(request.hwnd) != 0;
                    }
                    const auto target = silent ? mac::ElementTarget{} : mac::element_target(request.hwnd);
                    if (target.pid && !ElementExclusions::instance().excludes(target.program)) {
                        bool timed_out = false;
                        answer = mac::read_elements(target, request.x, request.y, timed_out);
                        // Not asked again this session: each call would cost its whole timeout.
                        if (timed_out) {
                            std::lock_guard guard(session->lock);
                            session->slow_windows.insert(request.hwnd);
                        }
                    }
                }
#endif
            } catch (const std::exception &e) { error = QString::fromUtf8(e.what()); }
            request.elapsed_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
            if (call) {
                bool answered = false, reported = false;
                {
                    std::lock_guard guard(lock_);
                    answered = (*call)->stalled;
                    reported = (*call)->reported;
                    calls_.erase(*call);
                }
#ifdef Q_OS_WIN
                if (!reported && !target->program.isEmpty() && target->crashed(reinterpret_cast<HWND>(request.hwnd))) emit ElementExclusions::instance().troubled(target->program);
#endif
                if (answered) {
                    std::lock_guard guard(lock_);
                    if (threads_ - stalled_calls() > THREADS) {
                        --threads_;
                        return;
                    }
                    continue;
                }
            }
            deliver(std::move(request), std::move(answer), std::move(error));
        }
    }
#ifdef Q_OS_WIN
    void watch() {
        std::unique_lock guard(lock_);
        while (true) {
            watched_.wait(guard, [this] { return std::any_of(calls_.begin(), calls_.end(), [](const Call &call) { return call.watched(); }); });
            watched_.wait_for(guard, STALL / 5);
            const auto now = Clock::now();
            std::vector<MSAARequest> overdue;
            QStringList troubled;
            for (auto &call : calls_) {
                if (!call.reported && !call.program.isEmpty() && now - call.begin >= TROUBLE) {
                    call.reported = true;
                    troubled.append(call.program);
                }
                if (call.stalled || now - call.begin < STALL) continue;
                call.stalled = true;
                overdue.push_back(call.request);
                overdue.back().elapsed_ms = std::chrono::duration<double, std::milli>(now - call.begin).count();
            }
            while (threads_ - stalled_calls() < THREADS && threads_ < MAX_THREADS) start_thread();
            guard.unlock();
            for (auto &request : overdue) {
                const auto hwnd = reinterpret_cast<HWND>(request.hwnd);
                const int x = request.x, y = request.y;
                deliver(std::move(request), MSAABackend::native_chain(hwnd, x, y), {});
            }
            for (const auto &program : troubled) emit ElementExclusions::instance().troubled(program);
            guard.lock();
        }
    }
#endif
    std::mutex lock_;
    std::condition_variable condition_, watched_;
    std::deque<MSAARequest> queue_;
    std::list<Call> calls_;
    int threads_ = 0;
};
}

void prepare_point_detection() { PointService::instance(); }

ElementExclusions &ElementExclusions::instance() {
    // Query threads outlive static destruction.
    static auto *exclusions = new ElementExclusions;
    return *exclusions;
}
void ElementExclusions::set_programs(const QStringList &programs) {
    QSet<QString> names;
    for (const auto &program : programs)
        if (!program.trimmed().isEmpty()) names.insert(program.trimmed().toLower());
    std::lock_guard guard(lock_);
    programs_ = std::move(names);
}
bool ElementExclusions::excludes(const QString &program) const {
    if (program.isEmpty()) return false;
    std::lock_guard guard(lock_);
    return programs_.contains(program.toLower());
}

MSAAElementFinder::MSAAElementFinder(QObject *parent, MSAAQuery query) : QObject(parent), session_(std::make_shared<MSAASession>()) {
    session_->query = std::move(query);
#ifdef Q_OS_MACOS
    mac::begin_element_session();
#endif
    session_->notify = [this] { QMetaObject::invokeMethod(this, [this] { drain_results(); }, Qt::QueuedConnection); };
    settle_timer_.setSingleShot(true);
    settle_timer_.setInterval(40);
    connect(&settle_timer_, &QTimer::timeout, this, [this] {
        if (!closed_ && desired_ && !inflight_) enqueue(true, true);
    });
    // A query outlasting this is a slow provider: the caller falls back to the coarser levels it has.
    hold_timer_.setSingleShot(true);
    hold_timer_.setInterval(HOLD_MS);
    connect(&hold_timer_, &QTimer::timeout, this, [this] {
        if (!closed_ && desired_) emit cache_updated(desired_->hwnd);
    });
    prepare_point_detection();
}
MSAAElementFinder::~MSAAElementFinder() { close(); }
bool MSAAElementFinder::leaf_covers(const Point &point) const {
    return answer_point_ && answer_point_->hwnd == point.hwnd && !answer_.empty() && answer_.front().contains(point.x, point.y);
}
void MSAAElementFinder::request_refresh_if_needed(quintptr hwnd, int x, int y) {
    const Point point{hwnd, x, y};
    if (closed_ || !hwnd || (desired_ && *desired_ == point)) return;
    desired_ = point;
    settle_timer_.stop();
    // Timed only while the pointer is outside every answered control: a parent-chain
    // query for a covered point must not cut the wheel's wait for it short.
    if (!leaf_covers(point) && !hold_timer_.isActive()) hold_timer_.start();
    if (!inflight_) enqueue();
}
void MSAAElementFinder::enqueue(bool settle, bool parents) {
    ++sequence_;
    inflight_ = true;
    PointService::instance().submit({desired_->hwnd, desired_->x, desired_->y, session_, sequence_, settle, parents});
}
bool MSAAElementFinder::has_parent_chain(quintptr hwnd, int x, int y) const {
    return parents_ready_ && answer_point_ && answer_point_->hwnd == hwnd && !answer_.empty() && answer_.front().contains(x, y);
}
void MSAAElementFinder::request_parent_chain(quintptr hwnd, int x, int y) {
    if (closed_ || has_parent_chain(hwnd, x, y)) return;
    desired_ = Point{hwnd, x, y};
    settle_timer_.stop();
    if (inflight_) parents_wanted_ = true;
    else enqueue(true, true);
}
bool MSAAElementFinder::resolving(quintptr hwnd, int x, int y) const {
    const Point point{hwnd, x, y};
    return !closed_ && inflight_ && desired_ && *desired_ == point && !leaf_covers(point) && hold_timer_.isActive();
}
std::vector<MSAAElementSnapshot> MSAAElementFinder::elements_at(quintptr hwnd, int x, int y, QSize min_size) {
    request_refresh_if_needed(hwnd, x, y);
    Elements result;
    if (closed_ || !answer_point_ || answer_point_->hwnd != hwnd) return result;
    for (const auto &element : answer_)
        if (element.contains(x, y) && element.rect[2] - element.rect[0] >= min_size.width() && element.rect[3] - element.rect[1] >= min_size.height())
            result.push_back(element);
    return result;
}
bool MSAAElementFinder::prepare_at(quintptr hwnd, int x, int y) {
    request_refresh_if_needed(hwnd, x, y);
    drain_results();
    return !closed_ && !inflight_ && answer_point_ && *answer_point_ == Point{hwnd, x, y};
}
void MSAAElementFinder::drain_results() {
    while (!closed_) {
        std::optional<MSAAReply> reply;
        {
            std::lock_guard guard(session_->lock);
            if (session_->replies.empty()) break;
            reply = std::move(session_->replies.front());
            session_->replies.pop_front();
        }
        const auto &request = reply->request;
        if (request.sequence != sequence_) continue;
        const bool same_leaf = !reply->answer.empty() && !answer_.empty() && answer_point_ && answer_point_->hwnd == request.hwnd
            && reply->answer.front().rect == answer_.front().rect;
        if (request.parents || !(same_leaf && parents_ready_)) {
            answer_ = std::move(reply->answer);
            parents_ready_ = request.parents;
        }
        answer_point_ = Point{request.hwnd, request.x, request.y};
        inflight_ = false;
        last_error_ = reply->error;
        last_elapsed_ms_ = request.elapsed_ms;
        // The pointer may have moved while this query ran: follow it with the next one.
        if (desired_ && parents_wanted_) {
            parents_wanted_ = false;
            enqueue(true, true);
        } else if (desired_ && *desired_ != *answer_point_) {
            enqueue();
            if (leaf_covers(*desired_)) hold_timer_.stop();
            else hold_timer_.start();
        } else {
            hold_timer_.stop();
            if (!request.settle) settle_timer_.start();
        }
        const QPointer<MSAAElementFinder> self(this);
        emit cache_updated(request.hwnd);
        if (!self) return;
    }
}
void MSAAElementFinder::close() {
    if (closed_) return;
    closed_ = true;
#ifdef Q_OS_MACOS
    mac::end_element_session();
#endif
    session_->cancelled = true;
    settle_timer_.stop();
    hold_timer_.stop();
    {
        std::lock_guard guard(session_->lock);
        session_->notify = nullptr;
        session_->replies.clear();
    }
    answer_.clear();
    answer_point_.reset();
    desired_.reset();
}
}
