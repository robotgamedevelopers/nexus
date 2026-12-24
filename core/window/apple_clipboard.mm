// The Mac's side of a copy (clipboard_shortcut.h; v1.0.80 src/clip_write.cpp, which wrote through Prax what this writes
// through AppKit). A copy is one write; an image's pixels are added to it later, so the clipboard is never empty between.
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

// One write at a time. Never destroyed: a copy's pixels may still be on their way when the process ends.
std::mutex& write_lock() {
    static std::mutex& lock = *new std::mutex;
    return lock;
}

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

}  // namespace

NSPasteboardItem* clipboard_item(const ClipboardContent& content) {
    NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
    NSString* text = text_of(content.text);
    if (text.length > 0) [item setString:text forType:NSPasteboardTypeString];
    NSString* html = text_of(content.html);
    if (html.length > 0) [item setString:html forType:NSPasteboardTypeHTML];
    NSPasteboardType type = content.image != nullptr ? type_of(content.image_type) : nil;
    if (type != nil) {
        [item setData:[NSData dataWithBytes:content.image->data() length:content.image->size()] forType:type];
    }
    return item;
}

NSBitmapImageRep* clipboard_pixels(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height) {
    unsigned char* planes[] = {const_cast<unsigned char*>(rgba)};   // read alone
    NSBitmapImageRep* pixels = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:planes
                                                                       pixelsWide:static_cast<NSInteger>(width)
                                                                       pixelsHigh:static_cast<NSInteger>(height)
                                                                    bitsPerSample:8
                                                                  samplesPerPixel:4
                                                                         hasAlpha:YES
                                                                         isPlanar:NO
                                                                   colorSpaceName:NSCalibratedRGBColorSpace
                                                                     bitmapFormat:NSBitmapFormatAlphaNonpremultiplied
                                                                      bytesPerRow:static_cast<NSInteger>(width) * 4
                                                                     bitsPerPixel:32];
    return [pixels bitmapImageRepByRetaggingWithColorSpace:NSColorSpace.sRGBColorSpace];
}

long write_clipboard_to(NSPasteboard* board, const ClipboardContent& content) {
    @autoreleasepool {
        NSPasteboardItem* item = clipboard_item(content);
        if (item.types.count == 0) {
            if (!content.text.empty() || !content.html.empty() || content.image != nullptr) {
                NSLog(@"nexus: nothing of the copy can be put on the clipboard. Try copying it again.");
            }
            return 0;
        }
        const std::lock_guard<std::mutex> hold(write_lock());
        // The count of this copy is what clearing gave: read later, it could be another program's.
        const NSInteger count = [board clearContents];
        if ([board writeObjects:@[ item ]]) return count;
        NSLog(@"nexus: the system refused the clipboard. Try copying again.");
        return 0;
    }
}

bool add_pixels_to(NSPasteboard* board, long count, const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height) {
    if (count == 0 || rgba == nullptr || width == 0 || height == 0) return false;
    @autoreleasepool {
        NSBitmapImageRep* pixels = clipboard_pixels(rgba, width, height);
        NSData* tiff = pixels.TIFFRepresentation;
        if (tiff == nil) {
            NSLog(@"nexus: a copied image's pixels could not be written; its own bytes, HTML and words are on the clipboard.");
            return false;
        }
        // A copy whose own bytes are a PNG has that one already.
        const auto has_png = [&] {
            return static_cast<bool>([board.pasteboardItems.firstObject.types containsObject:NSPasteboardTypePNG]);
        };
        NSData* png = has_png() ? nil : [pixels representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        const std::lock_guard<std::mutex> hold(write_lock());
        if (board.changeCount != count) return false;   // another copy came
        const bool with_png = png != nil && !has_png();
        NSArray<NSPasteboardType>* types = with_png ? @[ NSPasteboardTypeTIFF, NSPasteboardTypePNG ] : @[ NSPasteboardTypeTIFF ];
        const bool added = [board addTypes:types owner:nil] != 0 && [board setData:tiff forType:NSPasteboardTypeTIFF] &&
                           (!with_png || [board setData:png forType:NSPasteboardTypePNG]);
        if (!added) {
            NSLog(@"nexus: the system refused a copied image's pixels; its own bytes, HTML and words stay on the clipboard.");
        }
        return added;
    }
}
#endif

long write_native_clipboard(const ClipboardContent& content) {
#if !TARGET_OS_IPHONE
    return write_clipboard_to(NSPasteboard.generalPasteboard, content);
#else
    (void)content;
    return 0;
#endif
}

bool add_native_clipboard_pixels(long count, const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height) {
#if !TARGET_OS_IPHONE
    return add_pixels_to(NSPasteboard.generalPasteboard, count, rgba, width, height);
#else
    (void)count; (void)rgba; (void)width; (void)height;
    return false;
#endif
}

// Text alone is a copy like any other, under the same lock.
bool write_native_clipboard_text(std::string_view text) {
    return write_native_clipboard(ClipboardContent{std::string(text), {}, nullptr, {}}) != 0;
}

}  // namespace nexus::core::window
