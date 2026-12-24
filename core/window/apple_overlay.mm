// nexus core, layer 8: the overlay on macOS (window/apple_overlay.h).
#import "window/apple_overlay.h"
#include "window/apple_wake.h"

#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/task_policy.h>
#include <pthread/qos.h>

#include <algorithm>
#include <cstdio>
#include <utility>
#include <vector>

// Interactive work that does not keep the Mac awake.
static NSActivityOptions interactive_activity() {
    NSActivityOptions options = NSActivityUserInitiated | NSActivityLatencyCritical;
    if (@available(macOS 13.0, *)) options = NSActivityUserInteractive;
    return options & ~NSActivityIdleSystemSleepDisabled;
}

@interface NexusOverlayPanel : NSPanel
@end

@implementation NexusOverlayPanel
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

@implementation NexusForegroundPriority {
    __weak NSWindow* window_;
    BOOL enabled_;
    id activity_;
    pthread_override_t qos_;
    task_role_t previous_;
}

- (instancetype)initWithWindow:(NSWindow*)window enabled:(BOOL)enabled {
    self = [super init];
    if (!self) return nil;
    window_ = window;
    enabled_ = enabled;
    previous_ = TASK_UNSPECIFIED;
    for (NSNotificationName name in @[NSWindowDidBecomeKeyNotification, NSWindowDidResignKeyNotification,
                                      NSWindowDidMiniaturizeNotification, NSWindowWillCloseNotification])
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(changed:) name:name object:window];
    [self apply:[self inFront]];
    return self;
}

- (BOOL)inFront { return window_.isKeyWindow && window_.isVisible && !window_.isMiniaturized; }

- (void)changed:(NSNotification*)notification {
    const BOOL leaving = [notification.name isEqualToString:NSWindowDidResignKeyNotification] ||
                         [notification.name isEqualToString:NSWindowWillCloseNotification];
    [self apply:!leaving && [self inFront]];
}

- (void)setEnabled:(BOOL)enabled {
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    [self apply:[self inFront]];
}

- (void)setRole:(task_role_t)role what:(const char*)what {
    task_category_policy_data_t category{role};
    const auto status = task_policy_set(mach_task_self(), TASK_CATEGORY_POLICY, reinterpret_cast<task_policy_t>(&category),
                                        TASK_CATEGORY_POLICY_COUNT);
    if (status != KERN_SUCCESS)
        std::fprintf(stderr, "nexus: %s scheduling could not be set: %s\n", what, mach_error_string(status));
}

- (void)apply:(BOOL)front {
    const BOOL want = front && enabled_;
    if (want == (activity_ != nil)) return;
    if (!want) {
        [NSProcessInfo.processInfo endActivity:activity_];
        activity_ = nil;
        if (qos_) { pthread_override_qos_class_end_np(qos_); qos_ = nullptr; }
        if (previous_ != TASK_UNSPECIFIED) [self setRole:previous_ what:"normal"];
        previous_ = TASK_UNSPECIFIED;
        return;
    }
    task_category_policy_data_t category{};
    mach_msg_type_number_t count = TASK_CATEGORY_POLICY_COUNT;
    boolean_t defaults = FALSE;
    const auto read = task_policy_get(mach_task_self(), TASK_CATEGORY_POLICY, reinterpret_cast<task_policy_t>(&category),
                                      &count, &defaults);
    // Not every role the system reports can be set again (a program started from a shell has none): those are left.
    const bool restorable = read == KERN_SUCCESS && (category.role == TASK_FOREGROUND_APPLICATION ||
        category.role == TASK_BACKGROUND_APPLICATION || category.role == TASK_DEFAULT_APPLICATION);
    if (restorable) {
        previous_ = category.role;
        [self setRole:TASK_FOREGROUND_APPLICATION what:"foreground"];
    }
    qos_ = pthread_override_qos_class_start_np(pthread_self(), QOS_CLASS_USER_INTERACTIVE, 0);
    activity_ = [NSProcessInfo.processInfo beginActivityWithOptions:
        interactive_activity() reason:@"Interactive nexus window"];
}

