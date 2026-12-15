#pragma once

#import <AppKit/AppKit.h>

#include "window/window.h"

@interface NexusCoreTextInputView : NSView <NSTextInputClient>
// Returns true when AppKit should also receive the shortcut for system handling.
- (bool)interpretNexusEvent:(NSEvent*)event
                         key:(const nexus::core::window::WindowEvent&)key;
- (void)queueInput:(const nexus::core::window::WindowEvent&)event;
// Normalized top-left coordinates within the current presented surface.
- (void)setTextCaretFraction:(NSRect)caret;
- (NSRect)textCaretRect;
- (bool)popInput:(nexus::core::window::WindowEvent&)event;
- (void)cancelComposition;
@end
