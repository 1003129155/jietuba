#include "core/mac_clipboard.h"
#include <QImage>
#import <AppKit/AppKit.h>

namespace jietuba::mac {
bool copy_image(const QImage &image) {
    @autoreleasepool {
        CGImageRef pixels = image.toCGImage();
        if (!pixels) return false;
        NSBitmapImageRep *bitmap = [[NSBitmapImageRep alloc] initWithCGImage:pixels];
        CGImageRelease(pixels);
        // The resolution written is the pixels over this size.
        constexpr double POINTS_PER_METER = 72 / 0.0254;
        if (image.dotsPerMeterX() > 0 && image.dotsPerMeterY() > 0)
            bitmap.size = NSMakeSize(image.width() * POINTS_PER_METER / image.dotsPerMeterX(), image.height() * POINTS_PER_METER / image.dotsPerMeterY());
        NSData *data = bitmap.TIFFRepresentation;
        if (!data) return false;
        NSPasteboard *clipboard = NSPasteboard.generalPasteboard;
        [clipboard clearContents];
        return [clipboard setData:data forType:NSPasteboardTypeTIFF];
    }
}
}
