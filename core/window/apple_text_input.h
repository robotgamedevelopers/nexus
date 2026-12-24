#pragma once

#import <AppKit/AppKit.h>

#include "window/window.h"

@interface NexusCoreTextInputView : NSView <NSTextInputClient>
// Returns true when AppKit should also receive the shortcut for system handling.
- (bool)interpretNexusEvent:(NSEvent*)event
                         key:(const nexus::core::window::WindowEvent&)key;
// Keeps a place in the input for an event that is still being made, and holds what comes after it: the person's keys keep
// their order. fillPlace gives the event, or nothing in its place when `event` is null.
- (std::uint64_t)holdPlace;
- (void)fillPlace:(std::uint64_t)place with:(const nexus::core::window::WindowEvent*)event;
// Whether the next input is one still being made.
- (bool)holding;
// Forgets everything queued, the event being made included.
- (void)dropInput;
- (void)queueInput:(const nexus::core::window::WindowEvent&)event;
// Normalized top-left coordinates within the current presented surface.
- (void)setTextCaretFraction:(NSRect)caret;
- (NSRect)textCaretRect;
- (bool)popInput:(nexus::core::window::WindowEvent&)event;
- (void)cancelComposition;
@end
