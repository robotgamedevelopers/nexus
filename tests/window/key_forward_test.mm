// Command-Escape through AppKit's real key path (src/key_forward.h): NSApp sendEvent: with a synthesized event, a
// borderless non-activating panel made as Prax makes the overlay (app_appkit_window.mm setVisible), and a view with the
// key contract of Prax's PrAppKitView (keyDown: hands every Command chord to the program; doCommandBySelector: drops
// what the input system makes of a key; no cancelOperation:), first responder, as the prompt's focus leaves it.
//
// The failure of 2026-11-29: AppKit never calls the view's keyDown: for Command-Escape. Once no performKeyEquivalent:
// takes it, NSWindow makes it a cancel command, which Prax's view drops, so the window's stop binding never ran and the
// press beeped. With forwardCommandEscape the chord reaches the program once, and AppKit sees nothing of it.
//
// The panel sits off screen and transparent, but it does take the key focus while the test runs, so the test runs only
// where display_guard.h allows (never on a person's screen), and there a missing screen or key window fails it. With
// NEXUS_KEY_FORWARD_OFF=1 the forwarding is not installed, and the test fails as nexus did.

#include "display_guard.h"
#include "key_forward.h"

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

static std::vector<std::string> program;     // what reached the program: Prax's KeyDown events, as "code/mods"
static std::vector<std::string> commands;    // what the view's doCommandBySelector: dropped
static int beeps = 0;                        // a key no responder took: AppKit's NSBeep

@interface PraxLikeView : NSView <NSTextInputClient>
@end
@implementation PraxLikeView
- (BOOL)acceptsFirstResponder { return YES; }
- (void)deliver:(NSEvent*)e {
    program.push_back(std::to_string(e.keyCode) + "/" +
        std::to_string((e.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask) >> 16));
}
- (void)keyDown:(NSEvent*)e {
    // As Prax: a Command chord types nothing, and goes to the program as it is.
    if ((e.modifierFlags & NSEventModifierFlagCommand) != 0) {
        [self deliver:e];
        return;
    }
    [self interpretKeyEvents:@[ e ]];
    [self deliver:e];
}
- (void)doCommandBySelector:(SEL)selector { commands.push_back(sel_getName(selector)); }
- (void)insertText:(id)s replacementRange:(NSRange)r { (void)s; (void)r; }
- (void)setMarkedText:(id)s selectedRange:(NSRange)a replacementRange:(NSRange)b { (void)s; (void)a; (void)b; }
- (void)unmarkText {}
- (NSRange)selectedRange { return NSMakeRange(0, 0); }
- (NSRange)markedRange { return NSMakeRange(NSNotFound, 0); }
- (BOOL)hasMarkedText { return NO; }
- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r; (void)a; return nil;
}
- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText { return @[]; }
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a { (void)r; (void)a; return NSZeroRect; }
- (NSUInteger)characterIndexForPoint:(NSPoint)p { (void)p; return 0; }
@end

@interface PraxLikePanel : NSPanel
@end
@implementation PraxLikePanel
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return NO; }
- (void)noResponderFor:(SEL)selector { (void)selector; ++beeps; }
@end

static void press(NSWindow* window, unsigned short code, NSString* chars, NSEventModifierFlags flags, bool repeat = false) {
    NSEvent* e = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:flags timestamp:0
        windowNumber:window.windowNumber context:nil characters:chars charactersIgnoringModifiers:chars
        isARepeat:repeat keyCode:code];
    [NSApp sendEvent:e];
}

static bool reachedProgram(const std::string& chord) {
    for (const auto& p : program) if (p == chord) return true;
    return false;
}

