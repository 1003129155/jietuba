// 开跑前的准备。无参数：向图标服务要一个图标，它没应答时会一直等着，由外面限时。mode：主屏调成 1024x768，脚本里的坐标都按它写。
#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
static int mode(void) {
    CGDirectDisplayID d = CGMainDisplayID(); CGRect b = CGDisplayBounds(d);
    if (b.size.width == 1024 && b.size.height == 768) return 0;
    NSArray *all = CFBridgingRelease(CGDisplayCopyAllDisplayModes(d, (__bridge CFDictionaryRef)@{(__bridge id)kCGDisplayShowDuplicateLowResolutionModes: @YES}));
    for (id m in all) {
        CGDisplayModeRef r = (__bridge CGDisplayModeRef)m;
        if (CGDisplayModeGetWidth(r) != 1024 || CGDisplayModeGetHeight(r) != 768 || CGDisplayModeGetPixelWidth(r) != 1024) continue;
        CGDisplayConfigRef c; CGBeginDisplayConfiguration(&c); CGConfigureDisplayWithDisplayMode(c, d, r, NULL);
        CGError e = CGCompleteDisplayConfiguration(c, kCGConfigureForSession); [NSThread sleepForTimeInterval:3];
        b = CGDisplayBounds(d); printf("screen set to %.0fx%.0f, error %d\n", b.size.width, b.size.height, e); return b.size.width != 1024; }
    printf("no 1024x768 mode; screen %.0fx%.0f, modes:", b.size.width, b.size.height);
    for (id m in all) printf(" %zux%zu/%zu", CGDisplayModeGetWidth((__bridge CGDisplayModeRef)m), CGDisplayModeGetHeight((__bridge CGDisplayModeRef)m), CGDisplayModeGetPixelWidth((__bridge CGDisplayModeRef)m)); printf("\n"); return 1; }
int main(int n, char **a) { @autoreleasepool {
    if (n > 1 && a[1][0] == 's') { CGRect b = CGDisplayBounds(CGMainDisplayID()); printf("%.0fx%.0f\n", b.size.width, b.size.height); return 0; }
    if (n > 1) return mode(); return [NSWorkspace.sharedWorkspace iconForContentType:UTTypeApplicationBundle].size.width > 0 ? 0 : 1; } }
