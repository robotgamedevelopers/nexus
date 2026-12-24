// The macOS overlay (window/apple_overlay.h). From v1.0.80 tests/window/test_platform_priority.mm (without --screen: a
// window that only pretends to be shown, and activations recorded instead of sent) and toggle_zoom_test.mm (--screen:
// the real panel on the window server, for about two seconds). Both run only where display_guard.h allows.
#import "window/apple_overlay.h"

#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>
#include <mach/mach.h>
#include <mach/task_policy.h>
#include <unistd.h>

#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "display_guard.h"

namespace win = nexus::core::window;

@interface PretendWindow : NSWindow
@property(nonatomic) BOOL pretendKey;
@property(nonatomic) BOOL pretendShown;
@property(nonatomic) int focusRequests;
@end

@implementation PretendWindow
- (BOOL)isKeyWindow { return self.pretendKey; }
- (BOOL)isVisible { return self.pretendShown; }
- (BOOL)isMiniaturized { return NO; }
- (void)orderFrontRegardless { self.pretendShown = YES; }
- (void)post:(NSNotificationName)name { [NSNotificationCenter.defaultCenter postNotificationName:name object:self]; }
- (void)makeKeyAndOrderFront:(id)sender {
    (void)sender;
    ++self.focusRequests;
    self.pretendShown = YES;
    if (self.pretendKey) return;
    self.pretendKey = YES;
    [self post:NSWindowDidBecomeKeyNotification];
}
- (void)loseKey {
    if (!self.pretendKey) return;
    self.pretendKey = NO;
    [self post:NSWindowDidResignKeyNotification];
}
- (void)orderOut:(id)sender {
    (void)sender;
    self.pretendShown = NO;
    [self loseKey];
}
@end

namespace {

NSRunningApplication* front;
NSRunningApplication* activated;
int activations = 0;

void replace(Class cls, SEL selector, id block) {
    Method method = class_getInstanceMethod(cls, selector);
    CHECK(method != nullptr);
    if (method) method_setImplementation(method, imp_implementationWithBlock(block));
}

// No app of the desktop is activated: the frontmost app is the test's, and each request is recorded.
void record_activations() {
    replace(NSWorkspace.class, @selector(frontmostApplication), ^NSRunningApplication*(id) { return front; });
    replace(NSRunningApplication.class, @selector(activateFromApplication:options:),
            ^BOOL(NSRunningApplication* app, NSRunningApplication*, NSApplicationActivationOptions) {
                activated = app;
                ++activations;
                return YES;
            });
    replace(NSApplication.class, @selector(yieldActivationToApplication:), ^(NSApplication*, NSRunningApplication*) {});
}

task_role_t role() {
    task_category_policy_data_t category{};
    mach_msg_type_number_t count = TASK_CATEGORY_POLICY_COUNT;
    boolean_t defaults = FALSE;
    return task_policy_get(mach_task_self(), TASK_CATEGORY_POLICY, reinterpret_cast<task_policy_t>(&category), &count,
                           &defaults) == KERN_SUCCESS ? category.role : TASK_UNSPECIFIED;
}

struct Pretend {
    PretendWindow* window;
    win::HeldInput held;
    std::vector<win::ScreenWindow> on_screen;
    std::unique_ptr<win::AppleOverlay> overlay;
    std::uint64_t tick = 0;

