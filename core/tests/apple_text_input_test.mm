#import "window/apple_text_input.h"

#include "check.h"

#include <string>

using nexus::core::interface::InputKind;
using nexus::core::window::WindowEvent;

enum class Script { none, ordinary, preedit, update, commit, cancel, command };

@interface ScriptedTextInputView : NexusCoreTextInputView
@property Script script;
@end

@implementation ScriptedTextInputView
- (NSTextInputContext*)inputContext { return nil; }
- (void)interpretKeyEvents:(NSArray<NSEvent*>*)events {
    (void)events;
    const NSRange unspecified = NSMakeRange(NSNotFound, 0);
    switch (self.script) {
    case Script::none:
        break;
    case Script::ordinary:
        [self insertText:@"a" replacementRange:unspecified];
        break;
    case Script::preedit:
        [self setMarkedText:@"ni" selectedRange:NSMakeRange(1, 1) replacementRange:unspecified];
        break;
    case Script::update:
        [self setMarkedText:@"你😊" selectedRange:NSMakeRange(1, 1) replacementRange:unspecified];
        break;
    case Script::commit:
        [self unmarkText];
        [self insertText:[[NSAttributedString alloc] initWithString:@"你"] replacementRange:unspecified];
        break;
    case Script::cancel:
        [self doCommandBySelector:@selector(cancelOperation:)];
        break;
    case Script::command:
        [self doCommandBySelector:@selector(insertNewline:)];
        break;
    }
}
@end

