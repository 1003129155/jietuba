#include "core/mac_system.h"
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QPointer>
#include <QTimer>
#include "core/logger.h"
#import <AppKit/AppKit.h>
#import <ServiceManagement/ServiceManagement.h>

@interface JietubaReopenHandler : NSObject
@property(nonatomic, copy) void (^reopen)(void);
- (void)handleReopen:(NSAppleEventDescriptor *)event withReply:(NSAppleEventDescriptor *)reply;
@end

@implementation JietubaReopenHandler
- (void)handleReopen:(NSAppleEventDescriptor *)event withReply:(NSAppleEventDescriptor *)reply {
    if (self.reopen) self.reopen();
}
@end

namespace jietuba::mac {
namespace {
NSURL *file_url(const QString &path) { return [NSURL fileURLWithPath:QFileInfo(path).absoluteFilePath().toNSString()]; }

LoginItem login_item_of(SMAppServiceStatus status) {
    switch (status) {
    case SMAppServiceStatusEnabled: return LoginItem::On;
    case SMAppServiceStatusRequiresApproval: return LoginItem::NeedsApproval;
    // An application never registered reads as not found on some systems.
    case SMAppServiceStatusNotRegistered:
    case SMAppServiceStatusNotFound: return LoginItem::Off;
    }
    return LoginItem::Unavailable;
}

LoginItem change_login_item(bool on) {
    @autoreleasepool {
        SMAppService *service = SMAppService.mainAppService;
        NSError *error = nil;
        const BOOL done = on ? [service registerAndReturnError:&error] : [service unregisterAndReturnError:&error];
        const LoginItem state = login_item_of(service.status);
        // Registering an entry that awaits approval fails, which the state already tells.
        if (!done && state != LoginItem::NeedsApproval)
            log_warning(T("设置开机自启失败: {error}", {{"error", QString::fromNSString(error.localizedDescription)}}), "StartupTask");
        if (on && state == LoginItem::NeedsApproval) [SMAppService openSystemSettingsLoginItems];
        return state;
    }
}

class OpenFiles : public QObject {
public:
    OpenFiles(QObject *parent, std::function<void(const QString &)> open_file) : QObject(parent), open_file_(std::move(open_file)) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() != QEvent::FileOpen) return false;
        const QString file = static_cast<QFileOpenEvent *>(event)->file();
        if (!file.isEmpty()) open_file_(file);
        return true;
    }

private:
    std::function<void(const QString &)> open_file_;
};

struct Port {
    CFMessagePortRef port = nullptr;
    CFRunLoopSourceRef source = nullptr;
    std::function<bool(const QByteArray &)> receive;
};

CFDataRef port_message(CFMessagePortRef, SInt32, CFDataRef data, void *info) {
    UInt8 taken = 0;
    try {
        const QByteArray payload(reinterpret_cast<const char *>(CFDataGetBytePtr(data)), static_cast<qsizetype>(CFDataGetLength(data)));
        taken = static_cast<Port *>(info)->receive(payload) ? 1 : 0;
    } catch (const std::exception &e) {
        log_exception(e, "SingleInstance");
    }
    // Released by the port.
    return CFDataCreate(nullptr, &taken, 1);
}

NSString *port_name(const QString &name) { return [@"io.github.1003129155.jietuba.ipc." stringByAppendingString:name.toNSString()]; }
}

void reveal_in_finder(const QStringList &paths) {
    @autoreleasepool {
        NSMutableArray<NSURL *> *urls = [NSMutableArray array];
        for (const auto &path : paths) [urls addObject:file_url(path)];
        if (urls.count) [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:urls];
    }
}

bool copy_into_folder(const QStringList &sources, const QString &folder) {
    bool ok = true;
    for (const auto &source : sources) {
        @autoreleasepool {
            const QFileInfo info(source);
            // A folder keeps its whole name; a number goes before a file's extension.
            const bool numbered_at_end = info.isDir() || info.completeBaseName().isEmpty() || info.suffix().isEmpty();
            QString target = QDir(folder).filePath(info.fileName());
            for (int number = 2; QFileInfo::exists(target); ++number)
                target = QDir(folder).filePath(numbered_at_end ? QString("%1 %2").arg(info.fileName()).arg(number)
                                                               : QString("%1 %2.%3").arg(info.completeBaseName()).arg(number).arg(info.suffix()));
            NSError *error = nil;
            if (![NSFileManager.defaultManager copyItemAtURL:file_url(source) toURL:file_url(target) error:&error]) {
                log_exception(QString::fromNSString(error.localizedDescription), T("复制到文件夹"));
                ok = false;
            }
        }
    }
    return ok;
}

void play_sound(const QByteArray &wave) {
    @autoreleasepool {
        NSData *data = wave.toNSData();
        dispatch_async(dispatch_get_main_queue(), ^{
            static NSSound *sound = nil;
            if (!sound) sound = [[NSSound alloc] initWithData:data];
            [sound stop];
            if (![sound play]) log_warning(T("提示音播放失败"), "QuickCapture");
        });
    }
}

LoginItem login_item() {
    @autoreleasepool {
        return login_item_of(SMAppService.mainAppService.status);
    }
}

LoginItem register_login_item() { return change_login_item(true); }

LoginItem unregister_login_item() { return change_login_item(false); }

