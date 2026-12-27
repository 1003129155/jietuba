#include "capture/mac_element_finder.h"
#include "core/permissions.h"
#include <QCoreApplication>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

namespace jietuba::mac {
namespace {
using Clock = std::chrono::steady_clock;
// Seconds a single call may wait for the program.
constexpr float CALL_TIMEOUT = 0.35f;
constexpr int MAX_DEPTH = 31;
constexpr CFIndex MAX_CHILDREN = 200;
// How long a tree asked for just now is waited for.
constexpr auto TREE_WAIT = std::chrono::milliseconds(300);

// An owned accessibility object.
class Element {
public:
    Element() = default;
    explicit Element(AXUIElementRef owned) : ref_(owned) {
        if (ref_) AXUIElementSetMessagingTimeout(ref_, CALL_TIMEOUT);
    }
    Element(Element &&other) noexcept : ref_(other.ref_) { other.ref_ = nullptr; }
    Element &operator=(Element &&other) noexcept {
        std::swap(ref_, other.ref_);
        return *this;
    }
    ~Element() {
        if (ref_) CFRelease(ref_);
    }
    AXUIElementRef get() const { return ref_; }
    explicit operator bool() const { return ref_ != nullptr; }
private:
    AXUIElementRef ref_ = nullptr;
};

struct Node {
    std::optional<std::array<int, 4>> frame;
    NSString *role = nil;
    Element parent;
};

// One round trip for all of a node's attributes. False when the program did not answer.
bool read_node(AXUIElementRef element, Node &node) {
    NSArray *names = @[(__bridge id)kAXPositionAttribute, (__bridge id)kAXSizeAttribute, (__bridge id)kAXRoleAttribute, (__bridge id)kAXParentAttribute];
    CFArrayRef raw = nullptr;
    const AXError error = AXUIElementCopyMultipleAttributeValues(element, (__bridge CFArrayRef)names, 0, &raw);
    if (error == kAXErrorCannotComplete) return false;
    NSArray *values = CFBridgingRelease(raw);
    if (error != kAXErrorSuccess || values.count != names.count) return true;
    // A missing attribute comes back as an AXValue holding the error.
    CGPoint position;
    CGSize size;
    if (CFGetTypeID((__bridge CFTypeRef)values[0]) == AXValueGetTypeID() && CFGetTypeID((__bridge CFTypeRef)values[1]) == AXValueGetTypeID()
        && AXValueGetValue((__bridge AXValueRef)values[0], kAXValueTypeCGPoint, &position)
        && AXValueGetValue((__bridge AXValueRef)values[1], kAXValueTypeCGSize, &size) && size.width > 0 && size.height > 0)
        node.frame = std::array<int, 4>{static_cast<int>(std::lround(position.x)), static_cast<int>(std::lround(position.y)),
                                        static_cast<int>(std::lround(position.x + size.width)), static_cast<int>(std::lround(position.y + size.height))};
    if ([values[2] isKindOfClass:NSString.class]) node.role = values[2];
    if (CFGetTypeID((__bridge CFTypeRef)values[3]) == AXUIElementGetTypeID())
        node.parent = Element((AXUIElementRef)CFRetain((__bridge CFTypeRef)values[3]));
    return true;
}

// The hit test of some programs stops at a container; the smallest child holding the point goes further.
Element descend(Element element, int x, int y, bool &timed_out) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(60);
    for (int depth = 0; depth < MAX_DEPTH && Clock::now() < deadline; ++depth) {
        CFIndex count = 0;
        AXError error = AXUIElementGetAttributeValueCount(element.get(), kAXChildrenAttribute, &count);
        CFArrayRef raw = nullptr;
        if (error == kAXErrorSuccess && count > 0 && count <= MAX_CHILDREN)
            error = AXUIElementCopyAttributeValues(element.get(), kAXChildrenAttribute, 0, count, &raw);
        if (error == kAXErrorCannotComplete) timed_out = true;
        if (error != kAXErrorSuccess || !raw) break;
        NSArray *children = CFBridgingRelease(raw);
        Element best;
        long long best_area = 0;
        for (id child in children) {
            if (Clock::now() > deadline) break;
            Element candidate((AXUIElementRef)CFRetain((__bridge CFTypeRef)child));
            Node node;
            if (!read_node(candidate.get(), node)) {
                timed_out = true;
                return element;
            }
            if (!node.frame) continue;
            const auto &f = *node.frame;
            const long long area = static_cast<long long>(f[2] - f[0]) * (f[3] - f[1]);
            // A closed menu keeps its frame.
            if (f[0] <= x && x < f[2] && f[1] <= y && y < f[3] && (!best || area < best_area) && ![node.role isEqualToString:@"AXMenu"]) {
                best = std::move(candidate);
                best_area = area;
            }
        }
        if (!best) break;
        element = std::move(best);
    }
    return element;
}

std::vector<MSAAElementSnapshot> read_chain(const Element &application, const ElementTarget &target, int x, int y, bool &timed_out) {
    AXUIElementRef raw = nullptr;
    const AXError error = AXUIElementCopyElementAtPosition(application.get(), static_cast<float>(x), static_cast<float>(y), &raw);
    if (error == kAXErrorCannotComplete) timed_out = true;
    if (error != kAXErrorSuccess || !raw) return {};
    Element element = descend(Element(raw), x, y, timed_out);
    // Every further read would wait out the timeout again.
    if (timed_out) return {};
    std::vector<ElementFrame> frames;
    bool windowed = false, ours = false;
    for (int depth = 0; depth < MAX_DEPTH && element; ++depth) {
        Node node;
        if (!read_node(element.get(), node)) {
            timed_out = true;
            break;
        }
        if ([node.role isEqualToString:@"AXApplication"]) break;
        if (node.frame) {
            const bool window = [node.role isEqualToString:@"AXWindow"];
            const bool surface = window || [node.role isEqualToString:@"AXSheet"] || [node.role isEqualToString:@"AXPopover"] || [node.role isEqualToString:@"AXDrawer"];
            if (surface) {
                windowed = true;
                ours = ours || element_in_window(target.window, *node.frame);
            }
            frames.push_back({*node.frame, window || [node.role isEqualToString:@"AXScrollArea"]});
        }
        element = std::move(node.parent);
    }
    // A menu that closed meanwhile leaves the hit test with the window underneath.
    if (windowed && !ours) return {};
    return element_levels(frames, x, y);
}

struct Asked {
    pid_t pid;
    // The attributes turned on here, to turn off again.
    std::vector<CFStringRef> turned_on;
};
std::atomic<int> sessions{0};
std::mutex asked_mutex;
std::vector<Asked> asked;

dispatch_queue_t restore_queue() {
    static dispatch_queue_t queue = dispatch_queue_create("jietuba.elements.restore", DISPATCH_QUEUE_SERIAL);
    return queue;
}

void restore_trees() {
    @autoreleasepool {
        const std::lock_guard lock(asked_mutex);
        if (sessions > 0) return;
        for (const auto &entry : asked) {
            const Element application(AXUIElementCreateApplication(entry.pid));
            for (CFStringRef name : entry.turned_on) AXUIElementSetAttributeValue(application.get(), name, kCFBooleanFalse);
        }
        asked.clear();
    }
}

// Programs built on a browser engine keep a framework of that naming.
bool browser_engine(NSRunningApplication *running) {
    NSURL *frameworks = [running.bundleURL URLByAppendingPathComponent:@"Contents/Frameworks"];
    if (!frameworks) return false;
    for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:frameworks.path error:nil])
        if ([name hasSuffix:@" Framework.framework"]) return true;
    return false;
}

