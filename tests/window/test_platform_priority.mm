// Exercise the real macOS scheduling calls without displaying or activating a window. It still connects to the window
// server (NSApplication, NSWindow), so it runs only where display_guard.h allows.
#include "display_guard.h"
#include "platform.h"
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>
#include <mach/mach.h>
#include <mach/task_policy.h>
#include <unistd.h>
#import <AppKit/AppKit.h>
#import <objc/runtime.h>

@interface NotchTestScreen : NSObject
@property(nonatomic) NSRect frame;
@property(nonatomic) NSEdgeInsets safeAreaInsets;
@property(nonatomic) NSRect auxiliaryTopLeftArea;
@property(nonatomic) NSRect auxiliaryTopRightArea;
@end
@implementation NotchTestScreen
@end
@interface FlippedTestView : NSView
@end
@implementation FlippedTestView
- (BOOL)isFlipped { return YES; }
@end
@interface PriorityTestWindow : NSWindow
@property(nonatomic) BOOL pretendForeground;
@property(nonatomic) BOOL pretendVisible;
@property(nonatomic) int focusRequests;
@property(nonatomic, strong) NSScreen* testScreen;
@end
@implementation PriorityTestWindow
- (NSScreen*)screen { return self.testScreen ? self.testScreen : [super screen]; }
- (BOOL)isKeyWindow { return self.pretendForeground; }
- (BOOL)isVisible { return self.pretendForeground || self.pretendVisible; }
- (void)makeKeyAndOrderFront:(id)sender { (void)sender; ++self.focusRequests; self.pretendForeground = YES; }
- (BOOL)isMiniaturized { return NO; }
@end

// The focus hand-back after a hide (platform.h returnOverlayFocus), with AppKit's activation replaced, so that the test
// activates no app on the desktop it runs on: NSWorkspace's frontmost app is the test's, and each activation request is
// recorded, not sent.
static NSRunningApplication* testFront;
static NSRunningApplication* activated;
static NSRunningApplication* activatedFrom;
static NSRunningApplication* yielded;
static int activations, refusedActivations;

static void replace(Class cls, SEL selector, id block) {
    Method method = class_getInstanceMethod(cls, selector);
    if (!method) {
        std::fprintf(stderr, "no %s on %s\n", sel_getName(selector), class_getName(cls));
        std::exit(30);
    }
    method_setImplementation(method, imp_implementationWithBlock(block));
}

static void fakeActivation() {
    replace(NSWorkspace.class, @selector(frontmostApplication), ^NSRunningApplication*(id) { return testFront; });
    replace(NSRunningApplication.class, @selector(activateFromApplication:options:),
        ^BOOL(NSRunningApplication* app, NSRunningApplication* from, NSApplicationActivationOptions) {
            activated = app;
            activatedFrom = from;
            ++activations;
            return YES;
        });
    replace(NSRunningApplication.class, @selector(activateWithOptions:),
        ^BOOL(NSRunningApplication*, NSApplicationActivationOptions) { ++refusedActivations; return NO; });
    replace(NSApplication.class, @selector(yieldActivationToApplication:),
        ^(NSApplication*, NSRunningApplication* app) { yielded = app; });
}