- (void)stop {
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [self apply:NO];
}

- (void)dealloc { [self stop]; }
@end

@implementation NexusOverlayWatch {
    nexus::core::window::AppleOverlay* overlay_;  // it stops this watch before it goes
    NSTimer* reading_;
}

- (instancetype)initWithOverlay:(nexus::core::window::AppleOverlay*)overlay window:(NSWindow*)window {
    self = [super init];
    if (!self) return nil;
    overlay_ = overlay;
    NSNotificationCenter* local = NSNotificationCenter.defaultCenter;
    [local addObserver:self selector:@selector(becameKey:) name:NSWindowDidBecomeKeyNotification object:window];
    [local addObserver:self selector:@selector(resignedKey:) name:NSWindowDidResignKeyNotification object:window];
    NSNotificationCenter* workspace = NSWorkspace.sharedWorkspace.notificationCenter;
    [workspace addObserver:self selector:@selector(activated:) name:NSWorkspaceDidActivateApplicationNotification object:nil];
    for (NSNotificationName name in @[NSWorkspaceWillSleepNotification, NSWorkspaceScreensDidSleepNotification,
                                      NSWorkspaceSessionDidResignActiveNotification])
        [workspace addObserver:self selector:@selector(suspended:) name:name object:nil];
    return self;
}

- (void)readSwitcher {
    if (reading_ || !overlay_) return;
    __weak NexusOverlayWatch* weak = self;
    reading_ = [NSTimer timerWithTimeInterval:0.008 repeats:YES block:^(NSTimer* timer) {
        NexusOverlayWatch* watch = weak;
        if (watch && watch->overlay_ && watch->overlay_->read_switcher()) return;
        [timer invalidate];
        if (watch) watch->reading_ = nil;
    }];
    [NSRunLoop.mainRunLoop addTimer:reading_ forMode:NSRunLoopCommonModes];
}

- (void)stop {
    overlay_ = nullptr;
    [reading_ invalidate];
    reading_ = nil;
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:self];
}

- (void)becameKey:(NSNotification*)notification { (void)notification; if (overlay_) overlay_->became_key(); }
- (void)resignedKey:(NSNotification*)notification { (void)notification; if (overlay_) overlay_->resigned_key(); }
- (void)suspended:(NSNotification*)notification { (void)notification; if (overlay_) overlay_->suspended(); }
- (void)activated:(NSNotification*)notification {
    NSRunningApplication* app = notification.userInfo[NSWorkspaceApplicationKey];
    if (overlay_ && app && ![app isEqual:NSRunningApplication.currentApplication]) overlay_->other_app_activated(app);
}
@end

namespace nexus::core::window {
namespace {

constexpr EventHotKeyID kHotkeyId{0x4E585648u, 1};  // NXVH
constexpr double kLauncherSecondLook = 0.05, kTransitionSeconds = 0.35;

// The windows on the screen of other programs. The owner and the level need no permission; the title, which would
// need Screen Recording, is never read.
std::vector<ScreenWindow> screen_windows() {
    std::vector<ScreenWindow> out;
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                                 kCGNullWindowID);
    if (!list) return out;
    NSArray* windows = CFBridgingRelease(list);
    const pid_t me = NSProcessInfo.processInfo.processIdentifier;
    for (NSDictionary* w in windows) {
        const pid_t pid = [w[(__bridge NSString*)kCGWindowOwnerPID] intValue];
        if (pid == me) continue;
        ScreenWindow each;
        each.id = [w[(__bridge NSString*)kCGWindowNumber] unsignedIntValue];
        each.layer = [w[(__bridge NSString*)kCGWindowLayer] intValue];
        NSString* bundle = [NSRunningApplication runningApplicationWithProcessIdentifier:pid].bundleIdentifier;
        if (bundle) each.bundle = bundle.UTF8String;
        out.push_back(std::move(each));
    }
    return out;
}

HeldInput held_input() {
    HeldInput held;
    held.command = (NSEvent.modifierFlags & NSEventModifierFlagCommand) != 0;
    held.tab = CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, kVK_Tab);
    held.mouse_button = NSEvent.pressedMouseButtons != 0;
    held.mouse = NSEvent.mouseLocation;
    return held;
}

