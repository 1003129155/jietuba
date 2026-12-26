// 只在 CI 的一次性机器上用：模拟鼠标键盘、列窗口、建一块两倍密度的虚拟屏。
#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <AVFoundation/AVFoundation.h>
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
static void mouse(CGEventType type, double x, double y) {
    CGEventRef e = CGEventCreateMouseEvent(NULL, type, CGPointMake(x, y), kCGMouseButtonLeft);
    CGEventSetIntegerValueField(e, kCGMouseEventClickState, 1);
    CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(30000);
}
// 可滚动的一页：每行一串长短、深浅、位置都不同的横条，跟 cmp_long.py 比对的参考图用同一段代码画
enum { PAGE_W = 1300, PAGE_H = 2600 };
static void paint_page(void) {
    [NSColor.whiteColor set]; NSRectFill(NSMakeRect(0, 0, PAGE_W, PAGE_H)); unsigned s = 12345;
#define RND(n) ((s = s * 1103515245u + 12345u, (s >> 16) & 0x7fff) % (n))
    for (int y = 6; y < PAGE_H - 34;) { int h = 7 + RND(6), x = 6 + RND(20); while (x < PAGE_W - 40) { int w = 3 + RND(28); if (RND(10) < 6) { double g = RND(140) / 255.0; [[NSColor colorWithSRGBRed:g green:g blue:g alpha:1] set]; NSRectFill(NSMakeRect(x, y, w, h)); } x += w + 2 + RND(9); } y += h + 4 + RND(9); }
}
@interface Page : NSView @end
@implementation Page
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (void)drawRect:(NSRect)r { paint_page(); }
- (void)mouseDown:(NSEvent *)e { NSPoint p = [self.enclosingScrollView convertPoint:e.locationInWindow fromView:nil]; FILE *f = fopen("clicks.txt", "a"); fprintf(f, "page click %g,%g\n", p.x, p.y); fclose(f); [self.window makeFirstResponder:self]; }
@end
static int page(double x, double y, double w, double h) {
    for (int k = 1; k <= 2; ++k) {
        NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:PAGE_W * k pixelsHigh:PAGE_H * k bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
        r = [r bitmapImageRepByRetaggingWithColorSpace:NSColorSpace.sRGBColorSpace]; r.size = NSMakeSize(PAGE_W, PAGE_H);
        [NSGraphicsContext saveGraphicsState]; NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:r];
        NSAffineTransform *t = [NSAffineTransform transform]; [t translateXBy:0 yBy:PAGE_H]; [t scaleXBy:1 yBy:-1]; [t concat]; paint_page(); [NSGraphicsContext restoreGraphicsState];
        [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[NSString stringWithFormat:@"shots/page_%dx.png", k] atomically:YES]; }
    NSApplication *app = [NSApplication sharedApplication]; app.activationPolicy = NSApplicationActivationPolicyRegular;
    double H = NSScreen.screens[0].frame.size.height;
    NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(x, H - y - h, w, h) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    NSScrollView *s = [[NSScrollView alloc] initWithFrame:win.contentView.bounds]; s.hasVerticalScroller = s.hasHorizontalScroller = YES; s.autoresizingMask = 18; s.verticalScrollElasticity = s.horizontalScrollElasticity = NSScrollElasticityAllowed;
    s.documentView = [[Page alloc] initWithFrame:NSMakeRect(0, 0, PAGE_W, PAGE_H)]; win.contentView = s; [win makeKeyAndOrderFront:nil]; [win makeFirstResponder:s.documentView]; [app activateIgnoringOtherApps:YES];
    [win setFrameOrigin:NSMakePoint(x, H - y - h)]; printf("page %s on %s\n", NSStringFromRect(win.frame).UTF8String, win.screen.localizedName.UTF8String); fflush(stdout);
    [NSTimer scheduledTimerWithTimeInterval:0.01 repeats:YES block:^(NSTimer *t) { static NSPoint last = {-1e9, 0}; NSPoint o = s.contentView.bounds.origin;
        static long serial = 0; NSString *go = [NSString stringWithContentsOfFile:@"go.txt" encoding:4 error:nil]; if (go) { unlink("go.txt"); double gx = 0, gy = 0; sscanf(go.UTF8String, "%lf %lf", &gx, &gy); [s.documentView scrollPoint:NSMakePoint(gx, gy)]; o = s.contentView.bounds.origin; } (void)serial;
        if (NSEqualPoints(o, last)) return; last = o; FILE *f = fopen("offset.tmp", "w"); fprintf(f, "%g %g\n", o.x, o.y); fclose(f); rename("offset.tmp", "offset.txt"); f = fopen("trace.txt", "a"); fprintf(f, "%g,%g ", o.x, o.y); fclose(f); }];
    [app run]; return 0;
}
// 录屏的参考画面：第一排 12 格是序号的二进制（白 1 黑 0，高位在左），第二排是固定颜色，第三排的一格在响声期间变白。
// clock.cmd 里的命令：run 每 16 ms 变一次，hold 停住，step 变一次，tone 响一声。每次变化记进 clock.txt（序号 时刻）
static int serial = 0, running = 0, sounding = 0;
static double host(void) { return CMTimeGetSeconds(CMClockGetTime(CMClockGetHostTimeClock())); }
@interface Clock : NSView @end
@implementation Clock
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (void)drawRect:(NSRect)r { [NSColor.blackColor set]; NSRectFill(self.bounds);
    for (int i = 0; i < 12; ++i) { double g = serial >> (11 - i) & 1; [[NSColor colorWithSRGBRed:g green:g blue:g alpha:1] set]; NSRectFill(NSMakeRect(10 + 30 * i, 10, 30, 30)); }
    unsigned c[] = {0xff0000, 0x00ff00, 0x0000ff, 0xffd020, 0x404040, 0x808080, 0xc0c0c0, 0x2f81f7}; for (int i = 0; i < 8; ++i) { [[NSColor colorWithSRGBRed:(c[i] >> 16 & 255) / 255.0 green:(c[i] >> 8 & 255) / 255.0 blue:(c[i] & 255) / 255.0 alpha:1] set]; NSRectFill(NSMakeRect(10 + 45 * i, 60, 40, 40)); }
    [(sounding ? NSColor.whiteColor : NSColor.blackColor) set]; NSRectFill(NSMakeRect(10, 120, 40, 40)); }