// Owner, 2026-11-29: after a dismiss of the overlay, the app from before (Safari) must have the keyboard again with no
// click. Returns 0, or the failing check's code.
static int focusHandBack() {
    NSRunningApplication* me = NSRunningApplication.currentApplication;
    NSRunningApplication* other = nil;
    for (NSRunningApplication* app in NSWorkspace.sharedWorkspace.runningApplications)
        if (![app isEqual:me] && !app.terminated) { other = app; break; }
    if (!other) {
        std::fprintf(stderr, "no other running application to stand for the app from before the overlay\n");
        return 40;
    }
    fakeActivation();
    testFront = other;
    auto* window = [[PriorityTestWindow alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100)
        styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:YES];
    window.releasedWhenClosed = NO;
    const PrSurface surface{.kind = PrSurfaceKind_NsView, .handle = (__bridge void*)window.contentView};
    nexus::trackForegroundPriority(surface, {}, false);
    // A dismiss: the app frontmost at the show is activated again, as if from nexus, which yields to it.
    nexus::rememberOverlayFocusOwner(surface);
    testFront = me;
    nexus::returnOverlayFocus(surface, true);
    if (activations != 1 || ![activated isEqual:other] || ![activatedFrom isEqual:me] || ![yielded isEqual:other]) {
        std::fprintf(stderr, "hand-back: %d activations, activated %d from %d, yielded to %d, expected %d\n", activations,
            int(activated.processIdentifier), int(activatedFrom.processIdentifier), int(yielded.processIdentifier),
            int(other.processIdentifier));
        return 41;
    }
    // A hide after a loss or a hand-off to the browser activates nothing, and forgets the app.
    testFront = other;
    nexus::rememberOverlayFocusOwner(surface);
    nexus::returnOverlayFocus(surface, false);
    if (activations != 1) return 42;
    // A show while nexus itself is frontmost gives the keyboard back to the last other app that was activated.
    testFront = me;
    activated = nil;
    [NSWorkspace.sharedWorkspace.notificationCenter postNotificationName:NSWorkspaceDidActivateApplicationNotification
        object:NSWorkspace.sharedWorkspace userInfo:@{NSWorkspaceApplicationKey: me}];
    nexus::rememberOverlayFocusOwner(surface);
    nexus::returnOverlayFocus(surface, true);
    if (activations != 2 || ![activated isEqual:other]) return 43;
    // The hidden overlay takes no keyboard after the hide: recovery does not focus it.
    window.pretendForeground = NO;
    window.pretendVisible = NO;
    nexus::protectOverlayFocus(surface, true, true);
    if (window.focusRequests != 0) return 44;
    // Another app activated while the overlay shows (the person chose it) hides the overlay; the hand-back of that
    // hide goes to the app the person chose, never back to the one from before the show.
    NSRunningApplication* chosen = nil;
    for (NSRunningApplication* app in NSWorkspace.sharedWorkspace.runningApplications)
        if (![app isEqual:me] && ![app isEqual:other] && !app.terminated) { chosen = app; break; }
    if (!chosen) return 46;
    auto* shown = [[PriorityTestWindow alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100)
        styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:YES];
    shown.releasedWhenClosed = NO;
    shown.pretendVisible = YES;
    const PrSurface shownSurface{.kind = PrSurfaceKind_NsView, .handle = (__bridge void*)shown.contentView};
    nexus::trackForegroundPriority(shownSurface, [&] {
        shown.pretendVisible = NO;
        nexus::returnOverlayFocus(shownSurface, true);
    }, false);
    testFront = other;
    nexus::rememberOverlayFocusOwner(shownSurface);
    [NSWorkspace.sharedWorkspace.notificationCenter postNotificationName:NSWorkspaceDidActivateApplicationNotification
        object:nil userInfo:@{NSWorkspaceApplicationKey: chosen}];
    if (activations != 3 || ![activated isEqual:chosen]) return 47;
    if (refusedActivations != 0) return 45;
    [shown close];
    [window close];
    return 0;
}