// The window server's transform of a window, from the screen's points to the window's: what AppKit's own zoom uses. In
// CoreGraphics since Mac OS X 10.4 and not in its headers, so it is looked up by name, once.
struct WindowTransform {
    int (*connection)() = nullptr;
    int (*set)(int, int, CGAffineTransform) = nullptr;
};

const WindowTransform& window_transform() {
    static const WindowTransform t = [] {
        WindowTransform found;
        found.connection = reinterpret_cast<int (*)()>(::dlsym(RTLD_DEFAULT, "CGSMainConnectionID"));
        found.set = reinterpret_cast<int (*)(int, int, CGAffineTransform)>(::dlsym(RTLD_DEFAULT, "CGSSetWindowTransform"));
        if (!found.connection || !found.set) {
            found = {};
            std::fputs("nexus: this macOS has no window transform (CGSSetWindowTransform), so the overlay fades without "
                       "its zoom\n", stderr);
        }
        return found;
    }();
    return t;
}

void scale_window(NSWindow* window, double scale) {
    const WindowTransform& t = window_transform();
    if (!t.set || window.windowNumber <= 0 || !(scale > 0)) return;
    // A screen point p shows the window's point (p - origin - centre) / scale + centre, in the window server's top-left
    // coordinates.
    const NSRect frame = window.frame;
    const double x = frame.origin.x, y = NSMaxY(NSScreen.screens.firstObject.frame) - NSMaxY(frame);
    const double w = frame.size.width, h = frame.size.height, k = 1 / scale;
    (void)t.set(t.connection(), static_cast<int>(window.windowNumber),
                CGAffineTransformMake(k, 0, 0, k, w / 2 - (x + w / 2) * k, h / 2 - (y + h / 2) * k));
}

