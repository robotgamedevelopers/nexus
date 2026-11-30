// Command-Escape for the window's view (key_forward.h).

#include "key_forward.h"

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

namespace nexus {

void* forwardCommandEscape(void* view, std::function<void(unsigned modifiers)> deliver) {
    if (view == nullptr) return nullptr;
    __weak NSView* target = (__bridge NSView*)view;
    auto forward = std::make_shared<std::function<void(unsigned)>>(std::move(deliver));
    id monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent*(NSEvent* event) {
        NSWindow* key = target.window;
        if (key == nil || !key.isKeyWindow || event.keyCode != kVK_Escape ||
                (event.modifierFlags & NSEventModifierFlagCommand) == 0)
            return event;
        if (!event.isARepeat) {
            const NSEventModifierFlags held = event.modifierFlags;
            (*forward)(((held & NSEventModifierFlagShift) ? kForwardShift : 0u) |
                       ((held & NSEventModifierFlagControl) ? kForwardControl : 0u) |
                       ((held & NSEventModifierFlagOption) ? kForwardAlt : 0u));
        }
        return nil;
    }];
    return (__bridge_retained void*)monitor;
}

void stopForwarding(void* monitor) {
    if (monitor == nullptr) return;
    id held = (__bridge_transfer id)monitor;
    [NSEvent removeMonitor:held];
}

} // namespace nexus