    explicit Pretend(win::OverlaySettings settings = {}) {
        window = [[PretendWindow alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100) styleMask:NSWindowStyleMaskBorderless
                                                    backing:NSBackingStoreBuffered defer:YES];
        window.releasedWhenClosed = NO;
        overlay = std::make_unique<win::AppleOverlay>(window, std::move(settings),
            win::DesktopSources{[this] { return on_screen; }, [this] { return held; }});
        overlay->watch();
    }
    void step() {
        overlay->tick_begins(++tick);
        overlay->frame();
        overlay->frame_shown(tick);
    }
    void show() {
        overlay->press();
        step();  // its frame reveals it
        step();  // and the next frame notes that it has the keyboard
        CHECK(overlay->state().keyed() && overlay->state().active() && overlay->wants_frames());
    }
    bool gone() const { return !window.pretendShown && !overlay->state().visible() && !overlay->wants_frames(); }
};

void the_keyboard_goes_back(NSRunningApplication* before, NSRunningApplication* chosen) {
    Pretend p;
    CHECK(p.gone());
    front = before;
    p.show();
    p.overlay->dismiss();
    CHECK(p.gone() && activations == 1 && [activated isEqual:before]);
    // To the browser: nexus gives it to nobody.
    p.show();
    p.overlay->dismiss(true);
    CHECK(p.gone() && activations == 1);
    // nexus itself in front at the show: the last other app that was.
    p.overlay->other_app_activated(before);
    front = NSRunningApplication.currentApplication;
    p.show();
    p.overlay->dismiss();
    CHECK(activations == 2 && [activated isEqual:before]);
    // Another app comes forward: it hides, and the keyboard goes to that app, not to the one from before.
    front = before;
    p.show();
    [NSWorkspace.sharedWorkspace.notificationCenter postNotificationName:NSWorkspaceDidActivateApplicationNotification
        object:nil userInfo:@{NSWorkspaceApplicationKey: NSRunningApplication.currentApplication}];
    CHECK(p.overlay->state().visible());
    [NSWorkspace.sharedWorkspace.notificationCenter postNotificationName:NSWorkspaceDidActivateApplicationNotification
        object:nil userInfo:@{NSWorkspaceApplicationKey: chosen}];
    CHECK(p.gone() && activations == 3 && [activated isEqual:chosen]);
}

void a_lost_keyboard_is_recovered_unless_given_away() {
    Pretend p;
    p.show();
    const int before = p.window.focusRequests;
    [p.window loseKey];
    p.step();
    CHECK(p.window.focusRequests == before + 1 && p.overlay->state().active());
    // A click outside the overlay, and Command-Tab, are the person's.
    for (const bool tab : {false, true}) {
        p.held = {};
        (tab ? p.held.tab : p.held.mouse_button) = true;
        p.held.command = tab;
        p.held.mouse = NSMakePoint(100000, 100000);
        const int asked = p.window.focusRequests;
        [p.window loseKey];
        p.held = {};
        p.step();
        CHECK(p.window.focusRequests == asked && p.gone());
        p.show();
    }
    // Sleep, and another login session, too.
    [NSWorkspace.sharedWorkspace.notificationCenter postNotificationName:NSWorkspaceSessionDidResignActiveNotification object:nil];
    [p.window loseKey];
    p.step();
    CHECK(p.gone());
    win::OverlaySettings off;
    off.protect_focus = false;
    Pretend q(off);
    q.show();
    [q.window loseKey];
    q.step();
    CHECK(q.gone());
}

void command_tab_hides_at_the_press() {
    Pretend p;
    p.show();
    const int asked = activations;
    p.held = {true, false, false, NSZeroPoint};
    p.step();
    CHECK(p.overlay->state().active());
    p.held.tab = true;
    p.step();
    CHECK(p.gone() && activations == asked);
}

void a_listed_launcher_hides_it() {
    const win::ScreenWindow safari{11, "com.apple.Safari", 0}, status{12, "com.blacktree.Quicksilver", 25};
    Pretend p;
    p.on_screen = {safari, status};
    p.show();
    // Another program's panel takes the keyboard: no launcher, so it is taken back.
    p.on_screen = {{14, "com.example.Other", 8}, safari, status};
    [p.window loseKey];
    p.step();
    CHECK(p.overlay->state().active());
    const int asked = activations;
    p.on_screen = {{13, "com.blacktree.Quicksilver", 8}, safari, status};
    [p.window loseKey];
    p.step();
    CHECK(p.gone() && activations == asked);
}

void the_process_is_hurried_while_in_front() {
    // The system writes a new app's role a moment after its activation policy: wait for it, at most 5 s.
    for (int i = 0; i < 5000 && role() == TASK_NONUI_APPLICATION; ++i) usleep(1000);
    task_category_policy_data_t background{TASK_BACKGROUND_APPLICATION};
    CHECK(task_policy_set(mach_task_self(), TASK_CATEGORY_POLICY, reinterpret_cast<task_policy_t>(&background),
                          TASK_CATEGORY_POLICY_COUNT) == KERN_SUCCESS);
    Pretend p;
    p.show();
    CHECK(role() == TASK_FOREGROUND_APPLICATION);
    p.overlay->dismiss();
    CHECK(role() == TASK_BACKGROUND_APPLICATION);
    win::OverlaySettings off;
    off.foreground_priority = false;
    Pretend q(off);
    q.show();
    CHECK(role() == TASK_BACKGROUND_APPLICATION);
}

// ---- --screen: the real panel. Only the window server's own record is read (on screen, alpha, bounds). ----

struct Seen { bool on_screen = false; double alpha = 0; CGRect bounds = CGRectZero; };

Seen seen(NSWindow* window) {
    Seen s;
    NSArray* list = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow,
                                                                 static_cast<CGWindowID>(window.windowNumber)));
    NSDictionary* w = list.firstObject;
    if (!w) return s;
    s.on_screen = [w[(__bridge NSString*)kCGWindowIsOnscreen] boolValue];
    s.alpha = [w[(__bridge NSString*)kCGWindowAlpha] doubleValue];
    CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)w[(__bridge NSString*)kCGWindowBounds], &s.bounds);
    return s;
}

struct Screen {
    NSPanel* panel = win::make_overlay_panel(NSMakeRect(0, 0, 100, 100));
    win::AppleOverlay overlay{panel, {}};
    std::uint64_t tick = 0;