// A physical key by its W3C code name (UI Events KeyboardEvent code), as v1's settings name it.
bool mac_key_of_code(const std::string& code, std::uint32_t& out) {
    struct Key { const char* code; std::uint32_t key; };
    static constexpr Key kKeys[] = {
        {"KeyA", kVK_ANSI_A}, {"KeyB", kVK_ANSI_B}, {"KeyC", kVK_ANSI_C}, {"KeyD", kVK_ANSI_D}, {"KeyE", kVK_ANSI_E},
        {"KeyF", kVK_ANSI_F}, {"KeyG", kVK_ANSI_G}, {"KeyH", kVK_ANSI_H}, {"KeyI", kVK_ANSI_I}, {"KeyJ", kVK_ANSI_J},
        {"KeyK", kVK_ANSI_K}, {"KeyL", kVK_ANSI_L}, {"KeyM", kVK_ANSI_M}, {"KeyN", kVK_ANSI_N}, {"KeyO", kVK_ANSI_O},
        {"KeyP", kVK_ANSI_P}, {"KeyQ", kVK_ANSI_Q}, {"KeyR", kVK_ANSI_R}, {"KeyS", kVK_ANSI_S}, {"KeyT", kVK_ANSI_T},
        {"KeyU", kVK_ANSI_U}, {"KeyV", kVK_ANSI_V}, {"KeyW", kVK_ANSI_W}, {"KeyX", kVK_ANSI_X}, {"KeyY", kVK_ANSI_Y},
        {"KeyZ", kVK_ANSI_Z}, {"Digit0", kVK_ANSI_0}, {"Digit1", kVK_ANSI_1}, {"Digit2", kVK_ANSI_2},
        {"Digit3", kVK_ANSI_3}, {"Digit4", kVK_ANSI_4}, {"Digit5", kVK_ANSI_5}, {"Digit6", kVK_ANSI_6},
        {"Digit7", kVK_ANSI_7}, {"Digit8", kVK_ANSI_8}, {"Digit9", kVK_ANSI_9}, {"Backquote", kVK_ANSI_Grave},
        {"Minus", kVK_ANSI_Minus}, {"Equal", kVK_ANSI_Equal}, {"BracketLeft", kVK_ANSI_LeftBracket},
        {"BracketRight", kVK_ANSI_RightBracket}, {"Backslash", kVK_ANSI_Backslash}, {"Semicolon", kVK_ANSI_Semicolon},
        {"Quote", kVK_ANSI_Quote}, {"Comma", kVK_ANSI_Comma}, {"Period", kVK_ANSI_Period}, {"Slash", kVK_ANSI_Slash},
        {"IntlBackslash", kVK_ISO_Section}, {"Space", kVK_Space}, {"Tab", kVK_Tab}, {"Enter", kVK_Return},
        {"Escape", kVK_Escape}, {"Backspace", kVK_Delete}, {"Delete", kVK_ForwardDelete}, {"Home", kVK_Home},
        {"End", kVK_End}, {"PageUp", kVK_PageUp}, {"PageDown", kVK_PageDown}, {"ArrowUp", kVK_UpArrow},
        {"ArrowDown", kVK_DownArrow}, {"ArrowLeft", kVK_LeftArrow}, {"ArrowRight", kVK_RightArrow}, {"F1", kVK_F1},
        {"F2", kVK_F2}, {"F3", kVK_F3}, {"F4", kVK_F4}, {"F5", kVK_F5}, {"F6", kVK_F6}, {"F7", kVK_F7}, {"F8", kVK_F8},
        {"F9", kVK_F9}, {"F10", kVK_F10}, {"F11", kVK_F11}, {"F12", kVK_F12}, {"F13", kVK_F13}, {"F14", kVK_F14},
        {"F15", kVK_F15}, {"F16", kVK_F16}, {"F17", kVK_F17}, {"F18", kVK_F18}, {"F19", kVK_F19}, {"F20", kVK_F20},
        {"Numpad0", kVK_ANSI_Keypad0}, {"Numpad1", kVK_ANSI_Keypad1}, {"Numpad2", kVK_ANSI_Keypad2},
        {"Numpad3", kVK_ANSI_Keypad3}, {"Numpad4", kVK_ANSI_Keypad4}, {"Numpad5", kVK_ANSI_Keypad5},
        {"Numpad6", kVK_ANSI_Keypad6}, {"Numpad7", kVK_ANSI_Keypad7}, {"Numpad8", kVK_ANSI_Keypad8},
        {"Numpad9", kVK_ANSI_Keypad9}, {"NumpadAdd", kVK_ANSI_KeypadPlus}, {"NumpadComma", kVK_JIS_KeypadComma},
        {"NumpadDecimal", kVK_ANSI_KeypadDecimal}, {"NumpadDivide", kVK_ANSI_KeypadDivide},
        {"NumpadEnter", kVK_ANSI_KeypadEnter}, {"NumpadEqual", kVK_ANSI_KeypadEquals},
        {"NumpadMultiply", kVK_ANSI_KeypadMultiply}, {"NumpadSubtract", kVK_ANSI_KeypadMinus},
        {"NumLock", kVK_ANSI_KeypadClear}, {"Help", kVK_Help}, {"Insert", kVK_Help}, {"IntlRo", kVK_JIS_Underscore},
        {"IntlYen", kVK_JIS_Yen}, {"Lang1", kVK_JIS_Kana}, {"Lang2", kVK_JIS_Eisu},
    };
    for (const auto& each : kKeys) {
        if (code == each.code) { out = each.key; return true; }
    }
    return false;
}

}  // namespace

NSPanel* make_overlay_panel(NSRect content) {
    NSPanel* panel = [[NexusOverlayPanel alloc] initWithContentRect:content
        styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
        backing:NSBackingStoreBuffered defer:NO];
    panel.floatingPanel = YES;
    panel.hidesOnDeactivate = NO;
    panel.becomesKeyOnlyIfNeeded = NO;
    panel.level = NSStatusWindowLevel;
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
        NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    panel.hasShadow = NO;
    panel.opaque = NO;
    panel.backgroundColor = NSColor.clearColor;
    // AppKit's own order-in and order-out animation would draw the panel before nexus's frame, and after its hide.
    panel.animationBehavior = NSWindowAnimationBehaviorNone;
    panel.restorable = NO;
    return panel;
}