AXError read_switch(const Element &application, CFStringRef name, bool &on) {
    CFTypeRef value = nullptr;
    const AXError error = AXUIElementCopyAttributeValue(application.get(), name, &value);
    on = value && CFEqual(value, kCFBooleanTrue);
    if (value) CFRelease(value);
    return error;
}

// True when a tree was turned on by this call.
bool ask_for_tree(pid_t pid, const Element &application) {
    const std::lock_guard lock(asked_mutex);
    if (sessions == 0 || std::any_of(asked.begin(), asked.end(), [pid](const Asked &entry) { return entry.pid == pid; })) return false;
    Asked entry{pid, {}};
    std::vector<CFStringRef> names{CFSTR("AXManualAccessibility")};
    // This one changes how a program moves its windows, so only the engines that need it get it.
    if (browser_engine([NSRunningApplication runningApplicationWithProcessIdentifier:pid])) names.push_back(CFSTR("AXEnhancedUserInterface"));
    for (CFStringRef name : names) {
        bool on = false;
        if (read_switch(application, name, on) == kAXErrorCannotComplete) break;
        if (on) continue;
        // Some programs answer with an error and turn it on all the same.
        if (AXUIElementSetAttributeValue(application.get(), name, kCFBooleanTrue) != kAXErrorSuccess) read_switch(application, name, on);
        else on = true;
        if (on) entry.turned_on.push_back(name);
    }
    const bool turned_on = !entry.turned_on.empty();
    asked.push_back(std::move(entry));
    return turned_on;
}
}

