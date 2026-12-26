// 只在 CI 的一次性机器上用：scene x y 宽 高：一块满是文字的画面，跟着屏幕刷新不停地移动，给录屏当靶子。
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

@interface Mover : NSObject
@property(strong) CALayer *layer;
@property double span, at;
@end
@implementation Mover
- (void)step:(id)sender {
    self.at = fmod(self.at + 3, self.span);
    [CATransaction begin]; [CATransaction setDisableActions:YES];
    self.layer.position = CGPointMake(-self.at, 0);
    [CATransaction commit];
}
@end

int main(int argc, char **argv) { @autoreleasepool {
    const double x = atof(argv[1]), y = atof(argv[2]), w = atof(argv[3]), h = atof(argv[4]), span = 480;
    NSApplication *app = NSApplication.sharedApplication;
    app.activationPolicy = NSApplicationActivationPolicyRegular;
    const double top = NSScreen.screens[0].frame.size.height;
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(x, top - y - h, w, h) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    NSImage *picture = [NSImage imageWithSize:NSMakeSize(w + span, h) flipped:YES drawingHandler:^BOOL(NSRect r) {
        for (double u = 0; u < r.size.width; u += span) {
            [[[NSGradient alloc] initWithColors:@[[NSColor colorWithSRGBRed:0.13 green:0.35 blue:0.75 alpha:1], [NSColor colorWithSRGBRed:0.95 green:0.75 blue:0.35 alpha:1], [NSColor colorWithSRGBRed:0.2 green:0.6 blue:0.4 alpha:1]]]
                drawInRect:NSMakeRect(u, 0, span, h) angle:20];
            for (int line = 0; line * 22 < h; ++line)
                [[NSString stringWithFormat:@"%04d  The quick brown fox jumps over the lazy dog 0123456789", line * 37 % 9973] drawAtPoint:NSMakePoint(u + 8, line * 22 + 3)
                    withAttributes:@{NSFontAttributeName: [NSFont systemFontOfSize:14], NSForegroundColorAttributeName: line % 3 ? NSColor.whiteColor : NSColor.blackColor}];
        }
        return YES;
    }];
    window.contentView.wantsLayer = YES;
    CALayer *layer = [CALayer layer];
    layer.contents = (id)[picture CGImageForProposedRect:NULL context:nil hints:nil];
    layer.anchorPoint = CGPointZero; layer.bounds = CGRectMake(0, 0, w + span, h); layer.position = CGPointZero;
    [window.contentView.layer addSublayer:layer]; window.contentView.layer.masksToBounds = YES;
    [window orderFrontRegardless]; [window setFrameOrigin:NSMakePoint(x, top - y - h)];
    Mover *mover = [Mover new]; mover.layer = layer; mover.span = span;
    CADisplayLink *link = [window displayLinkWithTarget:mover selector:@selector(step:)];
    [link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    printf("scene %s\n", NSStringFromRect(window.frame).UTF8String); fflush(stdout);
    [app run];
    return 0;
} }
