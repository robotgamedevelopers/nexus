// What a copy writes on a Mac (core/window/apple_clipboard.mm), read back from a pasteboard of the test's own: the text,
// the HTML and an image's own bytes at once, the image's pixels added after, and never to a later copy. The
// person's clipboard is never touched.
#include "window/apple_pasteboard.h"

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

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

}  // namespace

int main() {
    @autoreleasepool {
        NSPasteboard* board = [NSPasteboard pasteboardWithUniqueName];
        const auto bytes = std::make_shared<const std::string>(std::string("\xff\xd8\xff the file's own bytes", 24));
        // Two pixels by three: the first opaque red, the second red at half strength, its colour not multiplied by it.
        std::vector<std::uint8_t> rgba(2 * 3 * 4, 0);
        rgba[0] = rgba[3] = rgba[4] = 255;
        rgba[7] = 128;

        // What this machine's pasteboard does with AppKit's own plainest write, none of ours: a login with no pasteboard
        // server refuses that too, and the failures below are then the machine's.
        const NSInteger cleared = [board clearContents];
        const bool plain = [board setString:@"plain" forType:NSPasteboardTypeString];
        std::fprintf(stderr, "pasteboard %s: clearContents %ld, setString %s, read back \"%s\", general count %ld\n",
                     board.name.UTF8String, static_cast<long>(cleared), plain ? "taken" : "refused",
                     read(board, NSPasteboardTypeString).c_str(),
                     static_cast<long>(NSPasteboard.generalPasteboard.changeCount));

        check(write_clipboard_to(board, ClipboardContent{}) == 0, "an empty copy writes nothing");
        const long first = write_clipboard_to(board, ClipboardContent{"words", "<p>words</p>", bytes, "image/jpeg"});
        check(first != 0, "a copy is taken");
        const auto whole = [&](const char* what) {
            check(read(board, NSPasteboardTypeString) == "words" && read(board, NSPasteboardTypeHTML) == "<p>words</p>" &&
                      read(board, @"public.jpeg") == *bytes, what);
        };
        whole("its text, its HTML and the image's own bytes, byte for byte");
        check(add_pixels_to(board, first, rgba.data(), 2, 3), "its pixels are added");
        whole("beside what was there");
        for (NSPasteboardType type in @[ NSPasteboardTypeTIFF, NSPasteboardTypePNG ]) {
            NSBitmapImageRep* pixels = [NSBitmapImageRep imageRepWithData:[board dataForType:type]];
            check(pixels.pixelsWide == 2 && pixels.pixelsHigh == 3, "at the image's full size");
            NSColor* red = [pixels colorAtX:0 y:0];
            check(red.redComponent > 0.98 && red.greenComponent < 0.02 && red.alphaComponent > 0.98, "in its colours");
            NSColor* half = [pixels colorAtX:1 y:0];
            check(half.redComponent > 0.95 && half.alphaComponent > 0.45 && half.alphaComponent < 0.55, "and its alpha is straight");
        }

        const long older = write_clipboard_to(board, ClipboardContent{"image", {}, bytes, "image/jpeg"});
        check(write_clipboard_to(board, ClipboardContent{"newer", {}, nullptr, {}}) != 0, "a newer copy");
        check(!add_pixels_to(board, older, rgba.data(), 2, 3), "an older image's pixels are not added to it");
        check(read(board, NSPasteboardTypeString) == "newer" && read(board, NSPasteboardTypeTIFF).empty(), "it stands");
        [board releaseGlobally];
    }
    if (failures == 0) std::printf("core_apple_clipboard_test: all passed\n");
    return failures == 0 ? 0 : 1;
}