std::optional<FrontApplication> other_front_application() {
    @autoreleasepool {
        NSRunningApplication *application = NSWorkspace.sharedWorkspace.frontmostApplication;
        if (!application || application.processIdentifier == NSProcessInfo.processInfo.processIdentifier) return std::nullopt;
        FrontApplication front;
        if (NSURL *url = application.bundleURL) {
            id category = [[NSBundle bundleWithURL:url] objectForInfoDictionaryKey:@"LSApplicationCategoryType"];
            if ([category isKindOfClass:NSString.class]) front.category = QString::fromNSString(category);
        }
        CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
        for (NSDictionary *window in (NSArray *)CFBridgingRelease(list)) {
            if ([window[(id)kCGWindowOwnerPID] intValue] != application.processIdentifier) continue;
            CGRect bounds;
            if (CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)window[(id)kCGWindowBounds], &bounds))
                front.windows.append(QRectF(bounds.origin.x, bounds.origin.y, bounds.size.width, bounds.size.height));
        }
        for (NSScreen *screen in NSScreen.screens) {
            const CGRect bounds = CGDisplayBounds([screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue]);
            front.screens.append(QRectF(bounds.origin.x, bounds.origin.y, bounds.size.width, bounds.size.height));
            front.top_insets.append(screen.safeAreaInsets.top);
        }
        return front;
    }
}

void stay_responsive() {
    static id<NSObject> activity = nil;
    if (activity) return;
    @autoreleasepool {
        activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep reason:@"Global hotkeys"];
    }
}

void keep_arguments_out_of_open_events() {
    @autoreleasepool {
        [NSUserDefaults.standardUserDefaults registerDefaults:@{@"NSTreatUnknownArgumentsAsOpen" : @"NO"}];
    }
}

void watch_open_requests(QObject *parent, std::function<void(const QString &)> open_file, std::function<void()> reopen) {
    QCoreApplication::instance()->installEventFilter(new OpenFiles(parent, std::move(open_file)));
    // AppKit installs its own handler as the application finishes launching, which the event loop has done.
    QTimer::singleShot(0, parent, [parent = QPointer<QObject>(parent), reopen = std::move(reopen)] {
        @autoreleasepool {
            static JietubaReopenHandler *handler = nil;
            handler = [JietubaReopenHandler new];
            handler.reopen = ^{
                if (!parent) return;
                try {
                    reopen();
                } catch (const std::exception &e) {
                    log_exception(e, "SingleInstance");
                }
            };
            [NSAppleEventManager.sharedAppleEventManager setEventHandler:handler andSelector:@selector(handleReopen:withReply:)
                                                           forEventClass:kCoreEventClass andEventID:kAEReopenApplication];
        }
    });
}

void *open_port(const QString &name, std::function<bool(const QByteArray &)> receive) {
    @autoreleasepool {
        auto *port = new Port;
        port->receive = std::move(receive);
        CFMessagePortContext context = {0, port, nullptr, nullptr, nullptr};
        port->port = CFMessagePortCreateLocal(nullptr, (__bridge CFStringRef)port_name(name), &port_message, &context, nullptr);
        if (!port->port) {
            delete port;
            return nullptr;
        }
        port->source = CFMessagePortCreateRunLoopSource(nullptr, port->port, 0);
        CFRunLoopAddSource(CFRunLoopGetMain(), port->source, kCFRunLoopCommonModes);
        return port;
    }
}

void close_port(void *handle) {
    auto *port = static_cast<Port *>(handle);
    if (!port) return;
    CFMessagePortInvalidate(port->port);
    CFRelease(port->source);
    CFRelease(port->port);
    delete port;
}

PortSend send_to_port(const QString &name, const QByteArray &payload, unsigned timeout_ms) {
    @autoreleasepool {
        CFMessagePortRef remote = CFMessagePortCreateRemote(nullptr, (__bridge CFStringRef)port_name(name));
        if (!remote) return PortSend::NoPort;
        NSData *data = payload.toNSData();
        CFDataRef reply = nullptr;
        const CFTimeInterval timeout = timeout_ms / 1000.0;
        const SInt32 status =
            CFMessagePortSendRequest(remote, 0, (__bridge CFDataRef)data, timeout, timeout, kCFRunLoopDefaultMode, &reply);
        const bool taken = status == kCFMessagePortSuccess && reply && CFDataGetLength(reply) == 1 && CFDataGetBytePtr(reply)[0] == 1;
        if (reply) CFRelease(reply);
        CFRelease(remote);
        return taken ? PortSend::Delivered : PortSend::Failed;
    }
}

QList<int> word_boundaries(const QString &text) {
    @autoreleasepool {
        QList<int> boundaries = {0};
        if (text.isEmpty()) return boundaries;
        NSString *string = text.toNSString();
        CFStringTokenizerRef tokenizer = CFStringTokenizerCreate(nullptr, (__bridge CFStringRef)string, CFRangeMake(0, static_cast<CFIndex>(string.length)),
                                                                 kCFStringTokenizerUnitWordBoundary, nullptr);
        while (CFStringTokenizerAdvanceToNextToken(tokenizer) != kCFStringTokenizerTokenNone) {
            const CFRange token = CFStringTokenizerGetCurrentTokenRange(tokenizer);
            // Spaces between words may come in no token; they are pieces of their own.
            for (const CFIndex position : {token.location, token.location + token.length})
                if (position > boundaries.last()) boundaries.append(static_cast<int>(position));
        }
        CFRelease(tokenizer);
        if (boundaries.last() < text.size()) boundaries.append(static_cast<int>(text.size()));
        return boundaries;
    }
}
}
