// The Mac's side of a copy (clipboard_shortcut.h write_native_clipboard; v1.0.80 src/clip_write.cpp, which wrote through
// Prax what this writes through AppKit).
#include "window/clipboard_shortcut.h"

#include <TargetConditionals.h>

#if !TARGET_OS_IPHONE
#import <AppKit/AppKit.h>

#include "window/apple_pasteboard.h"

#include <mutex>
#endif

namespace nexus::core::window {

#if !TARGET_OS_IPHONE
namespace {

// One write at a time: a copy, or an older copy's pixels, which come on a thread of their own (the window's process runs
// no main queue).
std::mutex write_lock;

NSString* text_of(const std::string& s) {
    return [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding];
}

// The pasteboard's own name for the image's kind; nil for one it has none for.
NSPasteboardType type_of(const std::string& mime) {
    if (mime == "image/png") return NSPasteboardTypePNG;
    if (mime == "image/jpeg") return @"public.jpeg";
    if (mime == "image/gif") return @"com.compuserve.gif";
    if (mime == "image/webp") return @"org.webmproject.webp";
    return nil;
}

NSPasteboardItem* item_of(const ClipboardContent& content) {
    NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
    NSString* text = text_of(content.text);
    if (text.length > 0) [item setString:text forType:NSPasteboardTypeString];
    NSString* html = text_of(content.html);
    if (html.length > 0) [item setString:html forType:NSPasteboardTypeHTML];
    NSPasteboardType type = content.image != nullptr ? type_of(content.image_type) : nil;
    if (type != nil) [item setData:[NSData dataWithBytes:content.image->data() length:content.image->size()] forType:type];
    return item;
}

}  // namespace

bool write_clipboard_to(NSPasteboard* board, const ClipboardContent& content) {
    @autoreleasepool {
        NSPasteboardItem* item = item_of(content);
        if (item.types.count == 0) return false;
        const std::lock_guard<std::mutex> hold(write_lock);
        [board clearContents];
        if (![board writeObjects:@[ item ]]) {
            NSLog(@"nexus: the system refused the clipboard. Try copying again.");
            return false;
        }
        if (content.image == nullptr) return true;
        // The pixels at full size, for a target that reads an image only as pixels: decoded off this thread, and written
        // with the rest again unless another copy came first.
        const NSInteger written = board.changeCount;
        const ClipboardContent held = content;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            @autoreleasepool {
                NSBitmapImageRep* pixels =
                    [NSBitmapImageRep imageRepWithData:[NSData dataWithBytes:held.image->data() length:held.image->size()]];
                NSData* tiff = pixels.TIFFRepresentation;
                if (tiff == nil) return;
                const std::lock_guard<std::mutex> again(write_lock);
                if (board.changeCount != written) return;
                NSPasteboardItem* whole = item_of(held);
                [whole setData:tiff forType:NSPasteboardTypeTIFF];
                [board clearContents];
                [board writeObjects:@[ whole ]];
            }
        });
        return true;
    }
}
#endif

bool write_native_clipboard(const ClipboardContent& content) {
#if !TARGET_OS_IPHONE
    return write_clipboard_to(NSPasteboard.generalPasteboard, content);
#else
    (void)content;
    return false;
#endif
}

}  // namespace nexus::core::window
