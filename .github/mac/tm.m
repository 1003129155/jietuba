// 只在 CI 的一次性机器上用：读一个进程的内存占用、量热键到截图遮罩出现的时间、建一块高分虚拟屏。
#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <libproc.h>
#import <mach/mach_time.h>
@interface CGVirtualDisplayDescriptor : NSObject
@property(strong) dispatch_queue_t queue;
@property(strong) NSString *name;
@property unsigned int maxPixelsWide, maxPixelsHigh, productID, vendorID, serialNum;
@property CGSize sizeInMillimeters;
@end
@interface CGVirtualDisplayMode : NSObject
- (instancetype)initWithWidth:(unsigned int)w height:(unsigned int)h refreshRate:(double)r;
@end
@interface CGVirtualDisplaySettings : NSObject
@property(strong) NSArray *modes;
@property unsigned int hiDPI;
@end
@interface CGVirtualDisplay : NSObject
- (instancetype)initWithDescriptor:(CGVirtualDisplayDescriptor *)d;
- (BOOL)applySettings:(CGVirtualDisplaySettings *)s;
@property(readonly) unsigned int displayID;
@end

static double now_ms(void) {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return mach_absolute_time() * (double)base.numer / base.denom / 1e6;
}

static BOOL has_layer(int layer) {
    NSArray *list = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
    for (NSDictionary *w in list)
        if ([w[(id)kCGWindowOwnerName] hasPrefix:@"jietuba"] && [w[(id)kCGWindowLayer] intValue] == layer) return YES;
    return NO;
}

static void key(CGKeyCode code, bool down, CGEventFlags flags) {
    CGEventRef e = CGEventCreateKeyboardEvent(NULL, code, down);
    CGEventSetFlags(e, flags);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

int main(int argc, char **argv) { @autoreleasepool {
    if (argc < 3) return 2;
    NSString *c = @(argv[1]);
    if ([c isEqual:@"fp"]) { // 进程号：活动监视器「内存」那一列的口径，MB
        struct rusage_info_v4 info;
        if (proc_pid_rusage(atoi(argv[2]), RUSAGE_INFO_V4, (rusage_info_t *)&info)) { printf("-1\n"); return 1; }
        printf("%.1f\n", info.ri_phys_footprint / 1048576.0);
    } else if ([c isEqual:@"hotwait"] && argc >= 5) { // 键码 窗口层 最多等几毫秒：按 ⌃⌥+键，打印到那一层窗口出现用了几毫秒
        const CGKeyCode code = (CGKeyCode)atoi(argv[2]);
        const int layer = atoi(argv[3]);
        const double limit = atof(argv[4]);
        const CGEventFlags both = kCGEventFlagMaskControl | kCGEventFlagMaskAlternate;
        key(kVK_Control, true, kCGEventFlagMaskControl); usleep(30000);
        key(kVK_Option, true, both); usleep(30000);
        const double start = now_ms();
        key(code, true, both);
        bool released = false;
        double found = -1;
        while (now_ms() - start < limit) {
            if (!released && now_ms() - start >= 40) { key(code, false, both); released = true; }
            if (has_layer(layer)) { found = now_ms() - start; break; }
            usleep(2000);
        }
        if (!released) key(code, false, both);
        usleep(30000); key(kVK_Option, false, kCGEventFlagMaskControl); usleep(30000); key(kVK_Control, false, 0);
        printf("%.0f\n", found);
    } else if ([c isEqual:@"display"] && argc >= 5) { // 像素宽 像素高 保持几秒 [flat]：两倍密度的虚拟屏，带 flat 时一倍
        const unsigned w = (unsigned)atoi(argv[2]), h = (unsigned)atoi(argv[3]);
        CGVirtualDisplayDescriptor *d = [[NSClassFromString(@"CGVirtualDisplayDescriptor") alloc] init];
        if (!d) { printf("no virtual display support\n"); return 1; }
        d.queue = dispatch_get_main_queue(); d.name = @"Dense"; d.maxPixelsWide = w; d.maxPixelsHigh = h;
        d.sizeInMillimeters = CGSizeMake(600, 340); d.productID = 0x1235; d.vendorID = 0x3456; d.serialNum = 2;
        CGVirtualDisplay *v = [[NSClassFromString(@"CGVirtualDisplay") alloc] initWithDescriptor:d];
        CGVirtualDisplaySettings *s = [[NSClassFromString(@"CGVirtualDisplaySettings") alloc] init];
        s.hiDPI = argc > 5 ? 0 : 1; s.modes = argc > 5 ? @[[[NSClassFromString(@"CGVirtualDisplayMode") alloc] initWithWidth:w height:h refreshRate:60]] : @[[[NSClassFromString(@"CGVirtualDisplayMode") alloc] initWithWidth:w height:h refreshRate:60],
                                [[NSClassFromString(@"CGVirtualDisplayMode") alloc] initWithWidth:w / 2 height:h / 2 refreshRate:60]];
        BOOL ok = [v applySettings:s];
        printf("display %u applied %d\n", v.displayID, ok); if (!ok || !v.displayID) return 1;
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.5]];
        NSArray *modes = CFBridgingRelease(CGDisplayCopyAllDisplayModes(v.displayID, (CFDictionaryRef)@{(id)kCGDisplayShowDuplicateLowResolutionModes: @YES}));
        CGDisplayModeRef best = NULL;
        for (id m in modes) { CGDisplayModeRef r = (__bridge CGDisplayModeRef)m;
            printf("mode %zux%zu pixels %zux%zu\n", CGDisplayModeGetWidth(r), CGDisplayModeGetHeight(r), CGDisplayModeGetPixelWidth(r), CGDisplayModeGetPixelHeight(r));
            if (CGDisplayModeGetPixelWidth(r) == (argc > 5 ? 1 : 2) * CGDisplayModeGetWidth(r) && (!best || CGDisplayModeGetPixelWidth(r) > CGDisplayModeGetPixelWidth(best))) best = r; }
        if (best) printf("set %zux%zu pixels: %d\n", CGDisplayModeGetPixelWidth(best), CGDisplayModeGetPixelHeight(best), CGDisplaySetDisplayMode(v.displayID, best, NULL));
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1]];
        CGRect b = CGDisplayBounds(v.displayID); printf("bounds %g %g %g %g\n", b.origin.x, b.origin.y, b.size.width, b.size.height); fflush(stdout);
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:atof(argv[4])]];
    } else return 2;
    return 0;
} }
