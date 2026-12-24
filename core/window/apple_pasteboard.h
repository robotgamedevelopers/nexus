// The Mac's clipboard write over any pasteboard: the person's (clipboard_shortcut.h), or a test's own, so that no test
// touches theirs. Objective-C++ only.
#pragma once

#import <AppKit/AppKit.h>

#include "window/clipboard_shortcut.h"

namespace nexus::core::window {

// What a copy puts there: its text, its HTML and the image's own bytes. No type for what it cannot name.
NSPasteboardItem* clipboard_item(const ClipboardContent& content);
// A decoded image, its alpha not multiplied in. It reads `rgba` for as long as it lives.
NSBitmapImageRep* clipboard_pixels(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height);

long write_clipboard_to(NSPasteboard* board, const ClipboardContent& content);
bool add_pixels_to(NSPasteboard* board, long count, const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height);

}  // namespace nexus::core::window