QRect dock_bar(int pid) {
    @autoreleasepool {
        if (!permissions::allowed(permissions::Kind::Accessibility)) return {};
        const Element dock(AXUIElementCreateApplication(pid));
        CFTypeRef children = nullptr;
        if (AXUIElementCopyAttributeValue(dock.get(), kAXChildrenAttribute, &children) != kAXErrorSuccess) return {};
        for (id child in (NSArray *)CFBridgingRelease(children)) {
            const Element element((AXUIElementRef)CFRetain((__bridge CFTypeRef)child));
            Node node;
            if (read_node(element.get(), node) && node.frame && [node.role isEqualToString:@"AXList"]) {
                const auto &f = *node.frame;
                return QRect(f[0], f[1], f[2] - f[0], f[3] - f[1]);
            }
        }
        return {};
    }
}

ElementTarget element_target(quintptr number) {
    @autoreleasepool {
        ElementTarget target;
        if (!permissions::allowed(permissions::Kind::Accessibility)) return target;
        const void *ids[] = {reinterpret_cast<const void *>(number)};
        CFArrayRef wanted = CFArrayCreate(nullptr, ids, 1, nullptr);
        NSArray<NSDictionary *> *list = CFBridgingRelease(CGWindowListCreateDescriptionFromArray(wanted));
        CFRelease(wanted);
        NSDictionary *window = list.firstObject;
        CGRect bounds;
        if (!window || !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)window[(__bridge NSString *)kCGWindowBounds], &bounds)) return target;
        pid_t pid = [window[(__bridge NSString *)kCGWindowOwnerPID] intValue];
        // The menu bar is drawn by the system; its items belong to the program that owns it.
        if ([window[(__bridge NSString *)kCGWindowLayer] intValue] == kCGMainMenuWindowLevel
            && [window[(__bridge NSString *)kCGWindowOwnerName] isEqualToString:@"Window Server"])
            pid = NSWorkspace.sharedWorkspace.menuBarOwningApplication.processIdentifier;
        // Our own windows would answer from the thread that is busy with the capture.
        if (pid <= 0 || pid == NSProcessInfo.processInfo.processIdentifier) return target;
        target.pid = pid;
        target.program = QString::fromNSString([NSRunningApplication runningApplicationWithProcessIdentifier:pid].executableURL.lastPathComponent ?: @"");
        target.window = {static_cast<int>(std::lround(bounds.origin.x)), static_cast<int>(std::lround(bounds.origin.y)),
                         static_cast<int>(std::lround(CGRectGetMaxX(bounds))), static_cast<int>(std::lround(CGRectGetMaxY(bounds)))};
        return target;
    }
}

std::vector<MSAAElementSnapshot> read_elements(const ElementTarget &target, int x, int y, bool &timed_out) {
    @autoreleasepool {
        timed_out = false;
        const Element application(AXUIElementCreateApplication(target.pid));
        const bool fresh = ask_for_tree(target.pid, application);
        const auto deadline = Clock::now() + TREE_WAIT;
        auto levels = read_chain(application, target, x, y, timed_out);
        // A tree asked for just now arrives a moment later; until then the hit is no finer than the window.
        while (fresh && !timed_out && Clock::now() < deadline && (levels.empty() || levels.front().rect == target.window)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            levels = read_chain(application, target, x, y, timed_out);
        }
        return levels;
    }
}

void begin_element_session() {
    static const bool registered = [] {
        // A process that ends right after its capture still hands the trees back.
        qAddPostRoutine([] {
            dispatch_group_t group = dispatch_group_create();
            dispatch_group_async(group, restore_queue(), ^{ restore_trees(); });
            dispatch_group_wait(group, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2));
        });
        return true;
    }();
    Q_UNUSED(registered);
    ++sessions;
}

void end_element_session() {
    if (--sessions > 0) return;
    dispatch_async(restore_queue(), ^{ restore_trees(); });
}
}
