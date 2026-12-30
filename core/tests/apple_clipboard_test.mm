// What a copy writes on a Mac (core/window/apple_clipboard.mm). With no argument, the unit test: what goes on the
// clipboard, the text, the HTML and an image's own bytes, and the image's pixels as a TIFF and a PNG. It asks nothing of
// the system's pasteboard server, which CI's logins do not have.
//
// With --board, run in a desktop login: the same through a pasteboard of the test's own, all at once, the pixels added
// after, and never to a later copy. The person's clipboard is never touched. It fails where there is no pasteboard.
#include "window/apple_clipboard.h"
#include "window/apple_pasteboard.h"

#include <cstdio>
#include <memory>
#include <string_view>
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

std::string bytes_of(NSData* data) {
    return data == nil ? std::string() : std::string(static_cast<const char*>(data.bytes), data.length);
}
std::string read(NSPasteboard* board, NSPasteboardType type) { return bytes_of([board dataForType:type]); }

const std::shared_ptr<const std::string> kJpeg =
    std::make_shared<const std::string>(std::string("\xff\xd8\xff the file's own bytes", 24));

// Two pixels by three: the first opaque red, the second red at half strength, its colour not multiplied by it.
std::vector<std::uint8_t> two_by_three() {
    std::vector<std::uint8_t> rgba(2 * 3 * 4, 0);
    rgba[0] = rgba[3] = rgba[4] = 255;
    rgba[7] = 128;
    return rgba;
}
void check_pixels(NSData* data) {
    NSBitmapImageRep* pixels = data == nil ? nil : [NSBitmapImageRep imageRepWithData:data];
    check(pixels.pixelsWide == 2 && pixels.pixelsHigh == 3, "at the image's full size");
    NSColor* red = [pixels colorAtX:0 y:0];
    check(red.redComponent > 0.98 && red.greenComponent < 0.02 && red.alphaComponent > 0.98, "in its colours");
    NSColor* half = [pixels colorAtX:1 y:0];
    check(half.redComponent > 0.95 && half.alphaComponent > 0.45 && half.alphaComponent < 0.55, "and its alpha is straight");
}

void what_a_copy_holds() {
    check(clipboard_item(ClipboardContent{}).types.count == 0, "an empty copy holds nothing");
    NSPasteboardItem* item = clipboard_item(ClipboardContent{"words", "<p>words</p>", kJpeg, "image/jpeg"});
    check(bytes_of([item dataForType:NSPasteboardTypeString]) == "words", "its text");
    check(bytes_of([item dataForType:NSPasteboardTypeHTML]) == "<p>words</p>", "its HTML");
    check(bytes_of([item dataForType:@"public.jpeg"]) == *kJpeg, "the image's own bytes, byte for byte");
    check(item.types.count == 3, "and nothing else");
    check(clipboard_item(ClipboardContent{{}, {}, kJpeg, "image/x-other"}).types.count == 0, "no image of a kind it has no name for");
    check(clipboard_item(ClipboardContent{"cut in a character \xe2\x82", {}, nullptr, {}}).types.count == 0, "nor text that is none");

    // Each kind is one a paste takes, before its pixels are there.
    for (const char* kind : {"image/png", "image/jpeg", "image/gif", "image/webp"}) {
        NSPasteboardItem* alone = clipboard_item(ClipboardContent{{}, {}, kJpeg, kind});
        check(alone.types.count == 1 && [mac_image_types() containsObject:alone.types.firstObject], kind);
    }

    const auto rgba = two_by_three();
    NSBitmapImageRep* pixels = clipboard_pixels(rgba.data(), 2, 3);
    MacClipboard held;
    held.other_image = [pixels representationUsingType:NSBitmapImageFileTypeJPEG properties:@{}];
    const WindowEvent paste = make_clipboard_event(nexus::core::interface::InputKind::paste, held);
    check(held.other_image.length != 0 && paste.image != nullptr && paste.image_bytes != 0 && !paste.read_failed, "a JPEG is pasted as a PNG");
    check_pixels(pixels.TIFFRepresentation);
    check_pixels([pixels representationUsingType:NSBitmapImageFileTypePNG properties:@{}]);
}

void on_a_board() {
    NSPasteboard* board = [NSPasteboard pasteboardWithUniqueName];
    [board clearContents];
    if (![board setString:@"plain" forType:NSPasteboardTypeString]) {
        check(false, "this login has no pasteboard: AppKit's own plainest write is refused. Run this in a desktop login.");
        return;
    }
    const auto rgba = two_by_three();
    check(write_clipboard_to(board, ClipboardContent{}) == 0, "an empty copy writes nothing");
    const long first = write_clipboard_to(board, ClipboardContent{"words", "<p>words</p>", kJpeg, "image/jpeg"});
    check(first != 0, "a copy is taken");
    const auto whole = [&](const char* what) {
        check(read(board, NSPasteboardTypeString) == "words" && read(board, NSPasteboardTypeHTML) == "<p>words</p>" &&
                  read(board, @"public.jpeg") == *kJpeg, what);
    };
    whole("its text, its HTML and the image's own bytes, byte for byte");
    check(bytes_of(read_mac_pasteboard(board).other_image) == *kJpeg, "and pasted at once it is the image");
    check(add_pixels_to(board, first, rgba.data(), 2, 3), "its pixels are added");
    whole("beside what was there");
    check_pixels([board dataForType:NSPasteboardTypeTIFF]);
    check_pixels([board dataForType:NSPasteboardTypePNG]);

    const long older = write_clipboard_to(board, ClipboardContent{"image", {}, kJpeg, "image/jpeg"});
    check(write_clipboard_to(board, ClipboardContent{"newer", {}, nullptr, {}}) != 0, "a newer copy");
    check(!add_pixels_to(board, older, rgba.data(), 2, 3), "an older image's pixels are not added to it");
    check(read(board, NSPasteboardTypeString) == "newer" && read(board, NSPasteboardTypeTIFF).empty(), "it stands");
    [board releaseGlobally];
}

}  // namespace

int main(int argc, char** argv) {
    const bool board = argc == 2 && std::string_view(argv[1]) == "--board";
    if (argc > 1 && !board) {
        std::fprintf(stderr, "usage: core_apple_clipboard_test [--board]\n");
        return 2;
    }
    @autoreleasepool {
        board ? on_a_board() : what_a_copy_holds();
    }
    if (failures == 0) std::printf("core_apple_clipboard_test%s: all passed\n", board ? " --board" : "");
    return failures == 0 ? 0 : 1;
}
