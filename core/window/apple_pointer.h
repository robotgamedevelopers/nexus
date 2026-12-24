#pragma once

#import <AppKit/AppKit.h>

#include "window/window.h"

namespace nexus::core::window {

// Layout and scroll deltas use logical points measured from the content's top left.
inline bool mac_content_point(NSView* view, NSPoint window_point, WindowEvent& out) {
    const NSPoint point = [view convertPoint:window_point fromView:nil];
    const NSRect bounds = view.bounds;
    const CGFloat x = point.x - NSMinX(bounds);
    const CGFloat y = view.isFlipped ? point.y - NSMinY(bounds) : NSMaxY(bounds) - point.y;
    out.x = static_cast<float>(x);
    out.y = static_cast<float>(y);
    return x >= 0 && y >= 0 && x < NSWidth(bounds) && y < NSHeight(bounds);
}

// The buttons held, by number: a press that began in the content keeps its drag and its release wherever they go.
struct MacButtons {
    std::uint32_t held = 0;
    static constexpr std::uint32_t bit(std::uint32_t button) noexcept { return button < 32u ? 1u << button : 0u; }
    bool is_held(std::uint32_t button) const noexcept { return (held & bit(button)) != 0u; }
};

// `button` is AppKit's: 0 left, 1 right, 2 middle and up, as the interface's.
inline bool translate_mac_pointer(NSView* view, NSEventType type, NSPoint window_point,
                                  std::uint32_t button, MacButtons& buttons, WindowEvent& out) {
    if (view == nil) return false;
    const bool inside = mac_content_point(view, window_point, out);
    const bool down = type == NSEventTypeLeftMouseDown || type == NSEventTypeRightMouseDown || type == NSEventTypeOtherMouseDown;
    const bool up = type == NSEventTypeLeftMouseUp || type == NSEventTypeRightMouseUp || type == NSEventTypeOtherMouseUp;
    const bool dragged = type == NSEventTypeLeftMouseDragged || type == NSEventTypeRightMouseDragged || type == NSEventTypeOtherMouseDragged;
    if (down) {
        if (!inside) { buttons.held &= ~MacButtons::bit(button); return false; }
        buttons.held |= MacButtons::bit(button);
        out.kind = interface::InputKind::pointer_down;
    } else if (up) {
        if (!buttons.is_held(button)) return false;
        buttons.held &= ~MacButtons::bit(button);
        out.kind = interface::InputKind::pointer_up;
    } else if (dragged) {
        if (!buttons.is_held(button)) return false;
        out.kind = interface::InputKind::pointer_move;
    } else if (type == NSEventTypeMouseMoved) {
        if (!inside) return false;
        out.kind = interface::InputKind::pointer_move;
    } else if (type == NSEventTypeMouseExited) {
        if (buttons.held != 0u) return false;  // the press owns the pointer until it is released
        out.kind = interface::InputKind::pointer_leave;
        out.x = out.y = -1.0f;
    } else {
        return false;
    }
    out.button = button;
    return true;
}

inline bool is_mac_hover_event(NSEventType t) noexcept {
    return t == NSEventTypeMouseMoved || t == NSEventTypeMouseExited;
}
inline bool is_mac_button_event(NSEventType t) noexcept {
    return t == NSEventTypeLeftMouseDown || t == NSEventTypeLeftMouseUp || t == NSEventTypeRightMouseDown ||
           t == NSEventTypeRightMouseUp || t == NSEventTypeOtherMouseDown || t == NSEventTypeOtherMouseUp;
}
inline bool is_mac_pointer_event(NSEventType t) noexcept {
    return is_mac_hover_event(t) || is_mac_button_event(t) || t == NSEventTypeLeftMouseDragged ||
           t == NSEventTypeRightMouseDragged || t == NSEventTypeOtherMouseDragged;
}

// A trackpad's gesture, then the coast after it, as interface::scroll_phase says; a wheel has neither. As v1's window
// was told them (Prax's app_appkit_window.mm): a gesture may begin as the fingers touch, before they move.
inline std::uint32_t mac_scroll_phase(NSEventPhase phase, NSEventPhase momentum) noexcept {
    namespace sp = interface::scroll_phase;
    if ((phase & (NSEventPhaseMayBegin | NSEventPhaseBegan)) != 0) return sp::begin;
    if ((phase & NSEventPhaseChanged) != 0) return sp::change;
    if ((phase & (NSEventPhaseEnded | NSEventPhaseCancelled)) != 0) return sp::end;
    if ((momentum & (NSEventPhaseBegan | NSEventPhaseChanged)) != 0) return sp::momentum;
    if ((momentum & (NSEventPhaseEnded | NSEventPhaseCancelled)) != 0) return sp::end;
    return sp::none;
}

// `began_inside` is kept between calls: a gesture that began in the content is followed to its end, wherever the pointer
// went, and one that began outside (on the title bar) is not the application's.
inline bool translate_mac_scroll(NSView* view, bool& began_inside, NSPoint window_point, CGFloat dx, CGFloat dy,
                                 bool precise, std::uint32_t phase, WindowEvent& out) {
    if (view == nil) return false;
    const bool inside = mac_content_point(view, window_point, out);
    if (phase == interface::scroll_phase::none || phase == interface::scroll_phase::begin) began_inside = inside;
    if (!began_inside) return false;
    out.scroll_phase = phase;
    const CGFloat units = precise ? 1.0 : static_cast<CGFloat>(interface::kScrollLinePoints);
    out.scroll_lines = !precise;
    out.kind = interface::InputKind::scroll;
    out.dx = static_cast<float>(dx * units);
    out.dy = static_cast<float>(dy * units);
    return true;
}

// Command's own press and release, which AppKit reports only as a change of the modifiers: `keysym`s are X11's Super_L and
// Super_R, as Linux names the same keys. False for every other key. As v1's window heard it (Prax's flagsChanged): the
// device's own bit tells the two Commands apart, so one let go while the other is held is still a release.
inline bool translate_mac_command_key(std::uint16_t key_code, NSEventModifierFlags flags, WindowEvent& out) noexcept {
    constexpr std::uint16_t kLeft = 0x37, kRight = 0x36;                       // kVK_Command, kVK_RightCommand
    constexpr NSEventModifierFlags kLeftHeld = 0x0008, kRightHeld = 0x0010;    // NX_DEVICELCMDKEYMASK, NX_DEVICERCMDKEYMASK
    if (key_code != kLeft && key_code != kRight) return false;
    const NSEventModifierFlags own = key_code == kLeft ? kLeftHeld : kRightHeld;
    const bool told_apart = (flags & (kLeftHeld | kRightHeld)) != 0;           // a made-up event may carry neither bit
    const bool down = (flags & NSEventModifierFlagCommand) != 0 && (!told_apart || (flags & own) != 0);
    out.kind = down ? interface::InputKind::key_down : interface::InputKind::key_up;
    out.key_code = key_code;
    out.key_sym = key_code == kLeft ? 0xFFEBu : 0xFFECu;
    return true;
}

}  // namespace nexus::core::window