DesktopSources desktop_sources() { return {screen_windows, held_input}; }

AppleOverlay::AppleOverlay(NSWindow* window, OverlaySettings settings, DesktopSources desktop)
    : window_(window), desktop_(std::move(desktop)), overlay_(*this, std::move(settings)) {}

AppleOverlay::~AppleOverlay() {
    unregister_hotkey();
    [watch_ stop];
    [priority_ stop];
    end_transition();
}

double AppleOverlay::now() noexcept { return CACurrentMediaTime(); }

void AppleOverlay::watch() {
    priority_ = [[NexusForegroundPriority alloc] initWithWindow:window_ enabled:overlay_.settings().foreground_priority];
    watch_ = [[NexusOverlayWatch alloc] initWithOverlay:this window:window_];
    NSRunningApplication* front = NSWorkspace.sharedWorkspace.frontmostApplication;
    if (front && ![front isEqual:NSRunningApplication.currentApplication]) last_other_ = front;
}

void AppleOverlay::start(bool settings_follow) {
    watch();
    // At the size it shows at before the first show, so that frame is already the right one.
    (void)cover_screen();
    if (!settings_follow) configure(overlay_.settings());
}

void AppleOverlay::configure(const OverlaySettings& next) {
    using Took = OverlayHotkeyHolder::Took;
    OverlaySettings settings = next;
    std::uint32_t key = 0;
    if (!mac_key_of_code(settings.hotkey_code, key)) {
        std::fprintf(stderr, "nexus: '%s' is no key this Mac has, so the hotkey stays %s\n", settings.hotkey_code.c_str(),
                     overlay_.settings().hotkey_code.c_str());
        settings.hotkey_code = overlay_.settings().hotkey_code;
        settings.hotkey_modifiers = overlay_.settings().hotkey_modifiers;
    }
    OSStatus refused = noErr;
    const Took took = holder_.take({settings.hotkey_code, settings.hotkey_modifiers}, [&](const OverlayHotkey& want) {
        unregister_hotkey();
        const OSStatus status = register_hotkey(want.code, want.modifiers);
        if (status != noErr && refused == noErr) refused = status;
        return status == noErr;
    });
    overlay_.set_hotkey(holder_.held());
    if (took == Took::kept) {
        std::fprintf(stderr, "nexus: the hotkey (%s) is not to be had (macOS error %d), so the one before stays\n",
                     settings.hotkey_code.c_str(), static_cast<int>(refused));
        settings.hotkey_code = holder_.wanted().code;
        settings.hotkey_modifiers = holder_.wanted().modifiers;
    }
    const bool first = took == Took::launched || took == Took::refused_first;
    if (first || settings.accessory != overlay_.settings().accessory)
        [NSApp setActivationPolicy:settings.accessory ? NSApplicationActivationPolicyAccessory
                                                      : NSApplicationActivationPolicyRegular];
    [priority_ setEnabled:settings.foreground_priority];
    overlay_.configure(std::move(settings));
    if (took == Took::launched) noticed(OverlayNotice::launched);
    if (took != Took::refused_first) return;
    std::fprintf(stderr, "nexus: could not register the hotkey (%s, macOS error %d), so the overlay is shown now. Free "
                         "the shortcut and relaunch nexus to enable it.\n", holder_.wanted().code.c_str(),
                 static_cast<int>(refused));
    present();
}

void AppleOverlay::set_there(bool there) {
    if (there) return;
    if (window_.isVisible) dismiss();
    unregister_hotkey();
    holder_ = {};
    notices_.clear();
}

bool AppleOverlay::take_notice(OverlayNotice& out) {
    if (notices_.empty()) return false;
    out = notices_.front();
    notices_.pop_front();
    return true;
}

void AppleOverlay::frame() {
    const double t = now();
    if (transition_ && t >= transition_until_) end_transition();
    if (read_switcher()) [watch_ readSwitcher];
    if (launcher_check_at_ > 0 && t >= launcher_check_at_) {
        launcher_check_at_ = 0;
        (void)launcher_opened();
    }
    overlay_.frame(t);
}

