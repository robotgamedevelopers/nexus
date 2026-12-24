// nexus core, layer 8: writing the macOS clipboard. Apart from the window (apple.mm), because the application writes it
// and holds no window.
#include "window/clipboard_shortcut.h"

#include <TargetConditionals.h>
#if !TARGET_OS_IPHONE
#import <AppKit/AppKit.h>
#endif

namespace nexus::core::window {

bool write_native_clipboard_text(std::string_view text) {
#if !TARGET_OS_IPHONE
    @autoreleasepool {
        NSString* value = [[NSString alloc] initWithBytes:text.data() length:text.size()
                                                 encoding:NSUTF8StringEncoding];
        NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
        if (value.length > 0 && [item setString:value forType:NSPasteboardTypeString]) {
            NSPasteboard* board = NSPasteboard.generalPasteboard;
            [board clearContents];
            if ([board writeObjects:@[item]]) return true;
        }
        NSLog(@"nexus: clipboard write failed. Try copying the selection again.");
    }
#else
    (void)text;
#endif
    return false;
}

}  // namespace nexus::core::window
