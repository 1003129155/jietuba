#include "core/mac_clipboard.h"
#include "core/native.h"
#include <QImage>
#import <AppKit/AppKit.h>

namespace jietuba::mac {
PasteboardTurn::PasteboardTurn() : held_(jb_pasteboard_begin_turn()) {}

PasteboardTurn::~PasteboardTurn() {
    if (held_) jb_pasteboard_end_turn();
}

bool copy_image(const QImage &image, const std::function<QString()> &file) {
    @autoreleasepool {
        CGImageRef pixels = image.toCGImage();
        if (!pixels) return false;
        NSBitmapImageRep *bitmap = [[NSBitmapImageRep alloc] initWithCGImage:pixels];
        CGImageRelease(pixels);
        // The resolution written is the pixels over this size.
        constexpr double POINTS_PER_METER = 72 / 0.0254;
        if (image.dotsPerMeterX() > 0 && image.dotsPerMeterY() > 0)
            bitmap.size = NSMakeSize(image.width() * POINTS_PER_METER / image.dotsPerMeterX(), image.height() * POINTS_PER_METER / image.dotsPerMeterY());
        NSData *png = [bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        NSData *tiff = bitmap.TIFFRepresentation;
        if (!png || !tiff) return false;
        NSPasteboardItem *item = [[NSPasteboardItem alloc] init];
        [item setData:png forType:NSPasteboardTypePNG];
        [item setData:tiff forType:NSPasteboardTypeTIFF];
        // The clipboard history names the program that wrote the picture by this.
        if (NSString *bundle = NSBundle.mainBundle.bundleIdentifier) [item setString:bundle forType:@"org.nspasteboard.source"];
        if (const QString path = file ? file() : QString(); !path.isEmpty())
            [item setString:[NSURL fileURLWithPath:path.toNSString()].absoluteString forType:NSPasteboardTypeFileURL];
        const PasteboardTurn turn;
        NSPasteboard *clipboard = NSPasteboard.generalPasteboard;
        [clipboard clearContents];
        return [clipboard writeObjects:@[item]];
    }
}
}