- (void)mouseDown:(NSEvent *)e { NSPoint p = [self convertPoint:e.locationInWindow fromView:nil]; FILE *f = fopen("clicks.txt", "a"); fprintf(f, "click %g,%g\n", p.x, p.y); fclose(f); }
- (void)keyDown:(NSEvent *)e { FILE *f = fopen("clicks.txt", "a"); fprintf(f, "key %d\n", e.keyCode); fclose(f); }
@end
static int clock_page(double x, double y, double w, double h) {
    NSApplication *app = [NSApplication sharedApplication]; app.activationPolicy = NSApplicationActivationPolicyRegular; double H = NSScreen.screens[0].frame.size.height;
    NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(x, H - y - h, w, h) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO]; win.title = @"clock"; win.colorSpace = NSColorSpace.sRGBColorSpace;
    Clock *v = [[Clock alloc] initWithFrame:NSMakeRect(0, 0, w, h)]; win.contentView = v; [win makeKeyAndOrderFront:nil]; [win makeFirstResponder:v]; [app activateIgnoringOtherApps:YES]; [win setFrameOrigin:NSMakePoint(x, H - y - h)];
    NSSound *sound = [[NSSound alloc] initWithContentsOfFile:@"tone.wav" byReference:NO]; FILE *log = fopen("clock.txt", "w"); setvbuf(log, NULL, _IOLBF, 0);
    [NSTimer scheduledTimerWithTimeInterval:0.016 repeats:YES block:^(NSTimer *t) { int change = running; NSString *c = [NSString stringWithContentsOfFile:@"clock.cmd" encoding:4 error:nil];
        if (c) { unlink("clock.cmd"); if ([c hasPrefix:@"run"]) running = 1; if ([c hasPrefix:@"hold"]) running = 0; if ([c hasPrefix:@"step"]) change = 1; if ([c hasPrefix:@"tone"]) { [sound stop]; [sound play]; fprintf(log, "tone %.4f\n", host()); }
            fprintf(log, "%s %.4f\n", [c stringByTrimmingCharactersInSet:NSCharacterSet.newlineCharacterSet].UTF8String, host()); }
        if (sound.playing != sounding) { sounding = sound.playing; v.needsDisplay = YES; fprintf(log, "sounding %d %.4f\n", sounding, host()); }
        if (change) { serial = (serial + 1) & 4095; v.needsDisplay = YES; fprintf(log, "%d %.4f\n", serial, host()); } }];
    [app run]; return 0;
}
static void movie(const char *path) {
    AVURLAsset *a = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:@(path)] options:nil]; printf("movie %s %.3f s playable %d\n", path, CMTimeGetSeconds(a.duration), a.playable);
    for (AVAssetTrack *t in a.tracks) { CMFormatDescriptionRef f = (__bridge CMFormatDescriptionRef)t.formatDescriptions.firstObject; FourCharCode c = CMFormatDescriptionGetMediaSubType(f);
        printf("  %s %c%c%c%c %gx%g %.3f s from %.3f, %.2f fps, %.0f bit/s\n", t.mediaType.UTF8String, c >> 24, c >> 16 & 255, c >> 8 & 255, c & 255, t.naturalSize.width, t.naturalSize.height, CMTimeGetSeconds(t.timeRange.duration), CMTimeGetSeconds(t.timeRange.start), t.nominalFrameRate, t.estimatedDataRate);
        if ([t.mediaType isEqual:AVMediaTypeVideo]) for (id k in @[(id)kCMFormatDescriptionExtension_ColorPrimaries, (id)kCMFormatDescriptionExtension_TransferFunction, (id)kCMFormatDescriptionExtension_YCbCrMatrix]) printf("  %s=%s\n", [k UTF8String], [(__bridge id)CMFormatDescriptionGetExtension(f, (__bridge CFStringRef)k) description].UTF8String); }
}
static void wheel(int dy, int dx, int phase) {
    CGEventRef e = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2, dy, dx);
    if (phase) { CGEventSetIntegerValueField(e, kCGScrollWheelEventIsContinuous, 1); CGEventSetIntegerValueField(e, kCGScrollWheelEventScrollPhase, phase); }
    CGEventPost(kCGHIDEventTap, e); CFRelease(e);
}
int main(int argc, char **argv) { @autoreleasepool {
    NSString *c = @(argv[1]);
    double a[8] = {0}; for (int i = 2; i < argc && i < 10; ++i) a[i - 2] = atof(argv[i]);
    if ([c isEqual:@"page"]) return page(a[0], a[1], a[2], a[3]);
    else if ([c isEqual:@"clock"]) return clock_page(a[0], a[1], a[2], a[3]);
    else if ([c isEqual:@"movie"]) movie(argv[2]);
    else if ([c isEqual:@"wheel"]) { for (int i = 0; i < a[2]; ++i) { wheel(a[0], a[1], 0); usleep(a[3] * 1000); } } // 竖 横 次数 间隔毫秒
    else if ([c isEqual:@"flick"]) { wheel(a[0] / 3, 0, 1); usleep(16000); for (int i = 0; i < a[1]; ++i) { wheel(a[0], 0, 2); usleep(16000); } wheel(0, 0, 4); } // 触控板式：每帧距离 帧数
    else if ([c isEqual:@"shift"]) { for (int down = 1; down >= 0; --down) { CGEventRef e = CGEventCreateKeyboardEvent(NULL, kVK_Shift, down); CGEventSetFlags(e, down ? kCGEventFlagMaskShift : 0); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(150000); } }
    else if ([c isEqual:@"move"]) mouse(kCGEventMouseMoved, a[0], a[1]);
    else if ([c isEqual:@"click"]) { mouse(kCGEventMouseMoved, a[0], a[1]); usleep(150000); mouse(kCGEventLeftMouseDown, a[0], a[1]); mouse(kCGEventLeftMouseUp, a[0], a[1]); }
    else if ([c isEqual:@"drag"]) {
        mouse(kCGEventMouseMoved, a[0], a[1]); usleep(200000); mouse(kCGEventLeftMouseDown, a[0], a[1]);
        for (int i = 1; i <= 12; ++i) mouse(kCGEventLeftMouseDragged, a[0] + (a[2] - a[0]) * i / 12, a[1] + (a[3] - a[1]) * i / 12);
        mouse(kCGEventLeftMouseUp, a[2], a[3]);
    } else if ([c isEqual:@"key"]) {
        for (int down = 1; down >= 0; --down) { CGEventRef e = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)a[0], down); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(40000); }
    } else if ([c isEqual:@"hot"]) { // 键码 修饰键字母：c=⌘ t=⌃ o=⌥ s=⇧
        CGEventFlags f = 0; NSString *m = argc > 3 ? @(argv[3]) : @"";
        if ([m containsString:@"c"]) f |= kCGEventFlagMaskCommand; if ([m containsString:@"t"]) f |= kCGEventFlagMaskControl;
        if ([m containsString:@"o"]) f |= kCGEventFlagMaskAlternate; if ([m containsString:@"s"]) f |= kCGEventFlagMaskShift;
        struct { char c; int key; CGEventFlags f; } mods[] = {{'c', kVK_Command, kCGEventFlagMaskCommand}, {'t', kVK_Control, kCGEventFlagMaskControl}, {'o', kVK_Option, kCGEventFlagMaskAlternate}, {'s', kVK_Shift, kCGEventFlagMaskShift}};
        CGEventFlags held = 0;
        for (int i = 0; i < 4; ++i) if (f & mods[i].f) { held |= mods[i].f; CGEventRef e = CGEventCreateKeyboardEvent(NULL, mods[i].key, true); CGEventSetFlags(e, held); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(30000); }
        for (int down = 1; down >= 0; --down) { CGEventRef e = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)a[0], down); CGEventSetFlags(e, f); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(40000); }
        for (int i = 3; i >= 0; --i) if (f & mods[i].f) { held &= ~mods[i].f; CGEventRef e = CGEventCreateKeyboardEvent(NULL, mods[i].key, false); CGEventSetFlags(e, held); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(30000); }
    } else if ([c isEqual:@"layout"]) {
        NSArray *list = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)@{(__bridge id)kTISPropertyInputSourceID: @(argv[2])}, true));
        TISInputSourceRef s = (__bridge TISInputSourceRef)list.firstObject; if (!s) { printf("no layout\n"); return 1; }
        OSStatus e = TISEnableInputSource(s), t = TISSelectInputSource(s); [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
        TISInputSourceRef now = TISCopyCurrentKeyboardLayoutInputSource(); printf("layout enable %d select %d now %s\n", (int)e, (int)t, [(__bridge NSString *)TISGetInputSourceProperty(now, kTISPropertyInputSourceID) UTF8String]);
    } else if ([c isEqual:@"hold"]) { // 占住 ⌃+键码 若干秒
        EventHotKeyRef r = NULL; EventHotKeyID id = {'hold', 1}; [NSApplication sharedApplication];
        printf("hold status %d\n", (int)RegisterEventHotKey((UInt32)a[0], controlKey | optionKey, id, GetEventDispatcherTarget(), kEventHotKeyExclusive, &r)); fflush(stdout);
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:a[1]]];
    } else if ([c isEqual:@"windows"]) {
        NSArray *list = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
        for (NSDictionary *w in list) if ([w[(id)kCGWindowOwnerName] hasPrefix:@"jietuba"]) {
            CGRect r; CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)w[(id)kCGWindowBounds], &r);
            printf("layer %d  %g,%g %gx%g  alpha %g sharing %d\n", [w[(id)kCGWindowLayer] intValue], r.origin.x, r.origin.y, r.size.width, r.size.height,
                   [w[(id)kCGWindowAlpha] doubleValue], [w[(id)kCGWindowSharingState] intValue]);
        }
    } else if ([c isEqual:@"front"]) printf("%s\n", [NSWorkspace sharedWorkspace].frontmostApplication.localizedName.UTF8String);
    else if ([c isEqual:@"pointer"]) { CGEventRef e = CGEventCreate(NULL); CGPoint p = CGEventGetLocation(e); printf("%g,%g\n", p.x, p.y); }
    else if ([c isEqual:@"clip"]) {
        NSPasteboard *p = [NSPasteboard generalPasteboard];
        printf("types: %s\n", [[p.types componentsJoinedByString:@" "] UTF8String]);
        NSData *d = [p dataForType:NSPasteboardTypePNG] ?: [p dataForType:NSPasteboardTypeTIFF];
        for (NSURL *u in [p readObjectsForClasses:@[NSURL.class] options:nil]) printf("url %s\n", u.path.UTF8String);
        if (!d) { printf("no image\n"); return 1; }
        NSBitmapImageRep *r = [NSBitmapImageRep imageRepWithData:d];
        printf("image %ldx%ld pixels, %gx%g points\n", (long)r.pixelsWide, (long)r.pixelsHigh, r.size.width, r.size.height);
        [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(argv[2]) atomically:YES];
    } else if ([c isEqual:@"clearclip"]) { [[NSPasteboard generalPasteboard] clearContents]; [[NSPasteboard generalPasteboard] setString:@"empty" forType:NSPasteboardTypeString]; }
    else if ([c isEqual:@"screens"]) for (NSScreen *s in [NSScreen screens]) printf("%s %g,%g %gx%g @%g\n", s.localizedName.UTF8String, s.frame.origin.x, s.frame.origin.y, s.frame.size.width, s.frame.size.height, s.backingScaleFactor);
    else if ([c isEqual:@"display"]) {
        CGVirtualDisplayDescriptor *d = [[NSClassFromString(@"CGVirtualDisplayDescriptor") alloc] init];
        if (!d) { printf("no virtual display support\n"); return 1; }
        d.queue = dispatch_get_main_queue(); d.name = @"Dense"; d.maxPixelsWide = 1600; d.maxPixelsHigh = 1200;
        d.sizeInMillimeters = CGSizeMake(200, 150); d.productID = 0x1234; d.vendorID = 0x3456; d.serialNum = 1;
        CGVirtualDisplay *v = [[NSClassFromString(@"CGVirtualDisplay") alloc] initWithDescriptor:d];
        CGVirtualDisplaySettings *s = [[NSClassFromString(@"CGVirtualDisplaySettings") alloc] init];
        s.hiDPI = 1; s.modes = @[[[NSClassFromString(@"CGVirtualDisplayMode") alloc] initWithWidth:1600 height:1200 refreshRate:60],
                                [[NSClassFromString(@"CGVirtualDisplayMode") alloc] initWithWidth:800 height:600 refreshRate:60]];
        BOOL ok = [v applySettings:s];
        printf("display %u applied %d\n", v.displayID, ok); if (!ok || !v.displayID) return 1;
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.5]];
        NSArray *modes = CFBridgingRelease(CGDisplayCopyAllDisplayModes(v.displayID, (CFDictionaryRef)@{(id)kCGDisplayShowDuplicateLowResolutionModes: @YES}));
        for (id m in modes) { CGDisplayModeRef r = (__bridge CGDisplayModeRef)m;
            printf("mode %zux%zu pixels %zux%zu\n", CGDisplayModeGetWidth(r), CGDisplayModeGetHeight(r), CGDisplayModeGetPixelWidth(r), CGDisplayModeGetPixelHeight(r));
            if (CGDisplayModeGetPixelWidth(r) == 2 * CGDisplayModeGetWidth(r)) printf("set %d\n", CGDisplaySetDisplayMode(v.displayID, r, NULL)); }
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1]];
        CGRect b = CGDisplayBounds(v.displayID); printf("bounds %g %g %g %g\n", b.origin.x, b.origin.y, b.size.width, b.size.height); fflush(stdout);
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:90]];
    }
    return 0;
} }
