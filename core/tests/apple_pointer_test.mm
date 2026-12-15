#include "check.h"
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

        bool left_pressed = false;
        WindowEvent event{};
        const auto translate = [&](NSView* content, NSEventType type, CGFloat x, CGFloat y) {
            return translate_mac_pointer(content, type, NSMakePoint(x, y), left_pressed, event);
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
        CHECK(event.kind == InputKind::pointer_down && left_pressed);
        CHECK(event.x == 20.5f && event.y == 9.75f);
        CHECK(translate(view, NSEventTypeLeftMouseDragged, 19, 160));
        CHECK(event.kind == InputKind::pointer_move && left_pressed);
        CHECK(event.x == -1.0f && event.y == -10.0f);
        CHECK(translate(view, NSEventTypeLeftMouseUp, 230, 20));
        CHECK(event.kind == InputKind::pointer_up && !left_pressed);
        CHECK(event.x == 210.0f && event.y == 130.0f);
        CHECK(!translate(view, NSEventTypeLeftMouseUp, 230, 20));

        NexusFlippedTestView* flipped = [[NexusFlippedTestView alloc] initWithFrame:frame];
        CHECK(translate(flipped, NSEventTypeMouseMoved, 20, 150));
        CHECK(event.kind == InputKind::pointer_move && event.x == 0.0f && event.y == 0.0f);
        CHECK(translate(flipped, NSEventTypeLeftMouseDown, 40.5, 140.25));
        CHECK(event.kind == InputKind::pointer_down && event.x == 20.5f && event.y == 9.75f);
    }
    return check::finish("apple_pointer_test");
}
