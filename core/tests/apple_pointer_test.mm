#include "check.h"
#include "window/apple_clipboard.h"
#include "window/apple_cursor.h"
#include "window/apple_pointer.h"

@interface NexusFlippedTestView : NSView
@end

@implementation NexusFlippedTestView
- (BOOL)isFlipped { return YES; }
@end

int main() {
    using nexus::core::interface::InputKind;
    using nexus::core::window::translate_mac_pointer;
    using nexus::core::window::WindowEvent;

    @autoreleasepool {
        const NSRect frame = NSMakeRect(20, 30, 200, 120);
        NSView* view = [[NSView alloc] initWithFrame:frame];
        [view setBoundsOrigin:NSMakePoint(9, 11)];

        nexus::core::window::MacButtons buttons;
        WindowEvent event{};
        const auto translate = [&](NSView* content, NSEventType type, CGFloat x, CGFloat y, std::uint32_t button = 0) {
            return translate_mac_pointer(content, type, NSMakePoint(x, y), button, buttons, event);
        };

        // Title-bar click, orphaned drag/up, and exclusive right/bottom edges.
        CHECK(!translate(view, NSEventTypeLeftMouseDown, 40, 155));
        CHECK(!translate(view, NSEventTypeLeftMouseDragged, 40, 140));
        CHECK(!translate(view, NSEventTypeLeftMouseUp, 40, 140));
        CHECK(!translate(view, NSEventTypeLeftMouseDown, 220, 140));
        CHECK(!translate(view, NSEventTypeLeftMouseDown, 40, 30));
        CHECK(!translate(view, NSEventTypeLeftMouseDown, 19, 140));
        CHECK(!translate(view, NSEventTypeMouseMoved, 40, 155));

        CHECK(translate(view, NSEventTypeLeftMouseDown, 40.5, 140.25));
        CHECK(event.kind == InputKind::pointer_down && buttons.is_held(0));
        CHECK(event.x == 20.5f && event.y == 9.75f);
        CHECK(translate(view, NSEventTypeLeftMouseDragged, 19, 160));
        CHECK(event.kind == InputKind::pointer_move && buttons.is_held(0));
        CHECK(event.x == -1.0f && event.y == -10.0f);
        CHECK(translate(view, NSEventTypeLeftMouseUp, 230, 20));
        CHECK(event.kind == InputKind::pointer_up && !buttons.is_held(0));
        CHECK(event.x == 210.0f && event.y == 130.0f);
        CHECK(!translate(view, NSEventTypeLeftMouseUp, 230, 20));

        NexusFlippedTestView* flipped = [[NexusFlippedTestView alloc] initWithFrame:frame];
        CHECK(translate(flipped, NSEventTypeMouseMoved, 20, 150));
        CHECK(event.kind == InputKind::pointer_move && event.x == 0.0f && event.y == 0.0f);
        CHECK(translate(flipped, NSEventTypeLeftMouseDown, 40.5, 140.25));
        CHECK(event.kind == InputKind::pointer_down && event.x == 20.5f && event.y == 9.75f);
        // The pointer leaves only with no button held; the right button is told from the left, each with its own press.
        CHECK(!translate(flipped, NSEventTypeMouseExited, 300, 300));
        CHECK(translate(flipped, NSEventTypeRightMouseDown, 40.5, 140.25, 1) && event.button == 1);
        CHECK(translate(flipped, NSEventTypeLeftMouseUp, 40.5, 140.25) && event.button == 0);
        CHECK(!translate(flipped, NSEventTypeMouseExited, 300, 300));
        CHECK(translate(flipped, NSEventTypeRightMouseUp, 300, 300, 1) && event.kind == InputKind::pointer_up && event.button == 1);
        CHECK(!translate(flipped, NSEventTypeRightMouseUp, 40.5, 140.25, 1));
        CHECK(translate(flipped, NSEventTypeMouseExited, 300, 300));
        CHECK(event.kind == InputKind::pointer_leave && event.x == -1.0f && event.y == -1.0f);

        // A wheel's lines and a trackpad's points; a gesture is followed out of the content, a wheel is not.
        namespace sp = nexus::core::interface::scroll_phase;
        using nexus::core::window::mac_scroll_phase;
        using nexus::core::window::translate_mac_scroll;
        bool began_inside = false;
        CHECK(!translate_mac_scroll(flipped, began_inside, NSMakePoint(300, 300), 0, 1, true, sp::begin, event));
        CHECK(!translate_mac_scroll(flipped, began_inside, NSMakePoint(40, 140), 0, 1, true, sp::change, event));
        CHECK(translate_mac_scroll(flipped, began_inside, NSMakePoint(40, 140), 0, -2, false, sp::none, event));
        CHECK(event.kind == InputKind::scroll && event.scroll_lines && event.dy == -40.0f && event.scroll_phase == sp::none);
        event = {};
        CHECK(translate_mac_scroll(flipped, began_inside, NSMakePoint(300, 300), 1, -2, true, sp::change, event));
        CHECK(!event.scroll_lines && event.dx == 1.0f && event.dy == -2.0f && event.scroll_phase == sp::change);
        CHECK(!translate_mac_scroll(flipped, began_inside, NSMakePoint(300, 300), 0, 1, false, sp::none, event));
        CHECK(mac_scroll_phase(NSEventPhaseNone, NSEventPhaseNone) == sp::none);
        CHECK(mac_scroll_phase(NSEventPhaseMayBegin, NSEventPhaseNone) == sp::begin);
        CHECK(mac_scroll_phase(NSEventPhaseBegan, NSEventPhaseNone) == sp::begin);
        CHECK(mac_scroll_phase(NSEventPhaseChanged, NSEventPhaseNone) == sp::change);
        CHECK(mac_scroll_phase(NSEventPhaseStationary, NSEventPhaseNone) == sp::none);
        CHECK(mac_scroll_phase(NSEventPhaseEnded, NSEventPhaseNone) == sp::end);
        CHECK(mac_scroll_phase(NSEventPhaseCancelled, NSEventPhaseNone) == sp::end);
        CHECK(mac_scroll_phase(NSEventPhaseNone, NSEventPhaseBegan) == sp::momentum);
        CHECK(mac_scroll_phase(NSEventPhaseNone, NSEventPhaseChanged) == sp::momentum);
        CHECK(mac_scroll_phase(NSEventPhaseNone, NSEventPhaseEnded) == sp::end);

        // Command's own press and release, left and right; another modifier's is not an input.
        using nexus::core::window::translate_mac_command_key;
        const NSEventModifierFlags command = NSEventModifierFlagCommand, left = 0x0008, right = 0x0010;
        event = {};
        CHECK(translate_mac_command_key(0x37, command | left, event));
        CHECK(event.kind == InputKind::key_down && event.key_sym == 0xFFEB && event.key_code == 0x37 && !event.repeated);
        CHECK(translate_mac_command_key(0x36, command | left | right, event) && event.kind == InputKind::key_down && event.key_sym == 0xFFEC);
        CHECK(translate_mac_command_key(0x37, command | right, event) && event.kind == InputKind::key_up && event.key_sym == 0xFFEB);
        CHECK(translate_mac_command_key(0x36, 0, event) && event.kind == InputKind::key_up && event.key_sym == 0xFFEC);
        CHECK(translate_mac_command_key(0x37, command, event) && event.kind == InputKind::key_down);
        CHECK(translate_mac_command_key(0x37, NSEventModifierFlagShift, event) && event.kind == InputKind::key_up);
        event = {};
        event.key_sym = 7;
        CHECK(!translate_mac_command_key(0x38, NSEventModifierFlagShift, event) && event.key_sym == 7);

        // Every number is a cursor, and one core does not know is the arrow. A login with no desktop session (a CI runner's)
        // is given no arrow and no I-beam by AppKit, and has no window to show one in: there, a missing cursor is the
        // missing arrow, and nothing else.
        NSCursor* const arrow = NSCursor.arrowCursor;
        if (arrow == nil) NSLog(@"apple_pointer_test: AppKit gives this login no arrow");
        namespace shapes = nexus::core::interface::cursor;
        for (std::uint32_t shape = shapes::arrow; shape <= shapes::zoom_out; ++shape) {
            NSCursor* const given = nexus::core::window::mac_cursor_or_nil(shape);
            NSCursor* const shown = nexus::core::window::mac_cursor(shape);
            CHECK(given != nil ? shown != nil : shown == arrow);
            CHECK(shown != nil || arrow == nil);
            if (arrow != nil) CHECK(given != nil);  // in a desktop session every shape has a cursor of its own
        }
        CHECK(nexus::core::window::mac_cursor(shapes::hand) == NSCursor.pointingHandCursor);
        CHECK(nexus::core::window::mac_cursor(shapes::text) == NSCursor.IBeamCursor);
        CHECK(nexus::core::window::mac_cursor(9999) == NSCursor.arrowCursor);

        // A paste: the files alone, or the text with the image's PNG in a file of its own; too long a text is said, and
        // an empty clipboard is no event.
        using nexus::core::window::MacClipboard;
        using nexus::core::window::clipboard_event_holds_anything;
        using nexus::core::window::make_clipboard_event;
        MacClipboard held;
        CHECK(!clipboard_event_holds_anything(make_clipboard_event(InputKind::paste, held)));
        held.text = @"日本 words";
        WindowEvent paste = make_clipboard_event(InputKind::paste, held);
        CHECK(paste.kind == InputKind::paste && paste.paste_text == "日本 words" && !paste.image && !paste.read_failed);
        const unsigned char pixels[4] = {'P', 'N', 'G', 0};
        held.png = [NSData dataWithBytes:pixels length:4];
        paste = make_clipboard_event(InputKind::drop, held);
        CHECK(paste.kind == InputKind::drop && paste.paste_text == "日本 words" && paste.image && paste.image_bytes == 4);
        unsigned char back[8] = {};
        CHECK(paste.image && ::pread(static_cast<int>(paste.image->get()), back, sizeof back, 0) == 4 && back[2] == 'G');
        held = {};
        held.files = @[@"/tmp/one.png", @"/tmp/two words.txt"];
        paste = make_clipboard_event(InputKind::paste, held);
        CHECK(paste.files.size() == 2 && paste.files[1] == "/tmp/two words.txt");
        NSString* long_path = [@"/" stringByPaddingToLength:1000 withString:@"f" startingAtIndex:0];
        NSMutableArray<NSString*>* many = [NSMutableArray array];
        for (int i = 0; i < 9000; ++i) [many addObject:long_path];
        held.files = many;
        paste = make_clipboard_event(InputKind::paste, held);
        CHECK(paste.read_failed && paste.files.empty());
        held = {};
        held.other_image = [@"no image" dataUsingEncoding:NSUTF8StringEncoding];
        paste = make_clipboard_event(InputKind::paste, held);
        CHECK(paste.read_failed && !paste.image && clipboard_event_holds_anything(paste));
        held = {};
        held.text = [@"" stringByPaddingToLength:nexus::core::interface::kMaxPasteBytes withString:@"x" startingAtIndex:0];
        paste = make_clipboard_event(InputKind::paste, held);
        CHECK(!paste.read_failed && paste.paste_text.size() == nexus::core::interface::kMaxPasteBytes);
        held.text = [held.text stringByAppendingString:@"x"];
        paste = make_clipboard_event(InputKind::paste, held);
        CHECK(paste.read_failed && paste.paste_text.empty());
    }
    return check::finish("apple_pointer_test");
}