// A launcher the client policy lists opening over the overlay (platform.h watchLaunchers), with the window list given by
// the test: the overlay's loss of the keyboard to a new window of a listed bundle id hides it, once, and marks the loss
// a yield so the focus protection takes nothing back; another id's window, or the listed app's status item, does not.
// Nothing is shown or activated on the desktop the test runs on. Returns 0, or the failing check's code.
static int launcherOpens() {
    std::vector<nexus::ScreenWindow> onScreen;
    nexus::setScreenWindowSource([&] { return onScreen; });
    auto* window = [[PriorityTestWindow alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100)
        styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:YES];
    window.releasedWhenClosed = NO;
    const PrSurface surface{.kind = PrSurfaceKind_NsView, .handle = (__bridge void*)window.contentView};
    nexus::trackForegroundPriority(surface, {}, false);
    std::vector<std::string> listed{"com.blacktree.Quicksilver"};
    int opened = 0;
    nexus::watchLaunchers(surface, [&] { return listed; }, [&] { ++opened; });
    auto center = NSNotificationCenter.defaultCenter;
    auto key = [&] {
        window.pretendForeground = YES;
        [center postNotificationName:NSWindowDidBecomeKeyNotification object:window];
    };
    auto lose = [&] {
        window.pretendForeground = NO;
        window.pretendVisible = YES;
        [center postNotificationName:NSWindowDidResignKeyNotification object:window];
    };
    // Shown with the keyboard; Safari and Quicksilver's status item on screen.
    onScreen = {{11, "com.apple.Safari", 0}, {12, "com.blacktree.Quicksilver", 25}};
    key();
    // Another id's panel takes the keyboard: no launcher's hide.
    onScreen.insert(onScreen.begin(), {14, "com.example.OtherLauncher", 8});
    lose();
    if (opened != 0) return 50;
    // Back, then Quicksilver's Control-Space panel takes the keyboard: hidden, and no focus recovery follows.
    onScreen = {{11, "com.apple.Safari", 0}, {12, "com.blacktree.Quicksilver", 25}};
    key();
    onScreen.insert(onScreen.begin(), {13, "com.blacktree.Quicksilver", 8});
    lose();
    if (opened != 1) return 51;
    const int before = window.focusRequests;
    nexus::protectOverlayFocus(surface, true, true);
    if (window.focusRequests != before) return 52;
    // A hidden overlay is never hidden again.
    window.pretendVisible = NO;
    onScreen.insert(onScreen.begin(), {15, "com.blacktree.Quicksilver", 8});
    [center postNotificationName:NSWindowDidResignKeyNotification object:window];
    if (opened != 1) return 53;
    // Shown again by the hotkey: Quicksilver closed, and an empty list hides for nothing.
    onScreen = {{11, "com.apple.Safari", 0}, {12, "com.blacktree.Quicksilver", 25}};
    key();
    listed.clear();
    onScreen.insert(onScreen.begin(), {13, "com.blacktree.Quicksilver", 8});
    lose();
    if (opened != 1) return 54;
    nexus::setScreenWindowSource({});
    window.pretendVisible = NO;
    [window close];
    return 0;
}

static task_role_t role() {
    task_category_policy_data_t category{};
    mach_msg_type_number_t count = TASK_CATEGORY_POLICY_COUNT;
    boolean_t defaults = FALSE;
    if (task_policy_get(mach_task_self(), TASK_CATEGORY_POLICY,
            reinterpret_cast<task_policy_t>(&category), &count, &defaults) != KERN_SUCCESS) return TASK_RENICED;
    return category.role;
}

// setActivationPolicy hands the process to the system, which writes its scheduling role a moment after the call
// returns: on a desktop session TASK_NONUI_APPLICATION, then TASK_DEFAULT_APPLICATION about 1 ms later, over any role the
// process set itself (over ssh, with no desktop session, it stays TASK_UNSPECIFIED). Read before that write, the role
// the checks below compare against is overwritten under them; on a loaded runner the write landed between them (the
// red of 2026-12-03, check 1 to 4 or 13 to 14 by timing). Waits for the write, at most 5 s.
static task_role_t settledRole() {
    for (int waited = 0; waited < 5000 && role() == TASK_NONUI_APPLICATION; ++waited) usleep(1000);
    return role();
}

