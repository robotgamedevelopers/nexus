#import "window/apple_text_input.h"

#include <algorithm>
#include <cstring>
#include <deque>

using nexus::core::interface::InputKind;
using nexus::core::window::kInputTextMaxBytes;
using nexus::core::window::WindowEvent;

@implementation NexusCoreTextInputView {
    NSAttributedString* markedText_;
    NSRange markedSelection_;
    std::deque<WindowEvent> input_;
    bool interpreting_;
    bool compositionEvent_;
    bool commandEvent_;
    bool discarding_;
}

- (BOOL)acceptsFirstResponder { return YES; }

- (bool)interpretNexusEvent:(NSEvent*)event key:(const WindowEvent&)key {
    using namespace nexus::core::interface;
    if (!self.hasMarkedText && (key.modifiers & (mod::control | mod::super)) != 0) {
        input_.push_back(key);
        return (key.modifiers & mod::super) != 0;
    }

    const std::size_t queued = input_.size();
    commandEvent_ = false;
    compositionEvent_ = self.hasMarkedText;
    interpreting_ = true;
    [self interpretKeyEvents:@[event]];
    interpreting_ = false;

    // Preserve physical keys for ordinary text and editing commands, but keep
    // IME candidate actions (including Return and Escape) out of the app.
    const bool printableKey = key.key_sym >= 0x20 && key.key_sym < 0x7f;
    if (!compositionEvent_ && (commandEvent_ || (printableKey && input_.size() > queued))) {
        input_.insert(input_.begin() + queued, key);
    }
    return false;
}

- (bool)popInput:(WindowEvent&)event {
    if (input_.empty()) return false;
    event = input_.front();
    input_.pop_front();
    return true;
}

- (void)cancelComposition {
    if (!self.hasMarkedText) return;
    discarding_ = true;
    [self unmarkText];
    [self.inputContext discardMarkedText];
    discarding_ = false;
}

- (BOOL)resignFirstResponder {
    [self cancelComposition];
    return [super resignFirstResponder];
}

- (void)insertText:(id)value replacementRange:(NSRange)replacementRange {
    // The renderer owns the final document and its insertion point. The native
    // view owns only the marked buffer, whose commit replaces it in full.
    (void)replacementRange;
    [self unmarkText];
    if (discarding_) return;

    NSString* string = [value isKindOfClass:[NSAttributedString class]] ? [value string] : value;
    NSData* utf8 = [string dataUsingEncoding:NSUTF8StringEncoding];
    const auto* bytes = static_cast<const unsigned char*>(utf8.bytes);
    for (std::size_t start = 0; start < utf8.length;) {
        std::size_t end = start + std::min(kInputTextMaxBytes, utf8.length - start);
        // Leave the complete scalar for the next event if it crosses the cap.
        while (end < utf8.length && (bytes[end] & 0xc0) == 0x80) --end;
        WindowEvent text{};
        text.kind = InputKind::text;
        text.text_len = static_cast<std::uint8_t>(end - start);
        std::memcpy(text.text, bytes + start, text.text_len);
        input_.push_back(text);
        start = end;
    }
}

- (void)doCommandBySelector:(SEL)selector {
    if (!interpreting_) return;
    if (compositionEvent_ && selector == @selector(cancelOperation:)) {
        [self cancelComposition];
    }
    commandEvent_ = true;
}

- (void)setMarkedText:(id)value selectedRange:(NSRange)selectedRange replacementRange:(NSRange)replacementRange {
    (void)replacementRange;
    if (discarding_) return;
    if (interpreting_) compositionEvent_ = true;
    markedText_ = [value isKindOfClass:[NSAttributedString class]]
        ? [value copy] : [[NSAttributedString alloc] initWithString:value];
    if (markedText_.length == 0) {
        [self unmarkText];
        return;
    }
    const NSUInteger start = std::min(selectedRange.location, markedText_.length);
    markedSelection_ = NSMakeRange(start, std::min(selectedRange.length, markedText_.length - start));
}

- (void)unmarkText {
    markedText_ = nil;
    markedSelection_ = NSMakeRange(0, 0);
}

- (BOOL)hasMarkedText { return markedText_.length != 0; }
- (NSRange)markedRange { return self.hasMarkedText ? NSMakeRange(0, markedText_.length) : NSMakeRange(NSNotFound, 0); }
- (NSRange)selectedRange { return markedSelection_; }
- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText { return @[]; }

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range actualRange:(NSRangePointer)actualRange {
    if (actualRange) *actualRange = NSMakeRange(NSNotFound, 0);
    if (!self.hasMarkedText || range.location >= markedText_.length) return nil;
    const NSRange clipped = NSMakeRange(range.location, std::min(range.length, markedText_.length - range.location));
    if (actualRange) *actualRange = clipped;
    return [markedText_ attributedSubstringFromRange:clipped];
}

- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actualRange {
    (void)range;
    if (actualRange) *actualRange = self.selectedRange;
    // The raster surface has no native text caret. Anchor at its lower edge.
    const NSRect anchor = NSMakeRect(NSMinX(self.bounds), NSMinY(self.bounds), 1.0, 16.0);
    return [self.window convertRectToScreen:[self convertRect:anchor toView:nil]];
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point {
    (void)point;
    return NSNotFound;
}

- (NSInteger)windowLevel { return self.window.level; }
@end
