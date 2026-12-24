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
    NSRect textCaretFraction_;
    std::deque<WindowEvent> input_;
    bool interpreting_;
    bool compositionEvent_;
    bool commandEvent_;
    bool discarding_;
    std::uint64_t lastPlace_;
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
    if (compositionEvent_ && key.key_sym == 0x1b && self.hasMarkedText) [self cancelComposition];

    // Preserve physical keys for ordinary text and editing commands, but keep
    // IME candidate actions (including Return and Escape) out of the app.
    const bool printableKey = key.key_sym >= 0x20 && key.key_sym < 0x7f;
    if (!compositionEvent_ && (commandEvent_ || (printableKey && input_.size() > queued))) {
        input_.insert(input_.begin() + queued, key);
    }
    return false;
}

- (void)queueInput:(const WindowEvent&)event { input_.push_back(event); }

- (bool)holding { return !input_.empty() && input_.front().pending != 0; }

- (void)dropInput { input_.clear(); }

- (std::uint64_t)holdPlace {
    WindowEvent place{};
    place.pending = ++lastPlace_;
    input_.push_back(place);
    return lastPlace_;
}

- (void)fillPlace:(std::uint64_t)place with:(const WindowEvent*)event {
    const auto at = std::find_if(input_.begin(), input_.end(), [&](const WindowEvent& e) { return e.pending == place; });
    if (at == input_.end()) return;
    if (event != nullptr) *at = *event;
    else input_.erase(at);
}

- (void)setTextCaretFraction:(NSRect)caret {
    if (NSEqualRects(caret, textCaretFraction_)) return;
    textCaretFraction_ = caret;
    if (self.hasMarkedText) [self.inputContext invalidateCharacterCoordinates];
}

- (bool)popInput:(WindowEvent&)event {
    if (input_.empty() || input_.front().pending != 0) return false;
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
    [self queueText:string composing:false caret:0 selected:0];
}

// The byte offset, in UTF-8, of a UTF-16 index of `string`, never inside a surrogate pair.
static std::size_t utf8Offset(NSString* string, NSUInteger index) {
    if (index > 0 && index < string.length && CFStringIsSurrogateLowCharacter([string characterAtIndex:index])) --index;
    return [[string substringToIndex:index] lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
}

- (void)queueText:(NSString*)string composing:(bool)composing caret:(std::size_t)caret selected:(std::size_t)selected {
    NSData* utf8 = [string dataUsingEncoding:NSUTF8StringEncoding];
    const auto* bytes = static_cast<const unsigned char*>(utf8.bytes);
    for (std::size_t start = 0; start < utf8.length;) {
        std::size_t end = start + std::min(kInputTextMaxBytes, utf8.length - start);
        // Leave the complete scalar for the next event if it crosses the cap.
        while (end < utf8.length && (bytes[end] & 0xc0) == 0x80) --end;
        WindowEvent text{};
        text.kind = InputKind::text;
        text.composing = composing;
        if (composing) {
            text.key_code = static_cast<std::uint32_t>(start);
            text.key_sym = static_cast<std::uint32_t>(caret);
            text.selection_start = static_cast<std::uint32_t>(selected);
            text.selection_end = static_cast<std::uint32_t>(caret);
        }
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
    NSAttributedString* next = [value isKindOfClass:[NSAttributedString class]]
        ? [value copy] : [[NSAttributedString alloc] initWithString:value];
    if (next.length == 0) {
        [self unmarkText];
        return;
    }
    markedText_ = next;
    const NSUInteger start = std::min(selectedRange.location, markedText_.length);
    markedSelection_ = NSMakeRange(start, std::min(selectedRange.length, markedText_.length - start));
    NSString* string = markedText_.string;
    [self queueText:string composing:true caret:utf8Offset(string, NSMaxRange(markedSelection_))
           selected:utf8Offset(string, markedSelection_.location)];
}

- (void)unmarkText {
    if (!self.hasMarkedText) return;
    markedText_ = nil;
    markedSelection_ = NSMakeRange(0, 0);
    WindowEvent clear{};
    clear.kind = InputKind::text;
    clear.composing = true;
    input_.push_back(clear);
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

- (NSRect)textCaretRect {
    const NSRect bounds = self.bounds;
    const NSRect fraction = textCaretFraction_;
    NSRect anchor = NSMakeRect(NSMinX(bounds), NSMinY(bounds), 1.0, 16.0);
    if (!NSIsEmptyRect(fraction)) {
        const CGFloat y = self.isFlipped ? NSMinY(bounds) + NSMinY(fraction) * NSHeight(bounds)
                                        : NSMaxY(bounds) - NSMaxY(fraction) * NSHeight(bounds);
        anchor = NSMakeRect(NSMinX(bounds) + NSMinX(fraction) * NSWidth(bounds), y,
                            NSWidth(fraction) * NSWidth(bounds), NSHeight(fraction) * NSHeight(bounds));
    }
    return anchor;
}

- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actualRange {
    (void)range;
    if (actualRange) *actualRange = self.selectedRange;
    return [self.window convertRectToScreen:[self convertRect:self.textCaretRect toView:nil]];
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point {
    (void)point;
    return NSNotFound;
}

- (NSInteger)windowLevel { return self.window.level; }
@end
