// The Mac's clipboard write over any pasteboard: the person's (clipboard_shortcut.h), or a test's own, so that no test
// touches theirs. Objective-C++ only.
#pragma once

#import <AppKit/AppKit.h>

#include "window/clipboard_shortcut.h"

namespace nexus::core::window {

long write_clipboard_to(NSPasteboard* board, const ClipboardContent& content);
bool add_pixels_to(NSPasteboard* board, long count, const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height);

}  // namespace nexus::core::window
