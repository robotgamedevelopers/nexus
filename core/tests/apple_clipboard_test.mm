// What a copy writes on a Mac (core/window/apple_clipboard.mm), read back from a pasteboard of the test's own: the text,
// the HTML and an image's own bytes at once, the image's pixels after, and a later copy never overwritten by them. The
// person's clipboard is never touched.
#include "window/apple_pasteboard.h"

#include <cstdio>
#include <memory>
#include <string>

using namespace nexus::core::window;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
}

std::string read(NSPasteboard* board, NSPasteboardType type) {
    NSData* data = [board dataForType:type];
    return data == nil ? std::string() : std::string(static_cast<const char*>(data.bytes), data.length);
}

// Waits for `done`, five seconds at most: the pixels are decoded on another thread.
template <typename Done>
bool until(Done done) {
    for (int i = 0; i < 500 && !done(); ++i) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
    return done();
}

}  // namespace

int main() {
    @autoreleasepool {
        NSPasteboard* board = [NSPasteboard pasteboardWithUniqueName];
        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr pixelsWide:2 pixelsHigh:3
            bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
            bytesPerRow:0 bitsPerPixel:0];
        NSData* png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        const auto bytes = std::make_shared<const std::string>(static_cast<const char*>(png.bytes), png.length);

        check(!write_clipboard_to(board, ClipboardContent{}), "an empty copy writes nothing");
        check(write_clipboard_to(board, ClipboardContent{"words", "<p>words</p>", bytes, "image/png"}), "a copy is taken");
        check(read(board, NSPasteboardTypeString) == "words" && read(board, NSPasteboardTypeHTML) == "<p>words</p>",
              "its text and its HTML");
        check(read(board, NSPasteboardTypePNG) == *bytes, "and the image's own bytes, byte for byte");
        check(until([&] { return !read(board, NSPasteboardTypeTIFF).empty(); }), "its pixels follow");
        check(read(board, NSPasteboardTypePNG) == *bytes, "with the rest still there");
        NSBitmapImageRep* pixels = [NSBitmapImageRep imageRepWithData:[board dataForType:NSPasteboardTypeTIFF]];
        check(pixels.pixelsWide == 2 && pixels.pixelsHigh == 3, "at the image's full size");

        check(write_clipboard_to(board, ClipboardContent{"image", {}, bytes, "image/png"}) &&
                  write_clipboard_to(board, ClipboardContent{"newer", {}, nullptr, {}}), "two copies");
        for (int i = 0; i < 20; ++i) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
        check(read(board, NSPasteboardTypeString) == "newer" && read(board, NSPasteboardTypeTIFF).empty(),
              "an older image's pixels never overwrite a newer copy");
        [board releaseGlobally];
    }
    if (failures == 0) std::printf("core_apple_clipboard_test: all passed\n");
    return failures == 0 ? 0 : 1;
}
