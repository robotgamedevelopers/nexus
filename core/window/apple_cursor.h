#pragma once

#import <AppKit/AppKit.h>

#include "interface/interface.h"

namespace nexus::core::window {

// The cursor for a number of interface::cursor, as Prax gave v1's window (its appKitCursorFor). The ones AppKit has no
// public cursor for (help, busy, move, scroll) are the arrow, or the open hand for what moves. Nil where AppKit gives
// none: some are loaded from the system when asked for, which a process with no login session may be refused.
inline NSCursor* mac_cursor_or_nil(std::uint32_t shape) {
    namespace c = interface::cursor;
    if (@available(macOS 15.0, *)) {
        const auto frame = [](NSCursorFrameResizePosition position, NSCursorFrameResizeDirections directions) {
            return [NSCursor frameResizeCursorFromPosition:position inDirections:directions];
        };
        switch (shape) {
        case c::resize_n: return frame(NSCursorFrameResizePositionTop, NSCursorFrameResizeDirectionsOutward);
        case c::resize_e: return frame(NSCursorFrameResizePositionRight, NSCursorFrameResizeDirectionsOutward);
        case c::resize_s: return frame(NSCursorFrameResizePositionBottom, NSCursorFrameResizeDirectionsOutward);
        case c::resize_w: return frame(NSCursorFrameResizePositionLeft, NSCursorFrameResizeDirectionsOutward);
        case c::resize_ne: return frame(NSCursorFrameResizePositionTopRight, NSCursorFrameResizeDirectionsOutward);
        case c::resize_nw: return frame(NSCursorFrameResizePositionTopLeft, NSCursorFrameResizeDirectionsOutward);
        case c::resize_se: return frame(NSCursorFrameResizePositionBottomRight, NSCursorFrameResizeDirectionsOutward);
        case c::resize_sw: return frame(NSCursorFrameResizePositionBottomLeft, NSCursorFrameResizeDirectionsOutward);
        case c::resize_x: return frame(NSCursorFrameResizePositionRight, NSCursorFrameResizeDirectionsAll);
        case c::resize_y: return frame(NSCursorFrameResizePositionBottom, NSCursorFrameResizeDirectionsAll);
        case c::resize_nesw: return frame(NSCursorFrameResizePositionTopRight, NSCursorFrameResizeDirectionsAll);
        case c::resize_nwse: return frame(NSCursorFrameResizePositionTopLeft, NSCursorFrameResizeDirectionsAll);
        case c::resize_column: return NSCursor.columnResizeCursor;
        case c::resize_row: return NSCursor.rowResizeCursor;
        case c::zoom_in: return NSCursor.zoomInCursor;
        case c::zoom_out: return NSCursor.zoomOutCursor;
        default: break;
        }
    }
    switch (shape) {
    case c::none: {
        // A transparent image: [NSCursor hide] and unhide must balance, which a window that goes away cannot promise.
        static NSCursor* const empty = [[NSCursor alloc] initWithImage:[[NSImage alloc] initWithSize:NSMakeSize(1, 1)]
                                                               hotSpot:NSZeroPoint];
        return empty;
    }
    case c::context_menu: return NSCursor.contextualMenuCursor;
    case c::hand: return NSCursor.pointingHandCursor;
    case c::cell:
    case c::crosshair: return NSCursor.crosshairCursor;
    case c::text: return NSCursor.IBeamCursor;
    case c::vertical_text: return NSCursor.IBeamCursorForVerticalLayout;
    case c::alias: return NSCursor.dragLinkCursor;
    case c::copy: return NSCursor.dragCopyCursor;
    case c::no_drop:
    case c::not_allowed: return NSCursor.operationNotAllowedCursor;
    case c::move:
    case c::all_scroll:
    case c::grab: return NSCursor.openHandCursor;
    case c::grabbing: return NSCursor.closedHandCursor;
    case c::resize_e:
    case c::resize_w:
    case c::resize_x:
    case c::resize_column: return NSCursor.resizeLeftRightCursor;
    case c::resize_n:
    case c::resize_s:
    case c::resize_y:
    case c::resize_row: return NSCursor.resizeUpDownCursor;
    default: return NSCursor.arrowCursor;
    }
}

// Never nil: a cursor AppKit does not give is the arrow, not the one shown before it.
inline NSCursor* mac_cursor(std::uint32_t shape) {
    NSCursor* const cursor = mac_cursor_or_nil(shape);
    return cursor != nil ? cursor : NSCursor.arrowCursor;
}

}  // namespace nexus::core::window
