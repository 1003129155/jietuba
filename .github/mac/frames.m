// 每半秒从视频取一帧存成 png
#import <Cocoa/Cocoa.h>
#import <AVFoundation/AVFoundation.h>
int main(int argc, char **argv) { @autoreleasepool {
    AVURLAsset *a = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:@(argv[1])] options:nil];
    AVAssetImageGenerator *g = [AVAssetImageGenerator assetImageGeneratorWithAsset:a];
    g.requestedTimeToleranceBefore = g.requestedTimeToleranceAfter = kCMTimeZero;
    double end = CMTimeGetSeconds(a.duration); int n = 0;
    for (double t = 0.1; t < end; t += 0.5, ++n) {
        CGImageRef i = [g copyCGImageAtTime:CMTimeMakeWithSeconds(t, 600) actualTime:NULL error:nil]; if (!i) continue;
        NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithCGImage:i]; CGImageRelease(i);
        [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[NSString stringWithFormat:@"%s_%02d.png", argv[2], n] atomically:YES]; }
    printf("%.1f s, %d pictures\n", end, n); return 0;
} }
