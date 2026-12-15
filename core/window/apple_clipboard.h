#pragma once

#import <Foundation/Foundation.h>

#include "window/window.h"

namespace nexus::core::window {

inline bool is_plain_paste_shortcut(std::uint32_t modifiers, std::uint32_t symbol) noexcept {
    return (modifiers & ~interface::mod::caps_lock) == interface::mod::super &&
        (symbol == 'v' || symbol == 'V');
}

inline WindowEvent make_paste_event(NSString* value) {
    WindowEvent event{};
    event.kind = interface::InputKind::text;
    // Leave room for the interface envelope and bound retained input queue memory.
    constexpr std::size_t max_paste_bytes = 1u << 20;
    if (value.length == 0) return event;
    const NSUInteger size = [value lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    if (size == 0 || size > max_paste_bytes) {
        NSLog(@"nexus: paste refused. Copy valid text of at most 1 MiB and try again.");
        return event;
    }
    if (const char* utf8 = value.UTF8String) event.paste_text.assign(utf8, size);
    return event;
}

}  // namespace nexus::core::window
