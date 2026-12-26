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

// ---- input：记录收到事件的参考窗口、带修饰键的鼠标操作、监听列表、压测 ----
static double up_now(void) { return NSProcessInfo.processInfo.systemUptime; }
static FILE *events_file;
static void record(NSEvent *e, const char *name) {
    NSPoint p = [NSEvent mouseLocation];
    fprintf(events_file, "%s %g,%g lat %.1f flags %lx\n", name, p.x, NSScreen.screens[0].frame.size.height - p.y, (up_now() - e.timestamp) * 1000, (unsigned long)(e.modifierFlags & 0x1e0000));
}
@interface Sink : NSView @end
@implementation Sink
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (void)drawRect:(NSRect)r { [NSColor.whiteColor set]; NSRectFill(self.bounds);
    for (int i = 0; i < 12; ++i) for (int j = 0; j < 10; ++j) if ((i + j) % 2) { [[NSColor colorWithSRGBRed:i / 12.0 green:j / 10.0 blue:0.6 alpha:1] set]; NSRectFill(NSMakeRect(i * 45, j * 45, 45, 45)); } }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; } // 别的程序在前台时第一下点击也进视图
- (void)mouseDown:(NSEvent *)e { record(e, "ldown"); }
- (void)mouseUp:(NSEvent *)e { record(e, "lup"); }
- (void)mouseDragged:(NSEvent *)e { record(e, "drag"); }
- (void)rightMouseDown:(NSEvent *)e { record(e, "rdown"); }
- (void)rightMouseUp:(NSEvent *)e { record(e, "rup"); }
- (void)rightMouseDragged:(NSEvent *)e { record(e, "drag"); }
- (void)otherMouseDown:(NSEvent *)e { record(e, [NSString stringWithFormat:@"odown%ld", (long)e.buttonNumber].UTF8String); }
- (void)otherMouseUp:(NSEvent *)e { record(e, [NSString stringWithFormat:@"oup%ld", (long)e.buttonNumber].UTF8String); }
- (void)otherMouseDragged:(NSEvent *)e { record(e, "drag"); }
- (void)mouseMoved:(NSEvent *)e { record(e, "move"); }
- (void)scrollWheel:(NSEvent *)e { record(e, "scroll"); }
- (void)keyDown:(NSEvent *)e { record(e, [NSString stringWithFormat:@"key%d", e.keyCode].UTF8String); }
@end
static int sink(double x, double y, double w, double h) {
    events_file = fopen("events.txt", "a"); setvbuf(events_file, NULL, _IOLBF, 0);
    NSApplication *app = [NSApplication sharedApplication]; app.activationPolicy = NSApplicationActivationPolicyRegular;
    double H = NSScreen.screens[0].frame.size.height;
    NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(x, H - y - h, w, h) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    win.title = @"sink"; Sink *v = [[Sink alloc] initWithFrame:NSMakeRect(0, 0, w, h)]; win.contentView = v; win.acceptsMouseMovedEvents = YES;
    [win makeKeyAndOrderFront:nil]; [win makeFirstResponder:v]; [app activateIgnoringOtherApps:YES]; [win setFrameOrigin:NSMakePoint(x, H - y - h)];
    [app run]; return 0;
}
static CGEventFlags flags_of(NSString *m) {
    CGEventFlags f = 0;
    if ([m containsString:@"c"]) f |= kCGEventFlagMaskCommand; if ([m containsString:@"t"]) f |= kCGEventFlagMaskControl;
    if ([m containsString:@"o"]) f |= kCGEventFlagMaskAlternate; if ([m containsString:@"s"]) f |= kCGEventFlagMaskShift;
    return f;
}
static void post_key(int code, bool down, CGEventFlags f, int wait) {
    CGEventRef e = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)code, down); CGEventSetFlags(e, f); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(wait);
}
static void modifiers(CGEventFlags f, bool down, int wait) {
    struct { int key; CGEventFlags f; } mods[] = {{kVK_Command, kCGEventFlagMaskCommand}, {kVK_Control, kCGEventFlagMaskControl}, {kVK_Option, kCGEventFlagMaskAlternate}, {kVK_Shift, kCGEventFlagMaskShift}};
    CGEventFlags held = down ? 0 : f;
    for (int i = 0; i < 4; ++i) { int k = down ? i : 3 - i; if (!(f & mods[k].f)) continue; if (down) held |= mods[k].f; else held &= ~mods[k].f; post_key(mods[k].key, down, held, wait); }
}
static void button_event(int button, int kind, double x, double y, CGEventFlags f, int wait) { // kind 0 按下 1 抬起 2 拖
    CGEventType types[3][3] = {{kCGEventLeftMouseDown, kCGEventLeftMouseUp, kCGEventLeftMouseDragged}, {kCGEventRightMouseDown, kCGEventRightMouseUp, kCGEventRightMouseDragged}, {kCGEventOtherMouseDown, kCGEventOtherMouseUp, kCGEventOtherMouseDragged}};
    CGEventRef e = CGEventCreateMouseEvent(NULL, types[button > 1 ? 2 : button][kind], CGPointMake(x, y), (CGMouseButton)button);
    CGEventSetIntegerValueField(e, kCGMouseEventButtonNumber, button); CGEventSetIntegerValueField(e, kCGMouseEventClickState, 1);
    CGEventSetFlags(e, f); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(wait);
}
static void moved(double x, double y, CGEventFlags f, int wait) {
    CGEventRef e = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, CGPointMake(x, y), kCGMouseButtonLeft); CGEventSetFlags(e, f); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(wait);
}
static void scroll_lines(int dy, CGEventFlags f) {
    CGEventRef e = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitLine, 1, dy); CGEventSetFlags(e, f); CGEventPost(kCGHIDEventTap, e); CFRelease(e); usleep(60000);
}
// 修饰键 按键号 起点 终点 [esc|wheel|hold]
static void chord(NSString *m, int button, double x0, double y0, double x1, double y1, NSString *mode, int wait) {
    CGEventFlags f = flags_of(m);
    moved(x0, y0, 0, wait); modifiers(f, true, wait); button_event(button, 0, x0, y0, f, wait);
    for (int i = 1; i <= 10; ++i) button_event(button, 2, x0 + (x1 - x0) * i / 10, y0 + (y1 - y0) * i / 10, f, wait);
    if ([mode isEqual:@"wheel"]) { scroll_lines(3, f); scroll_lines(-3, f); }
    if ([mode isEqual:@"esc"]) { post_key(kVK_Escape, true, f, wait); post_key(kVK_Escape, false, f, wait); }
    if ([mode isEqual:@"hold"]) sleep(2);
    button_event(button, 1, x1, y1, f, wait); modifiers(f, false, wait);
}
// 一个什么都不做的监听，用来量系统对它失去响应时的处理：active 能吞事件，listen 只看，side 只盯侧键的主动监听。
static CFMachPortRef held_tap;
static CGEventRef hold_callback(CGEventTapProxy p, CGEventType type, CGEventRef e, void *info) {
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) { printf("disabled %x\n", type); fflush(stdout); CGEventTapEnable(held_tap, true); }
    return e;
}
static int holdtap(NSString *kind) {
    CGEventMask mask = CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventOtherMouseUp);
    if (![kind isEqual:@"side"]) mask |= CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventLeftMouseUp) | CGEventMaskBit(kCGEventMouseMoved) | CGEventMaskBit(kCGEventKeyDown);
    held_tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, [kind isEqual:@"listen"] ? kCGEventTapOptionListenOnly : kCGEventTapOptionDefault, mask, hold_callback, NULL);
    if (!held_tap) { printf("no tap\n"); return 1; }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), CFMachPortCreateRunLoopSource(NULL, held_tap, 0), kCFRunLoopCommonModes);
    printf("ready\n"); fflush(stdout); CFRunLoopRun(); return 0;
}
static int taps(pid_t pid) {
    CGEventTapInformation list[64]; uint32_t n = 0; CGGetEventTapList(64, list, &n); int found = 0;
    for (uint32_t i = 0; i < n; ++i) if (list[i].tappingProcess == pid) { ++found; printf("tap point %u options %u enabled %d avg %.1fus max %.1fus\n", list[i].tapPoint, list[i].options, list[i].enabled, list[i].avgUsecLatency, list[i].maxUsecLatency); }
    printf("taps %d\n", found); return 0;
}
static NSString *ax_text(AXUIElementRef e, CFStringRef name) {
    CFTypeRef v = NULL; if (AXUIElementCopyAttributeValue(e, name, &v) || !v) return @"";
    NSString *s = CFGetTypeID(v) == CFStringGetTypeID() ? [NSString stringWithString:(__bridge NSString *)v] : @""; CFRelease(v); return s;
}
static bool ax_find(AXUIElementRef e, NSString *want, int depth, int *nth) {
    if (depth > 25) return false;
    if (depth > 0 && ([ax_text(e, kAXTitleAttribute) isEqual:want] || [ax_text(e, kAXDescriptionAttribute) isEqual:want] || [ax_text(e, kAXValueAttribute) isEqual:want])) {
        CFTypeRef p = NULL, s = NULL; CGPoint at; CGSize size;
        if (!AXUIElementCopyAttributeValue(e, kAXPositionAttribute, &p) && !AXUIElementCopyAttributeValue(e, kAXSizeAttribute, &s)
            && AXValueGetValue(p, kAXValueCGPointType, &at) && AXValueGetValue(s, kAXValueCGSizeType, &size) && size.width > 0 && (*nth)-- == 0) {
            printf("%d %d\n", (int)(at.x + size.width / 2), (int)(at.y + size.height / 2)); return true; }
    }
    CFTypeRef children = NULL; bool done = false;
    if (!AXUIElementCopyAttributeValue(e, kAXChildrenAttribute, &children) && children) {
        for (id c in (__bridge NSArray *)children) if ((done = ax_find((__bridge AXUIElementRef)c, want, depth + 1, nth))) break;
        CFRelease(children);
    }
    return done;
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
    else if ([c isEqual:@"sink"]) return sink(a[0], a[1], a[2], a[3]);
    else if ([c isEqual:@"chord"]) chord(@(argv[2]), atoi(argv[3]), a[2], a[3], a[4], a[5], argc > 8 ? @(argv[8]) : @"", 30000);
    else if ([c isEqual:@"mods"]) modifiers(flags_of(@(argv[2])), atoi(argv[3]), 40000);
    else if ([c isEqual:@"btn"]) { moved(a[1], a[2], 0, 50000); button_event(a[0], 0, a[1], a[2], 0, 40000); button_event(a[0], 1, a[1], a[2], 0, 40000); }
    else if ([c isEqual:@"scroll"]) { NSString *m = argc > 3 ? @(argv[3]) : @""; CGEventFlags f = flags_of(m); modifiers(f, true, 30000); for (int i = 0; i < 3; ++i) scroll_lines(a[0], f); modifiers(f, false, 30000); }
    else if ([c isEqual:@"taps"]) return taps((pid_t)a[0]);
    else if ([c isEqual:@"holdtap"]) return holdtap(@(argv[2]));
    else if ([c isEqual:@"burst"]) { for (int i = 0; i < a[2]; ++i) { button_event(0, 0, a[0], a[1], 0, 10000); button_event(0, 1, a[0], a[1], 0, 490000); } }
    else if ([c isEqual:@"flags"]) printf("%llx\n", CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & 0x1e0000);
    else if ([c isEqual:@"secure"]) { EnableSecureEventInput(); printf("secure %d\n", IsSecureEventInputEnabled()); fflush(stdout); usleep(a[0] * 1000000); DisableSecureEventInput(); }
    else if ([c isEqual:@"find"]) { int nth = argc > 4 ? atoi(argv[4]) : 0; return ax_find(AXUIElementCreateApplication((pid_t)a[0]), @(argv[3]), 0, &nth) ? 0 : 1; }
    else if ([c isEqual:@"stress"]) { // 轮数 x y：移动、点击、右键、侧键前进、带修饰键拖动中按 Esc 取消
        for (int i = 0; i < a[0]; ++i) { double x = a[1] + i % 97, y = a[2] + i % 53;
            moved(x, y, 0, 1500); button_event(0, 0, x, y, 0, 1500); button_event(0, 1, x, y, 0, 1500);
            if (i % 5 == 0) { button_event(1, 0, x, y, 0, 1500); button_event(1, 1, x, y, 0, 1500); button_event(4, 0, x, y, 0, 1500); button_event(4, 1, x, y, 0, 1500); }
            if (i % 10 == 0) chord(@"to", 0, x, y, x + 60, y + 40, @"esc", 1500); }
    }
    return 0;
} }
