#include "mac_test_pasteboard.h"
#include "core/mac_clipboard.h"
#import <AppKit/AppKit.h>

namespace mac_test {
QString pasteboard_text() {
    const jietuba::mac::PasteboardTurn turn;
    @autoreleasepool {
        return QString::fromNSString([NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString]);
    }
}

QSize pasteboard_image_size() {
    const jietuba::mac::PasteboardTurn turn;
    @autoreleasepool {
        NSPasteboard *board = NSPasteboard.generalPasteboard;
        NSData *data = [board dataForType:NSPasteboardTypePNG] ?: [board dataForType:NSPasteboardTypeTIFF];
        NSBitmapImageRep *image = data ? [NSBitmapImageRep imageRepWithData:data] : nil;
        return image ? QSize(static_cast<int>(image.pixelsWide), static_cast<int>(image.pixelsHigh)) : QSize();
    }
}

QStringList pasteboard_files() {
    const jietuba::mac::PasteboardTurn turn;
    @autoreleasepool {
        QStringList files;
        NSArray<NSURL *> *urls = [NSPasteboard.generalPasteboard readObjectsForClasses:@[ NSURL.class ]
                                                                              options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
        for (NSURL *url in urls) files << QString::fromNSString(url.path);
        return files;
    }
}

void clear_pasteboard() {
    const jietuba::mac::PasteboardTurn turn;
    @autoreleasepool {
        [NSPasteboard.generalPasteboard clearContents];
    }
}

bool write_text_with_type(const QString &text, const char *type, const QByteArray &data) {
    const jietuba::mac::PasteboardTurn turn;
    @autoreleasepool {
        NSPasteboard *board = NSPasteboard.generalPasteboard;
        NSPasteboardType custom = [NSString stringWithUTF8String:type];
        [board declareTypes:@[ NSPasteboardTypeString, custom ] owner:nil];
        return [board setString:text.toNSString() forType:NSPasteboardTypeString] && [board setData:data.toNSData() forType:custom];
    }
}
}
