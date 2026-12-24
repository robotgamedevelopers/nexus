// The Mac's clipboard write over any pasteboard: the person's (clipboard_shortcut.h write_native_clipboard), or a test's
// own, so that no test touches theirs. Objective-C++ only.
#pragma once

#import <AppKit/AppKit.h>

#include "window/clipboard_shortcut.h"

namespace nexus::core::window {

bool write_clipboard_to(NSPasteboard* board, const ClipboardContent& content);

}  // namespace nexus::core::window