void AppleOverlay::frame_shown(std::uint64_t answers) {
    // The frame reaches the window server before the alpha that lets it be seen.
    if (overlay_.veiled()) [CATransaction flush];
    overlay_.frame_ready(answers, now());
}

// Command-Tab is the system's: no event brings its Tab, and by the time the keyboard is lost Tab may be up. So while the
// overlay has the keyboard with Command held, Tab's key state is read, and the press itself is the switch.
bool AppleOverlay::read_switcher() {
    if (!has_keyboard() || !shown_to_person()) return false;
    const HeldInput held = desktop_.held();
    if (!app_switcher_held(held.command, held.tab)) return held.command;
    yielded_ = true;
    overlay_.note_switched_away();
    return false;
}

bool AppleOverlay::take_quit_key(NSEvent* event) {
    constexpr NSEventModifierFlags held = NSEventModifierFlagCommand | NSEventModifierFlagShift |
                                          NSEventModifierFlagControl | NSEventModifierFlagOption;
    if ((event.type != NSEventTypeKeyDown && event.type != NSEventTypeKeyUp) || event.window != window_ ||
        (event.modifierFlags & held) != NSEventModifierFlagCommand ||
        ![event.charactersIgnoringModifiers.lowercaseString isEqualToString:@"q"]) return false;
    if (event.type == NSEventTypeKeyDown && !event.isARepeat) dismiss();
    return true;
}

void AppleOverlay::became_key() {
    yielded_ = false;
    launcher_check_at_ = 0;
    if (!overlay_.settings().hide_when_apps_open.empty())
        launchers_.keyed(desktop_.windows(), overlay_.settings().hide_when_apps_open);
}

// A listed launcher's panel took the keyboard: the loss is on purpose, and the overlay hides.
bool AppleOverlay::launcher_opened() {
    const auto& listed = overlay_.settings().hide_when_apps_open;
    if (listed.empty() || has_keyboard() || !shown_to_person()) return false;
    if (!launchers_.key_lost(desktop_.windows(), listed)) return false;
    yielded_ = true;
    overlay_.note_switched_away();
    return true;
}

void AppleOverlay::resigned_key() {
    // Its panel is ordered in as it takes the keyboard: looked for now, and once more a moment after.
    if (!launcher_opened()) launcher_check_at_ = now() + kLauncherSecondLook;
    const HeldInput held = desktop_.held();
    const bool switching = app_switcher_held(held.command, held.tab);
    const bool clicked_outside = held.mouse_button && !NSPointInRect(held.mouse, window_.frame);
    yielded_ = yielded_ || switching || clicked_outside || NSApp.modalWindow != nil || window_.attachedSheet != nil;
}

void AppleOverlay::other_app_activated(NSRunningApplication* app) {
    last_other_ = app;
    if (!shown_to_person()) return;
    yielded_ = true;
    // The person went to this app: a keyboard given back after this hide goes to it, never to the app from before.
    focus_owner_ = app;
    dismiss();
}

bool AppleOverlay::cover_screen() {
    NSScreen* screen = NSScreen.mainScreen;
    for (NSScreen* each in NSScreen.screens) {
        if (NSMouseInRect(NSEvent.mouseLocation, each.frame, NO)) { screen = each; break; }
    }
    if (!screen) return false;
    [window_ setFrame:screen.frame display:NO];
    return true;
}

void AppleOverlay::set_look(ToggleLook look) {
    window_.alphaValue = look.alpha;
    scale_window(window_, look.scale);
}

void AppleOverlay::remember_focus_owner() {
    NSRunningApplication* front = NSWorkspace.sharedWorkspace.frontmostApplication;
    if (front && ![front isEqual:NSRunningApplication.currentApplication]) focus_owner_ = front;
    else if (!focus_owner_) focus_owner_ = last_other_;
}

