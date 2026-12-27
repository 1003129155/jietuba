#include "gif/video_surface.h"
#include <QGuiApplication>
#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>

// Leaves the mouse to the widget it is in.
@interface JietubaVideoView : NSView
@property(readonly) AVPlayerLayer *picture;
@end

@implementation JietubaVideoView
- (CALayer *)makeBackingLayer {
    AVPlayerLayer *layer = [AVPlayerLayer layer];
    layer.videoGravity = AVLayerVideoGravityResize;
    return layer;
}
- (AVPlayerLayer *)picture { return static_cast<AVPlayerLayer *>(self.layer); }
- (NSView *)hitTest:(NSPoint)point { return nil; }
@end

namespace jietuba {
struct VideoSurface::Composition {
    JietubaVideoView *view = nil;
    ~Composition() {
        view.picture.player = nil;
        [view removeFromSuperview];
    }
};

void VideoSurface::show_player(void *player) {
    clear_surface();
    if (QGuiApplication::platformName() != QLatin1String("cocoa")) return;
    @autoreleasepool {
        NSView *widget = (__bridge NSView *)reinterpret_cast<void *>(winId());
        composition_ = std::make_shared<Composition>();
        composition_->view = [[JietubaVideoView alloc] initWithFrame:widget.bounds];
        composition_->view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        composition_->view.wantsLayer = YES;
        composition_->view.picture.player = (__bridge AVPlayer *)player;
        [widget addSubview:composition_->view];
    }
}

bool VideoSurface::has_picture() const { return !composition_ || composition_->view.picture.readyForDisplay; }
}