int main() {
    @autoreleasepool {
        auto* view = [[ScriptedTextInputView alloc] initWithFrame:NSMakeRect(0, 0, 800, 500)];
        NSEvent* event = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint
                                      modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0];
        WindowEvent key{};
        key.kind = InputKind::key_down;
        WindowEvent output{};
        const auto play = [&](Script script, std::uint32_t code) {
            view.script = script;
            key.key_code = code;
            return [view interpretNexusEvent:event key:key];
        };

        key.key_sym = 'a';
        play(Script::ordinary, 0);
        CHECK([view popInput:output] && output.kind == InputKind::key_down);
        CHECK([view popInput:output] && output.kind == InputKind::text && output.text_len == 1 && output.text[0] == 'a');
        CHECK(![view popInput:output]);

        key.key_sym = 0;
        play(Script::commit, 36);
        CHECK([view popInput:output] && output.kind == InputKind::text);
        CHECK(std::string(output.text, output.text_len) == "你" && ![view popInput:output]);

        const auto next_preview = [&](std::string_view value, std::uint32_t caret, std::uint32_t offset = 0) {
            return [view popInput:output] && output.kind == InputKind::text && output.composing &&
                (output.paste_text.empty() ? std::string_view(output.text, output.text_len) : std::string_view(output.paste_text)) == value &&
                output.key_code == offset && output.key_sym == caret;
        };
        play(Script::preedit, 45);
        CHECK(next_preview("ni", 2));
        CHECK(output.selection_start == 1 && output.selection_end == 2);
        CHECK(view.hasMarkedText && NSEqualRanges(view.markedRange, NSMakeRange(0, 2)));
        CHECK(NSEqualRanges(view.selectedRange, NSMakeRange(1, 1)));
        NSRange actual{};
        auto* marked = [view attributedSubstringForProposedRange:NSMakeRange(1, NSUIntegerMax) actualRange:&actual];
        CHECK([marked.string isEqualToString:@"i"] && NSEqualRanges(actual, NSMakeRange(1, 1)));
        CHECK(![view popInput:output]);

        play(Script::update, 45);
        CHECK(next_preview("你😊", 3));
        CHECK(output.selection_start == 3 && output.selection_end == 3);  // never inside the emoji's pair
        CHECK(![view popInput:output]);
        [view setTextCaretFraction:NSMakeRect(0.25, 0.50, 0.125, 0.10)];
        CHECK(NSEqualRects(view.textCaretRect, NSMakeRect(200, 200, 100, 50)));

        play(Script::commit, 36);
        CHECK(next_preview("", 0));
        CHECK(!view.hasMarkedText && view.markedRange.location == NSNotFound);
        CHECK([view popInput:output] && output.kind == InputKind::text);
        CHECK(std::string(output.text, output.text_len) == "你");
        CHECK(![view popInput:output]);

        play(Script::preedit, 45);
        CHECK(next_preview("ni", 2));
        play(Script::cancel, 53);
        CHECK(next_preview("", 0));
        CHECK(!view.hasMarkedText && ![view popInput:output]);
        play(Script::preedit, 45);
        CHECK(next_preview("ni", 2));
        key.key_sym = 0x1b;
        play(Script::none, 53);
        CHECK(next_preview("", 0));
        CHECK(!view.hasMarkedText && ![view popInput:output]);
        key.key_sym = 0;
        play(Script::command, 36);
        CHECK([view popInput:output] && output.kind == InputKind::key_down && output.key_code == 36);
        CHECK(![view popInput:output]);

        play(Script::preedit, 45);
        CHECK(next_preview("ni", 2));
        key.modifiers = nexus::core::interface::mod::super;
        CHECK(!play(Script::none, 12));
        CHECK(view.hasMarkedText && ![view popInput:output]);
        [view cancelComposition];
        CHECK(next_preview("", 0));
        CHECK(!view.hasMarkedText);
        CHECK(play(Script::commit, 12));
        CHECK([view popInput:output] && output.kind == InputKind::key_down && output.key_code == 12);
        CHECK(![view popInput:output]);
        // Vanilla prompt undo and redo are inert. Even when the input context
        // could generate a printable character, preserve only the physical key.
        namespace mod = nexus::core::interface::mod;
        for (const auto modifiers : {mod::super, mod::super | mod::shift, mod::control}) {
            key.key_sym = (modifiers & mod::shift) == 0 ? 'z' : 'Z';
            key.modifiers = modifiers;
            play(Script::ordinary, 6); // ANSI Z
            CHECK([view popInput:output] && output.kind == InputKind::key_down);
            CHECK(output.key_sym == key.key_sym && output.modifiers == modifiers);
            CHECK(![view popInput:output]);
        }
        key.modifiers = 0;
        key.key_sym = 'z';
        play(Script::ordinary, 6);
        CHECK([view popInput:output] && output.kind == InputKind::key_down);
        CHECK([view popInput:output] && output.kind == InputKind::text);
        CHECK(![view popInput:output]);
        key.key_sym = 0;

        auto* mixed = [NSMutableString stringWithString:[@"" stringByPaddingToLength:63 withString:@"x" startingAtIndex:0]];
        [mixed appendString:@"😊界"];
        [view setMarkedText:mixed selectedRange:NSMakeRange(mixed.length, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
        // Longer than an event's own bytes, and one event all the same: each replaces the composition before it.
        const std::string whole = std::string(63, 'x') + "😊界";
        CHECK(next_preview(whole, 70));
        CHECK(output.selection_start == 70 && output.selection_end == 70 && ![view popInput:output]);
        [view setMarkedText:@"" selectedRange:NSMakeRange(0, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
        CHECK(next_preview("", 0));
        CHECK(!view.hasMarkedText && ![view popInput:output]);
        [view insertText:mixed replacementRange:NSMakeRange(NSNotFound, 0)];
        play(Script::command, 36);
        CHECK([view popInput:output] && output.kind == InputKind::text && !output.composing && output.paste_text == whole);
        CHECK([view popInput:output] && output.kind == InputKind::key_down && output.key_code == 36);
        CHECK(![view popInput:output]);

        // An event still being made keeps its place, and what comes after waits for it; one that came to nothing does not.
        while ([view popInput:output]) {}
        const std::uint64_t image = [view holdPlace];
        WindowEvent enter{};
        enter.kind = InputKind::key_down;
        enter.key_sym = 13;
        [view queueInput:enter];
        CHECK(![view popInput:output] && view.holding);
        WindowEvent paste{};
        paste.kind = InputKind::paste;
        [view fillPlace:image with:&paste];
        CHECK([view popInput:output] && output.kind == InputKind::paste);
        CHECK([view popInput:output] && output.key_sym == 13 && ![view popInput:output]);
        const std::uint64_t nothing = [view holdPlace];
        [view queueInput:enter];
        [view fillPlace:nothing with:nullptr];
        CHECK([view popInput:output] && output.key_sym == 13);
        const std::uint64_t dropped = [view holdPlace];
        [view queueInput:enter];
        [view dropInput];
        [view fillPlace:dropped with:&paste];
        CHECK(![view popInput:output] && !view.holding);
    }
    return check::finish("core_apple_text_input_test");
}