void AppleOverlay::return_focus(bool give_back) {
    NSRunningApplication* owner = focus_owner_;
    focus_owner_ = nil;
    if (!give_back) return;
    NSRunningApplication* me = NSRunningApplication.currentApplication;
    if (!owner || owner.terminated) {
        owner = NSWorkspace.sharedWorkspace.frontmostApplication;
        if (!owner || [owner isEqual:me]) owner = last_other_;
    }
    if (!owner || owner.terminated || [owner isEqual:me]) {
        std::fputs("nexus: the overlay hid with no other app to give the keyboard back to\n", stderr);
        return;
    }
    // Asked of the app that is in front already, this gives its key window the keyboard again, which ordering the panel
    // out leaves undone.
    BOOL given = NO;
    if (@available(macOS 14.0, *)) {
        [NSApp yieldActivationToApplication:owner];
        given = [owner activateFromApplication:me options:0];
    } else {
        given = [owner activateWithOptions:0];
    }
    if (!given)
        std::fputs("nexus: the keyboard could not be given back to the previous app after the overlay hid; click its "
                   "window to type\n", stderr);
}

void AppleOverlay::protect_focus(bool enabled, bool keyed) {
    if (!enabled) { yielded_ = true; return; }
    if (has_keyboard()) { yielded_ = false; return; }
    const bool yielded = yielded_ || NSApp.modalWindow != nil || window_.attachedSheet != nil;
    if (!overlay_may_restore_focus(enabled, shown_to_person(), keyed, yielded)) return;
    [window_ makeKeyAndOrderFront:nil];
    std::fprintf(stderr, "nexus: the overlay lost the keyboard and asked for it back: %s\n",
                 has_keyboard() ? "given" : "refused");
}

void AppleOverlay::transition(bool foreground_priority) {
    [priority_ setEnabled:foreground_priority];
    if (!foreground_priority) return;
    end_transition();
    // AppKit orders the window asynchronously: the activity outlasts the ordering.
    transition_ = [NSProcessInfo.processInfo
        beginActivityWithOptions:interactive_activity()
                          reason:@"Showing or hiding the nexus overlay"];
    transition_until_ = now() + kTransitionSeconds;
}

void AppleOverlay::end_transition() noexcept {
    if (transition_) [NSProcessInfo.processInfo endActivity:transition_];
    transition_ = nil;
}

OSStatus AppleOverlay::hotkey_event(EventHandlerCallRef, EventRef event, void* context) {
    EventHotKeyID id{};
    const OSStatus status = GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(id),
                                              nullptr, &id);
    if (status != noErr || id.signature != kHotkeyId.signature || id.id != kHotkeyId.id) return eventNotHandledErr;
    auto& self = *static_cast<AppleOverlay*>(context);
    @autoreleasepool {
        if (self.press_.update(GetEventKind(event) == kEventHotKeyPressed)) {
            self.press();
            post_wake();  // the overlay's first frame is asked for now, not at the hidden window's next tick
        }
    }
    return noErr;
}

OSStatus AppleOverlay::register_hotkey(const std::string& code, std::uint32_t modifiers) {
    std::uint32_t key = 0;
    if (!mac_key_of_code(code, key) || modifiers == 0) return paramErr;
    UInt32 held = 0;
    if (modifiers & interface::mod::super) held |= cmdKey;
    if (modifiers & interface::mod::shift) held |= shiftKey;
    if (modifiers & interface::mod::alt) held |= optionKey;
    if (modifiers & interface::mod::control) held |= controlKey;
    const EventTypeSpec events[] = {{kEventClassKeyboard, kEventHotKeyPressed}, {kEventClassKeyboard, kEventHotKeyReleased}};
    EventTargetRef target = GetApplicationEventTarget();
    OSStatus status = InstallEventHandler(target, &AppleOverlay::hotkey_event, 2, events, this, &hotkey_handler_);
    if (status == noErr) status = RegisterEventHotKey(key, held, kHotkeyId, target, kEventHotKeyExclusive, &hotkey_);
    if (status != noErr) unregister_hotkey();
    return status;
}

void AppleOverlay::unregister_hotkey() {
    if (hotkey_) UnregisterEventHotKey(hotkey_);
    if (hotkey_handler_) RemoveEventHandler(hotkey_handler_);
    hotkey_ = nullptr;
    hotkey_handler_ = nullptr;
    press_ = {};
}

}  // namespace nexus::core::window
