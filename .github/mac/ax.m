// 只在 CI 的一次性机器上用。ax 进程号 buttons：列出它各窗口里的按钮（x y 宽 高 标题）；ax 进程号 at 文字：第一个叫这个名字的控件中心，没有时退出码 1。
#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>

static NSString *text(AXUIElementRef e, NSString *key) {
    CFTypeRef v = NULL;
    if (AXUIElementCopyAttributeValue(e, (__bridge CFStringRef)key, &v) != kAXErrorSuccess) return @"";
    id o = CFBridgingRelease(v);
    return [o isKindOfClass:NSString.class] ? o : @"";
}
static CGRect frame(AXUIElementRef e) {
    CFTypeRef position = NULL, size = NULL;
    CGRect r = CGRectZero;
    AXUIElementCopyAttributeValue(e, kAXPositionAttribute, &position);
    AXUIElementCopyAttributeValue(e, kAXSizeAttribute, &size);
    if (position) { AXValueGetValue((AXValueRef)position, kAXValueCGPointType, &r.origin); CFRelease(position); }
    if (size) { AXValueGetValue((AXValueRef)size, kAXValueCGSizeType, &r.size); CFRelease(size); }
    return r;
}
static BOOL walk(AXUIElementRef e, NSString *wanted, int window, int depth) {
    const CGRect r = frame(e);
    if (wanted) {
        for (NSString *key in @[ @"AXTitle", @"AXDescription", @"AXHelp", @"AXValue" ])
            if ([text(e, key) isEqualToString:wanted]) { printf("%.0f %.0f\n", CGRectGetMidX(r), CGRectGetMidY(r)); return YES; }
    } else if ([text(e, @"AXRole") hasSuffix:@"Button"]) {
        printf("%d %.0f %.0f %.0f %.0f %s\n", window, r.origin.x, r.origin.y, r.size.width, r.size.height, [NSString stringWithFormat:@"%@|%@|%@", text(e, @"AXTitle"), text(e, @"AXDescription"), text(e, @"AXHelp")].UTF8String);
    }
    CFTypeRef children = NULL;
    if (depth > 30 || AXUIElementCopyAttributeValue(e, kAXChildrenAttribute, &children) != kAXErrorSuccess) return NO;
    for (id child in (NSArray *)CFBridgingRelease(children))
        if (walk((__bridge AXUIElementRef)child, wanted, window, depth + 1)) return YES;
    return NO;
}
int main(int argc, char **argv) { @autoreleasepool {
    if (argc < 3) return 2;
    AXUIElementRef app = AXUIElementCreateApplication(atoi(argv[1]));
    CFTypeRef windows = NULL;
    if (AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &windows) != kAXErrorSuccess) { fprintf(stderr, "no windows\n"); return 1; }
    int n = 0;
    for (id window in (NSArray *)CFBridgingRelease(windows))
        if (walk((__bridge AXUIElementRef)window, argc > 3 ? @(argv[3]) : nil, n++, 0)) return 0;
    return argc > 3;
} }