    // Ticks as core's presenter does, for at most `seconds` or until `until`; what the window server showed at each.
    std::vector<Seen> run(double seconds, bool draw, const std::function<bool()>& until = {}) {
        std::vector<Seen> out;
        const double end = CACurrentMediaTime() + seconds;
        while (CACurrentMediaTime() < end) {
            @autoreleasepool {
                overlay.tick_begins(++tick);
                while (NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                          untilDate:[NSDate dateWithTimeIntervalSinceNow:0.004]
                                                             inMode:NSDefaultRunLoopMode dequeue:YES])
                    [NSApp sendEvent:event];
                overlay.frame();
                if (draw) overlay.frame_shown(tick);
                out.push_back(seen(panel));
            }
            if (until && until()) break;
        }
        return out;
    }
};

void on_the_screen() {
    NSRunningApplication* before = NSWorkspace.sharedWorkspace.frontmostApplication;
    std::printf("in front before the show: %s\n", before.localizedName.UTF8String ? before.localizedName.UTF8String : "none");
    CHECK(before && ![before isEqual:NSRunningApplication.currentApplication]);
    Screen s;
    s.panel.releasedWhenClosed = NO;
    s.panel.contentView.wantsLayer = YES;
    s.panel.contentView.layer.backgroundColor = NSColor.darkGrayColor.CGColor;
    s.overlay.watch();
    CHECK(s.overlay.cover_screen());
    const auto still = [&] { return !s.overlay.state().motion().moving() && !s.overlay.state().veiled(); };
    for (const Seen& x : s.run(0.2, true)) CHECK(!x.on_screen);

    s.overlay.press();
    for (const Seen& x : s.run(0.2, false)) CHECK(x.alpha == 0);  // nothing is seen before nexus's own frame
    const auto in = s.run(1, true, still);
    const Seen whole = s.run(0.05, true).back();
    int partial = 0, smaller = 0;
    for (std::size_t i = 0; i < in.size(); ++i) {
        partial += in[i].alpha > 0 && in[i].alpha < 1;
        smaller += in[i].bounds.size.width < whole.bounds.size.width;
        if (i > 0) CHECK(in[i].alpha >= in[i - 1].alpha);
    }
    std::printf("show: %zu steps, %d part seen, %d smaller\n", in.size(), partial, smaller);
    CHECK(partial >= 3 && smaller >= 3);
    CHECK(whole.on_screen && whole.alpha == 1 && std::fabs(whole.bounds.size.width - s.panel.screen.frame.size.width) < 1);
    CHECK(s.panel.isKeyWindow);
    // The keyboard, without activating nexus: the app from before stays in front.
    CHECK([NSWorkspace.sharedWorkspace.frontmostApplication isEqual:before]);

    s.overlay.press();
    const double pressed = CACurrentMediaTime();
    const auto out = s.run(1, true, still);
    std::printf("hide: %zu steps, off the screen %.0f ms after the press\n", out.size(), (CACurrentMediaTime() - pressed) * 1000);
    partial = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        partial += out[i].on_screen && out[i].alpha > 0 && out[i].alpha < 1;
        if (i > 0) CHECK(!out[i].on_screen || out[i].alpha <= out[i - 1].alpha);
    }
    CHECK(partial >= 3 && CACurrentMediaTime() - pressed < 0.25);
    for (const Seen& x : s.run(0.3, true)) CHECK(!x.on_screen);  // no afterimage
    CHECK(!s.panel.isKeyWindow && [NSWorkspace.sharedWorkspace.frontmostApplication isEqual:before]);

    s.overlay.press();
    (void)s.run(1, true, still);
    s.overlay.dismiss();
    CHECK(!s.run(0.05, true).back().on_screen);  // at once: only the hotkey fades
    [s.panel orderOut:nil];
}

}  // namespace

int main(int argc, char** argv) {
    if (!display_guard::allowed("core_apple_overlay_test")) return 3;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        if (argc > 1 && std::strcmp(argv[1], "--screen") == 0) {
            on_the_screen();
            return check::finish("apple_overlay --screen");
        }
        NSPanel* panel = win::make_overlay_panel(NSMakeRect(0, 0, 100, 100));
        CHECK(panel.animationBehavior == NSWindowAnimationBehaviorNone && !panel.restorable && !panel.isVisible);
        CHECK(panel.canBecomeKeyWindow && (panel.styleMask & NSWindowStyleMaskNonactivatingPanel) != 0);
        NSMutableArray<NSRunningApplication*>* others = [NSMutableArray array];
        for (NSRunningApplication* app in NSWorkspace.sharedWorkspace.runningApplications)
            if (![app isEqual:NSRunningApplication.currentApplication] && !app.terminated) [others addObject:app];
        CHECK(others.count >= 2);
        if (others.count < 2) return check::finish("apple_overlay");
        record_activations();
        the_keyboard_goes_back(others[0], others[1]);
        a_lost_keyboard_is_recovered_unless_given_away();
        command_tab_hides_at_the_press();
        a_listed_launcher_hides_it();
        the_process_is_hurried_while_in_front();
    }
    return check::finish("apple_overlay");
}