int main() {
    if (const int refused = nexus_test::refuseWithoutTestDisplay("nexus_key_forward_tests")) return refused;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        if (NSScreen.screens.count == 0) {
            std::fprintf(stderr, "key_forward_test: no screen, so no key window: failed (a test is never skipped)\n");
            return 1;
        }
        PraxLikePanel* panel = [[PraxLikePanel alloc] initWithContentRect:NSMakeRect(-20000, -20000, 200, 200)
            styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel backing:NSBackingStoreBuffered
            defer:NO];
        panel.floatingPanel = YES;
        panel.becomesKeyOnlyIfNeeded = NO;
        panel.alphaValue = 0;
        PraxLikeView* view = [[PraxLikeView alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)];
        panel.contentView = view;
        [panel makeKeyAndOrderFront:nil];
        [panel makeFirstResponder:view];
        if (!panel.isKeyWindow) {
            std::fprintf(stderr, "key_forward_test: the panel did not become key on this desktop: failed (a test is never "
                "skipped)\n");
            return 1;
        }
        const unsigned cmd = unsigned(NSEventModifierFlagCommand >> 16);
        const std::string cmdEscape = std::to_string(kVK_Escape) + "/" + std::to_string(cmd);

        std::vector<unsigned> delivered;
        void* monitor = nullptr;
        if (!std::getenv("NEXUS_KEY_FORWARD_OFF"))
            monitor = nexus::forwardCommandEscape((__bridge void*)view, [&](unsigned held) { delivered.push_back(held); });

        // Command-Escape reaches the program once, by the forwarding, and AppKit neither makes a cancel of it nor
        // beeps.
        press(panel, kVK_Escape, @"\x1b", NSEventModifierFlagCommand);
        CHECK(delivered.size() == 1 && delivered[0] == 0);
        CHECK(!reachedProgram(cmdEscape));          // AppKit still never gives the view the chord
        CHECK(commands.empty());
        CHECK(beeps == 0);
        // With Shift held, the modifier goes with it; a repeat is not a second press.
        press(panel, kVK_Escape, @"\x1b", NSEventModifierFlagCommand | NSEventModifierFlagShift);
        press(panel, kVK_Escape, @"\x1b", NSEventModifierFlagCommand, true);
        CHECK(delivered.size() == 2 && delivered.back() == nexus::kForwardShift);
        // Escape alone, and other Command chords, take the view's own path, untouched.
        program.clear();
        press(panel, kVK_Escape, @"\x1b", 0);
        press(panel, kVK_ANSI_1, @"1", NSEventModifierFlagCommand);
        CHECK(delivered.size() == 2);
        CHECK(reachedProgram(std::to_string(kVK_Escape) + "/0"));
        CHECK(reachedProgram(std::to_string(kVK_ANSI_1) + "/" + std::to_string(cmd)));
        // Stopped, the forwarding takes nothing more.
        nexus::stopForwarding(monitor);
        commands.clear();
        press(panel, kVK_Escape, @"\x1b", NSEventModifierFlagCommand);
        CHECK(delivered.size() == 2);
        CHECK(!reachedProgram(cmdEscape));

        // Command-H is hide mode's key, never the app's Hide (key_forward.h releaseHideKey). The main menu is made as
        // Prax makes it (app_appkit_menu.mm applicationMenuItem: Hide on Command-H, Hide Others on Command-Option-H).
        // With the key released the chord reaches the program once and the app stays shown; Hide stays in the menu.
        // With NEXUS_KEY_FORWARD_OFF=1 it is not released, and the press hides the app, as it did.
        NSMenu* bar = [[NSMenu alloc] init];
        NSMenu* appMenu = [[NSMenu alloc] init];
        NSMenuItem* hide = [appMenu addItemWithTitle:@"Hide test" action:@selector(hide:) keyEquivalent:@"h"];
        NSMenuItem* others = [appMenu addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:)
            keyEquivalent:@"h"];
        others.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
        [appMenu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
        NSMenuItem* top = [[NSMenuItem alloc] init];
        top.submenu = appMenu;
        [bar addItem:top];
        NSApp.mainMenu = bar;
        if (!std::getenv("NEXUS_KEY_FORWARD_OFF"))
            CHECK(nexus::releaseHideKey() == 1);
        CHECK(hide.keyEquivalent.length == 0 && [appMenu indexOfItem:hide] == 0);
        CHECK([others.keyEquivalent isEqualToString:@"h"]);
        program.clear();
        press(panel, kVK_ANSI_H, @"h", NSEventModifierFlagCommand);
        CHECK(!NSApp.isHidden);
        CHECK(reachedProgram(std::to_string(kVK_ANSI_H) + "/" + std::to_string(cmd)));
        CHECK(program.size() == 1);
        if (NSApp.isHidden) [NSApp unhide:nil];
        [panel orderOut:nil];
    }
    if (failures) std::fprintf(stderr, "key_forward_test: %d failed\n", failures);
    else std::printf("key_forward_test: ok\n");
    return failures ? 1 : 0;
}
