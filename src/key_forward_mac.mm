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

namespace {

int releaseHideKeyIn(NSMenu* menu) {
    int changed = 0;
    for (NSMenuItem* item in menu.itemArray) {
        if (item.action == @selector(hide:) && item.keyEquivalent.length != 0) {
            item.keyEquivalent = @"";
            item.keyEquivalentModifierMask = 0;
            ++changed;
        }
        if (item.submenu != nil) changed += releaseHideKeyIn(item.submenu);
    }
    return changed;
}

} // namespace

int releaseHideKey() {
    return NSApp.mainMenu != nil ? releaseHideKeyIn(NSApp.mainMenu) : 0;
}

void stopForwarding(void* monitor) {
    if (monitor == nullptr) return;
    id held = (__bridge_transfer id)monitor;
    [NSEvent removeMonitor:held];
}

} // namespace nexus
