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

inline bool translate_mac_pointer(NSView* view, NSEventType type, NSPoint window_point,
                                  bool& left_pressed, WindowEvent& out) {
    if (view == nil) return false;
    const bool inside = mac_content_point(view, window_point, out);
    if (type == NSEventTypeLeftMouseDown) {
        left_pressed = inside;
        if (!inside) return false;
        out.kind = interface::InputKind::pointer_down;
    } else if (type == NSEventTypeLeftMouseUp) {
        if (!left_pressed) return false;
        left_pressed = false;
        out.kind = interface::InputKind::pointer_up;
    } else if (type == NSEventTypeLeftMouseDragged) {
        if (!left_pressed) return false;
        out.kind = interface::InputKind::pointer_move;
    } else if (type == NSEventTypeMouseMoved) {
        if (!inside) return false;
        out.kind = interface::InputKind::pointer_move;
    } else {
        return false;
    }
    return true;
}

inline bool translate_mac_scroll(NSView* view, NSPoint window_point, CGFloat dx, CGFloat dy,
                                 bool precise, WindowEvent& out) {
    if (view == nil || !mac_content_point(view, window_point, out)) return false;
    constexpr CGFloat wheel_step_points = 20.0;
    const CGFloat units = precise ? 1.0 : wheel_step_points;
    out.kind = interface::InputKind::scroll;
    out.dx = static_cast<float>(dx * units);
    out.dy = static_cast<float>(dy * units);
    return true;
}

}  // namespace nexus::core::window
