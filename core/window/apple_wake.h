#pragma once

#import <AppKit/AppKit.h>

namespace nexus::core::window {

// An event of our own that says only "turn the loop": nextEventMatchingMask: returns for an event alone, so what the
// run loop calls while it waits there (the display's link, a connection, the hotkey) posts one.
inline constexpr short kWakeEvent = 0x4E57;  // NW
inline void post_wake() {
    NSEvent* wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
                                      timestamp:0 windowNumber:0 context:nil subtype:kWakeEvent data1:0 data2:0];
    [NSApp postEvent:wake atStart:NO];
}
inline bool is_wake(NSEvent* event) {
    return event.type == NSEventTypeApplicationDefined && event.subtype == static_cast<NSEventSubtype>(kWakeEvent);
}

}  // namespace nexus::core::window
