#pragma once

#import <AppKit/AppKit.h>

#include "window/window.h"

namespace nexus::core::window {

// The application lays out widgets in logical points measured from the
// content's top left. AppKit events arrive in window coordinates.
inline bool translate_mac_pointer(NSView* view, NSEventType type, NSPoint window_point,
                                  bool& left_pressed, WindowEvent& out) {
    if (view == nil) return false;
    const NSPoint point = [view convertPoint:window_point fromView:nil];
    const NSRect bounds = view.bounds;
    const CGFloat x = point.x - NSMinX(bounds);
    const CGFloat y = view.isFlipped ? point.y - NSMinY(bounds) : NSMaxY(bounds) - point.y;
    const bool inside = x >= 0 && y >= 0 && x < NSWidth(bounds) && y < NSHeight(bounds);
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
    out.x = static_cast<float>(x);
    out.y = static_cast<float>(y);
    return true;
}

}  // namespace nexus::core::window
