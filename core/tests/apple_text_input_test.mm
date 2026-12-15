#import "window/apple_text_input.h"

#include "check.h"

#include <string>

using nexus::core::interface::InputKind;
using nexus::core::window::WindowEvent;

enum class Script { none, ordinary, preedit, commit, cancel, command };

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
        auto* view = [[ScriptedTextInputView alloc] initWithFrame:NSZeroRect];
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

        play(Script::preedit, 45);
        CHECK(view.hasMarkedText && NSEqualRanges(view.markedRange, NSMakeRange(0, 2)));
        CHECK(NSEqualRanges(view.selectedRange, NSMakeRange(1, 1)));
        NSRange actual{};
        auto* marked = [view attributedSubstringForProposedRange:NSMakeRange(1, NSUIntegerMax) actualRange:&actual];
        CHECK([marked.string isEqualToString:@"i"] && NSEqualRanges(actual, NSMakeRange(1, 1)));
        CHECK(![view popInput:output]);

        play(Script::commit, 36);
        CHECK(!view.hasMarkedText && view.markedRange.location == NSNotFound);
        CHECK([view popInput:output] && output.kind == InputKind::text);
        CHECK(std::string(output.text, output.text_len) == "你");
        CHECK(![view popInput:output]);

        play(Script::preedit, 45);
        play(Script::cancel, 53);
        CHECK(!view.hasMarkedText && ![view popInput:output]);
        play(Script::command, 36);
        CHECK([view popInput:output] && output.kind == InputKind::key_down && output.key_code == 36);
        CHECK(![view popInput:output]);

        play(Script::preedit, 45);
        key.modifiers = nexus::core::interface::mod::super;
        CHECK(!play(Script::none, 12));
        CHECK(view.hasMarkedText && ![view popInput:output]);
        [view cancelComposition];
        CHECK(!view.hasMarkedText);
        CHECK(play(Script::commit, 12));
        CHECK([view popInput:output] && output.kind == InputKind::key_down && output.key_code == 12);
        CHECK(![view popInput:output]);
        key.modifiers = 0;

        auto* mixed = [NSMutableString stringWithString:[@"" stringByPaddingToLength:63 withString:@"x" startingAtIndex:0]];
        [mixed appendString:@"😊界"];
        [view insertText:mixed replacementRange:NSMakeRange(NSNotFound, 0)];
        play(Script::command, 36);
        CHECK([view popInput:output] && output.kind == InputKind::text && output.text_len == 63);
        CHECK([view popInput:output] && output.kind == InputKind::text && std::string(output.text, output.text_len) == "😊界");
        CHECK([view popInput:output] && output.kind == InputKind::key_down && output.key_code == 36);
        CHECK(![view popInput:output]);
    }
    return check::finish("core_apple_text_input_test");
}
