// 只在 CI 的一次性机器上用：最小的菜单栏程序。看环境变量从哪种启动方式能传进来，以及启动后重启自己一次会不会丢菜单栏图标。
#import <Cocoa/Cocoa.h>
#import <ServiceManagement/ServiceManagement.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static NSString *own_name(void) { return NSBundle.mainBundle.bundleIdentifier.pathExtension; }

static void note(NSString *text) {
    NSString *path = [NSString stringWithFormat:@"/tmp/mini/%@.txt", own_name()];
    FILE *file = fopen(path.fileSystemRepresentation, "a");
    if (!file) return;
    fprintf(file, "%s\n", text.UTF8String);
    fclose(file);
    chmod(path.fileSystemRepresentation, 0666);
}

static NSString *value(const char *key) { const char *v = getenv(key); return v ? @(v) : @"(unset)"; }

int main(int argc, char **argv) { @autoreleasepool {
    NSString *task = argc > 1 ? @(argv[1]) : @"";
    if ([task isEqual:@"register"]) {
        NSError *error = nil;
        const BOOL done = [SMAppService.mainAppService registerAndReturnError:&error];
        printf("register %d status %ld %s\n", done, (long)SMAppService.mainAppService.status, error.description.UTF8String ?: "");
        return 0;
    }
#ifdef REEXEC
    if (!getenv("MallocLargeCache")) {
        setenv("MallocLargeCache", "0", 1);
        note([NSString stringWithFormat:@"restarting itself, pid %d", getpid()]);
        execv(NSBundle.mainBundle.executablePath.fileSystemRepresentation, argv);
        note(@"exec failed");
    }
#endif
    note([NSString stringWithFormat:@"started pid %d ppid %d uid %d MallocLargeCache=%@ FROM_CALLER=%@ task=%@", getpid(), getppid(), getuid(), value("MallocLargeCache"),
                                    value("FROM_CALLER"), task]);
    NSApplication *app = NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
    NSStatusItem *item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    item.button.title = [@"●" stringByAppendingString:own_name()];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        NSWindow *window = item.button.window;
        note([NSString stringWithFormat:@"icon window %@ visible %d on screen %d shown %d", NSStringFromRect(window.frame), item.visible, window.screen != nil,
                                        (window.occlusionState & NSWindowOcclusionStateVisible) != 0]);
    });
#ifdef FORGET
    unsetenv("MallocLargeCache");
#endif
    if ([task isEqual:@"opens"] && argc > 2) [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:@(argv[2])]];
    [app run];
    return 0;
} }