static int run() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        // Nothing held: a loss of the keyboard reads the held keys and mouse (Command-Tab, a click outside the overlay)
        // to decide whether it was a yield, and the session's own were whatever the person at the runner's desktop held
        // (studio-1, check 10, intermittent: a held click or Command-Tab made the loss before it a yield, and the
        // overlay rightly took nothing back).
        nexus::setHeldInputSource([] { return nexus::HeldInput{}; });
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        const auto before = settledRole();
        auto* window = [[PriorityTestWindow alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100)
            styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:YES];
        window.releasedWhenClosed = NO;
        window.pretendForeground = YES;
        // The role compared against is the settled one, the window made: nothing writes it under the test.
        usleep(200000);
        if (role() != before) {
            std::fprintf(stderr, "the scheduling role changed under the test, from %d to %d\n", int(before), int(role()));
            return 15;
        }
        const auto boosted = before == TASK_FOREGROUND_APPLICATION || before == TASK_BACKGROUND_APPLICATION ||
            before == TASK_DEFAULT_APPLICATION ? TASK_FOREGROUND_APPLICATION : before;
        const PrSurface surface{.kind = PrSurfaceKind_NsView, .handle = (__bridge void*)window.contentView};
        int hides = 0;
        nexus::trackForegroundPriority(surface, [&] { ++hides; }, true);
        auto center = NSWorkspace.sharedWorkspace.notificationCenter;
        [center postNotificationName:NSWorkspaceDidActivateApplicationNotification object:nil
                        userInfo:@{NSWorkspaceApplicationKey: NSRunningApplication.currentApplication}];
        if (hides) return 20;
        auto other = NSWorkspace.sharedWorkspace.runningApplications;
        for (NSRunningApplication* app in other) {
            if (app.processIdentifier == NSRunningApplication.currentApplication.processIdentifier) continue;
            [center postNotificationName:NSWorkspaceDidActivateApplicationNotification object:nil
                                userInfo:@{NSWorkspaceApplicationKey: app}];
            if (hides != 1) return 21;
            break;
        }
        if (role() != boosted) return 1;
        nexus::updateForegroundPriority(surface, false);
        if (role() != before) return 2;
        nexus::updateForegroundPriority(surface, true);
        if (role() != boosted) return 3;
        window.pretendForeground = NO;
        [NSNotificationCenter.defaultCenter postNotificationName:NSWindowDidResignKeyNotification object:window];
        if (role() != before) return 4;
        // Also exercise a role the kernel permits us to restore, regardless of the test launcher.
        task_category_policy_data_t background{TASK_BACKGROUND_APPLICATION};
        if (task_policy_set(mach_task_self(), TASK_CATEGORY_POLICY,
                reinterpret_cast<task_policy_t>(&background), TASK_CATEGORY_POLICY_COUNT) != KERN_SUCCESS) return 12;
        window.pretendForeground = YES;
        [NSNotificationCenter.defaultCenter postNotificationName:NSWindowDidBecomeKeyNotification object:window];
        if (role() != TASK_FOREGROUND_APPLICATION) return 13;
        window.pretendForeground = NO;
        [NSNotificationCenter.defaultCenter postNotificationName:NSWindowDidResignKeyNotification object:window];
        if (role() != TASK_BACKGROUND_APPLICATION) return 14;
        // Restore only an already-focused visible overlay. Never activate a real desktop window in this test.
        nexus::protectOverlayFocus(surface, true, true);
        if (window.focusRequests != 0) return 8;
        window.pretendVisible = YES;
        nexus::protectOverlayFocus(surface, true, false);
        if (window.focusRequests != 0) return 9;
        nexus::protectOverlayFocus(surface, true, true);
        if (window.focusRequests != 1 || !window.isKeyWindow) return 10;
        nexus::protectOverlayFocus(surface, false, true);
        window.pretendForeground = NO;
        nexus::protectOverlayFocus(surface, true, true);
        if (window.focusRequests != 1) return 11;
        window.pretendForeground = YES;
        nexus::protectOverlayFocus(surface, true, true);
        [NSWorkspace.sharedWorkspace.notificationCenter postNotificationName:NSWorkspaceSessionDidResignActiveNotification object:nil];
        window.pretendForeground = NO;
        nexus::protectOverlayFocus(surface, true, true);
        if (window.focusRequests != 1) return 16;
        window.pretendVisible = NO;
        // Screen coordinates can be negative on a secondary display. The same notch must map correctly in both
        // AppKit view orientations, and disappear when the content is entirely below the camera housing.
        auto* screen = [NotchTestScreen new];
        screen.frame = NSMakeRect(-1000, -800, 1000, 800);
        screen.safeAreaInsets = NSEdgeInsetsMake(38, 0, 0, 0);
        screen.auxiliaryTopLeftArea = NSMakeRect(-1000, -38, 440, 38);
        screen.auxiliaryTopRightArea = NSMakeRect(-440, -38, 440, 38);
        [window setFrame:screen.frame display:NO];
        for (bool flipped : {false, true}) {
            window.contentView = flipped ? [[FlippedTestView alloc] initWithFrame:NSMakeRect(0, 0, 1000, 800)] :
                [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1000, 800)];
            const PrSurface test{.kind = PrSurfaceKind_NsView, .handle = (__bridge void*)window.contentView};
            window.testScreen = (NSScreen*)screen;
            const auto notch = nexus::displayNotch(test);
            window.testScreen = nil;
            if (std::abs(notch.left - 440) > 0.1 || std::abs(notch.right - 560) > 0.1 ||
                std::abs(notch.top) > 0.1 || std::abs(notch.bottom - 38) > 0.1) return 5;
            [window setFrame:NSMakeRect(-1000, -800, 1000, 760) display:NO];
            window.testScreen = (NSScreen*)screen;
            const auto below = nexus::displayNotch(test);
            window.testScreen = nil;
            if (below.bottom != 0) return 6;
            [window setFrame:screen.frame display:NO];
        }
        screen.safeAreaInsets = NSEdgeInsetsMake(0, 0, 0, 0);
        const PrSurface test{.kind = PrSurfaceKind_NsView, .handle = (__bridge void*)window.contentView};
        window.testScreen = (NSScreen*)screen;
        const auto unobstructed = nexus::displayNotch(test);
        window.testScreen = nil;
        if (unobstructed.bottom != 0 || nexus::displayNotch({}).bottom != 0) return 7;
        [window close];
        if (const int failed = focusHandBack()) return failed;
        if (const int failed = launcherOpens()) return failed;
        // The overlay's panel as Prax makes it (borderless, non-activating), never shown here: prepareOverlayPanel
        // turns off AppKit's own order in and order out animation, whose zoom and fade ran apart from nexus's frames
        // (it drew the panel before a show's frame and after a hide, the flash of 2026-11-30), and its restoration.
        // The toggle's zoom and fade is not gone with it: nexus draws it itself, from its own frame (toggle_motion.h,
        // scaleOverlay; Glenn, 2026-12-04: "get it back, and lock that in."), measured on the window server by
        // window_functional_toggle_zoom. Here scaleOverlay refuses a window that is not on the window server yet.
        auto* panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100)
            styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel backing:NSBackingStoreBuffered
            defer:YES];
        panel.releasedWhenClosed = NO;
        if (panel.animationBehavior == NSWindowAnimationBehaviorNone) return 30;   // the default animates
        const PrSurface overlay{.kind = PrSurfaceKind_NsView, .handle = (__bridge void*)panel.contentView};
        nexus::prepareOverlayPanel(overlay);
        if (panel.animationBehavior != NSWindowAnimationBehaviorNone) return 31;
        if (panel.restorable) return 32;
        if (panel.isVisible) return 33;   // it changes nothing on screen
        if (nexus::scaleOverlay({}, 0.5)) return 34;     // no surface: nothing
        nexus::prepareOverlayPanel({});   // no surface: nothing
        [panel close];
    }
    std::puts("foreground scheduling, notch coordinate conversion, the focus hand-back, a listed launcher's hide and "
              "the overlay panel's "
              "animation (AppKit's off, nexus's own toggle zoom kept) passed");
    return 0;
}

int main() {
    if (const int refused = nexus_test::refuseWithoutTestDisplay("nexus_platform_priority_tests")) return refused;
    const int failed = run();
    if (failed) std::fprintf(stderr, "nexus_platform_priority_tests: check %d failed\n", failed);
    return failed;
}
