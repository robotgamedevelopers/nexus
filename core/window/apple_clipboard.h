#pragma once

#import <AppKit/AppKit.h>

#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "window/window.h"

namespace nexus::core::window {

inline bool is_plain_paste_shortcut(std::uint32_t modifiers, std::uint32_t symbol) noexcept {
    return (modifiers & ~interface::mod::caps_lock) == interface::mod::super &&
        (symbol == 'v' || symbol == 'V');
}

// What a pasteboard held, read on the press. Files are first, as v1 (src/paste_read.h PasteJoin): beside them the
// pasteboard has their icons and names, which are not read. An image comes with the text beside it: the application
// chooses.
struct MacClipboard {
    NSArray<NSString*>* files = nil;
    NSString* text = nil;
    NSData* png = nil;
    NSData* other_image = nil;  // an image in another form (a screenshot's TIFF, a JPEG), still to be made a PNG
    bool failed = false;        // it says it holds an image and gave none
};

// The images a paste takes, the first of them the clipboard holds. A copy from this window has its image's own bytes from
// the start, and its PNG and TIFF only once they are made (apple_clipboard.mm).
inline NSArray<NSPasteboardType>* mac_image_types() {
    return @[ NSPasteboardTypePNG, NSPasteboardTypeTIFF, @"public.jpeg", @"com.compuserve.gif", @"org.webmproject.webp" ];
}

inline MacClipboard read_mac_pasteboard(NSPasteboard* board) {
    MacClipboard held;
    NSArray<NSURL*>* urls = [board readObjectsForClasses:@[NSURL.class]
                                                 options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    if (urls.count != 0) {
        NSMutableArray<NSString*>* paths = [NSMutableArray arrayWithCapacity:urls.count];
        for (NSURL* url in urls) {
            if (NSString* path = url.filePathURL.path) [paths addObject:path];
        }
        held.files = paths;
        return held;
    }
    held.text = [board stringForType:NSPasteboardTypeString];
    NSString* image = [board availableTypeFromArray:mac_image_types()];
    if (image != nil) {
        NSData* bytes = [board dataForType:image];
        if ([image isEqualToString:NSPasteboardTypePNG]) held.png = bytes;
        else held.other_image = bytes;
        held.failed = bytes.length == 0;
    }
    return held;
}

// The PNG in a file with no name, for the application to read through its handle: an image is larger than a frame of the
// interface may be. Null when it could not be written.
inline std::shared_ptr<platform::Handle> file_of_bytes(NSData* data) {
    std::string path = NSTemporaryDirectory().fileSystemRepresentation;
    path += "/nexus-paste-XXXXXX";
    const int fd = ::mkstemp(path.data());
    if (fd < 0) return nullptr;
    auto file = std::make_shared<platform::Handle>(static_cast<platform::native_handle>(fd));
    ::unlink(path.c_str());
    const auto* bytes = static_cast<const std::uint8_t*>(data.bytes);
    for (std::size_t done = 0; done < data.length;) {
        const ssize_t put = ::write(fd, bytes + done, data.length - done);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) return nullptr;
        done += static_cast<std::size_t>(put);
    }
    if (::lseek(fd, 0, SEEK_SET) != 0) return nullptr;  // read from its start, by read or pread
    return file;
}

// One paste or drop as the application is sent it. `held.other_image` is made a PNG here, which takes a while for a
// large one: call it off the window's thread when there is an image.
inline WindowEvent make_clipboard_event(interface::InputKind kind, const MacClipboard& held) {
    WindowEvent event{};
    event.kind = kind;
    event.read_failed = held.failed;
    std::size_t path_bytes = 0;
    for (NSString* path in held.files) {
        const char* utf8 = path.UTF8String;
        if (utf8 == nullptr) continue;
        event.files.emplace_back(utf8);
        path_bytes += event.files.back().size() + 16;  // and what the frame adds to each
        if (path_bytes > interface::kMaxPasteBytes) {
            NSLog(@"nexus: paste refused. Too many files at once.");
            event.files.clear();
            event.read_failed = true;
            break;
        }
    }
    if (held.text.length != 0) {
        const NSUInteger size = [held.text lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
        if (size == 0 || size > interface::kMaxPasteBytes) {
            NSLog(@"nexus: paste refused. Copy valid text of at most 8 MiB and try again.");
            event.read_failed = true;
        } else if (const char* utf8 = held.text.UTF8String) {
            event.paste_text.assign(utf8, size);
        }
    }
    NSData* png = held.png;
    if (png.length == 0 && held.other_image.length != 0) {
        png = [[NSBitmapImageRep imageRepWithData:held.other_image] representationUsingType:NSBitmapImageFileTypePNG
                                                                                 properties:@{}];
        if (png.length == 0) event.read_failed = true;
    }
    if (png.length != 0) {
        event.image = file_of_bytes(png);
        if (event.image) event.image_bytes = png.length;
        else event.read_failed = true;
    }
    return event;
}

// Whether the event carries anything, or word that something could not be read. An empty clipboard's paste is no event.
inline bool clipboard_event_holds_anything(const WindowEvent& event) noexcept {
    return !event.paste_text.empty() || !event.files.empty() || event.image_bytes != 0 || event.read_failed;
}

}  // namespace nexus::core::window
