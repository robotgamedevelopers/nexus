#include "platform.h"
#include "notice_look.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/task_policy.h>
#include <pthread/qos.h>

#import <AppKit/AppKit.h>
#import <UserNotifications/UserNotifications.h>
#import <objc/runtime.h>
#import <Carbon/Carbon.h>
#include "overlay.h"

@interface NexusForegroundActivity : NSObject
@property(nonatomic, strong) id activity;
@property(nonatomic) BOOL enabled;
@property(nonatomic) pthread_override_t qosOverride;
@property(nonatomic) task_role_t previousRole;
@property(nonatomic, strong) id quitMonitor;
// The app switcher (platform.h watchAppSwitcher): the flagsChanged monitor, the read of Tab while Command is held, and
// what to call on the switch.
@property(nonatomic, strong) id switcherMonitor;
@property(nonatomic, strong) NSTimer* switcherRead;
@property(nonatomic, copy) void (^appSwitched)(void);
- (void)readSwitcher;
- (void)startSwitcherRead;
- (void)stopSwitcherRead;
@property(nonatomic) BOOL yieldFocus;
@property(nonatomic, weak) NSWindow* overlay;
@property(nonatomic, copy) void (^hideOverlay)(void);
- (void)otherApplicationActivated:(NSNotification*)notification;
// The app to give the keyboard back to after a hide (rememberOverlayFocusOwner), and the last app other than nexus that
// was activated, for a show while nexus itself is frontmost.
@property(nonatomic, strong) NSRunningApplication* focusOwner;
@property(nonatomic, strong) NSRunningApplication* lastOtherApp;
- (void)otherAppActivated:(NSNotification*)notification;
- (void)suspendFocus:(NSNotification*)notification;
- (void)update:(NSNotification*)notification;
// A launcher opening over the overlay (platform.h watchLaunchers): what to call, and the check at a loss.
@property(nonatomic, copy) void (^launcherOpened)(void);
- (void)setLauncherList:(std::function<std::vector<std::string>()>)list;
- (void)launcherKeyed;
- (BOOL)launcherCheck;
@end

namespace {
std::function<std::vector<nexus::ScreenWindow>()>& screenWindowSource() {
    static std::function<std::vector<nexus::ScreenWindow>()> source;
    return source;
}

std::function<nexus::HeldInput()>& heldInputSource() {
    static std::function<nexus::HeldInput()> source;
    return source;
}

nexus::HeldInput heldInput() {
    if (heldInputSource()) return heldInputSource()();
    nexus::HeldInput held;
    held.command = (NSEvent.modifierFlags & NSEventModifierFlagCommand) != 0;
    held.tab = CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, kVK_Tab);
    held.mouseButton = NSEvent.pressedMouseButtons != 0;
    const NSPoint at = NSEvent.mouseLocation;
    held.mouseX = at.x;
    held.mouseY = at.y;
    return held;
}

// The windows on screen, front to back: the owner's bundle id and the layer only. CGWindowListCopyWindowInfo gives these
// with no permission; only kCGWindowName needs Screen Recording, and it is never read.
std::vector<nexus::ScreenWindow> screenWindows() {
    if (screenWindowSource()) return screenWindowSource()();
    std::vector<nexus::ScreenWindow> out;
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
        kCGNullWindowID);
    if (!list) return out;
    NSArray* windows = CFBridgingRelease(list);
    const pid_t me = NSRunningApplication.currentApplication.processIdentifier;
    for (NSDictionary* w in windows) {
        const pid_t pid = [w[(id)kCGWindowOwnerPID] intValue];
        if (pid == me) continue;
        NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        nexus::ScreenWindow each;
        each.id = [w[(id)kCGWindowNumber] unsignedIntValue];
        each.layer = [w[(id)kCGWindowLayer] intValue];
        if (app.bundleIdentifier) each.bundle = app.bundleIdentifier.UTF8String;
        out.push_back(std::move(each));
    }
    return out;
}
} // namespace

@implementation NexusForegroundActivity {
    nexus::LauncherWatch _launchers;
    std::function<std::vector<std::string>()> _launcherList;
}
- (void)setLauncherList:(std::function<std::vector<std::string>()>)list {
    _launcherList = std::move(list);
}
- (void)launcherKeyed {
    if (!self.launcherOpened || !_launcherList) return;
    _launchers.keyed(screenWindows(), _launcherList());
}
// At a loss of the keyboard: a listed launcher's new window means it opened over the overlay. The loss is a yield (no
// focus recovery takes the keyboard back from it), the launcher is where a hand-back would go, and main.cpp hides.
- (BOOL)launcherCheck {
    NSWindow* window = self.overlay;
    if (!self.launcherOpened || !_launcherList || !window) return NO;
    if (window.isKeyWindow || !window.isVisible || window.alphaValue <= 0) return NO;
    if (!_launchers.keyLost(screenWindows(), _launcherList())) return NO;
    self.yieldFocus = YES;
    self.launcherOpened();
    return YES;
}
- (void)update:(NSNotification*)notification {
    NSWindow* window = notification.object;
    if ([notification.name isEqualToString:NSWindowDidBecomeKeyNotification]) {
        self.yieldFocus = NO;
        [self startSwitcherRead];
        [self launcherKeyed];
    }
    if ([notification.name isEqualToString:NSWindowDidResignKeyNotification]) {
        // A launcher's panel (Quicksilver's Control-Space) is ordered in as it takes the keyboard: looked for now, and
        // once more a moment after, before a frame's focus protection could take the keyboard back.
        if (![self launcherCheck] && self.launcherOpened) {
            __weak NexusForegroundActivity* weakSelf = self;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.05 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
                [weakSelf launcherCheck];
            });
        }
        // Snapshot explicit switching before the next frame: Cmd-Tab can be released by then.
        const nexus::HeldInput held = heldInput();
        const bool switching = held.command && held.tab;
        const bool outsideClick = held.mouseButton && !NSPointInRect(NSMakePoint(held.mouseX, held.mouseY), window.frame);
        self.yieldFocus = self.yieldFocus || switching || outsideClick || NSApp.modalWindow || window.attachedSheet;
    }
    const bool foreground = window.isKeyWindow && window.isVisible && !window.isMiniaturized &&
        ![notification.name isEqualToString:NSWindowWillCloseNotification] &&
        ![notification.name isEqualToString:NSWindowDidResignKeyNotification];
    if (foreground && self.enabled && !self.activity) {
        task_category_policy_data_t category{};
        mach_msg_type_number_t count = TASK_CATEGORY_POLICY_COUNT;
        boolean_t defaults = FALSE;
        const auto read = task_policy_get(mach_task_self(), TASK_CATEGORY_POLICY,
            reinterpret_cast<task_policy_t>(&category), &count, &defaults);
        // XNU accepts these application roles on set, but not every role returned by get
        // (notably TASK_UNSPECIFIED for command-line launches). Preserve roles we cannot restore.
        const bool restorable = read == KERN_SUCCESS && (category.role == TASK_FOREGROUND_APPLICATION ||
            category.role == TASK_BACKGROUND_APPLICATION || category.role == TASK_DEFAULT_APPLICATION);
        self.previousRole = restorable ? category.role : TASK_UNSPECIFIED;
        if (read != KERN_SUCCESS)
            std::fprintf(stderr, "nexus: scheduling role could not be read: %s\n", mach_error_string(read));
        if (restorable) {
            category.role = TASK_FOREGROUND_APPLICATION;
            const auto status = task_policy_set(mach_task_self(), TASK_CATEGORY_POLICY,
                reinterpret_cast<task_policy_t>(&category), TASK_CATEGORY_POLICY_COUNT);
            if (status != KERN_SUCCESS)
                std::fprintf(stderr, "nexus: foreground scheduling could not be applied: %s\n", mach_error_string(status));
        }
        self.qosOverride = pthread_override_qos_class_start_np(pthread_self(), QOS_CLASS_USER_INTERACTIVE, 0);
        if (!self.qosOverride)
            std::fprintf(stderr, "nexus: user-interactive thread priority could not be applied\n");
        self.activity = [NSProcessInfo.processInfo beginActivityWithOptions:
            (NSActivityUserInteractive & ~NSActivityIdleSystemSleepDisabled) reason:@"Interactive nexus window"];
    } else if ((!foreground || !self.enabled) && self.activity) {
        [NSProcessInfo.processInfo endActivity:self.activity];
        self.activity = nil;
        if (self.qosOverride) {
            pthread_override_qos_class_end_np(self.qosOverride);
            self.qosOverride = nullptr;
        }
        if (self.previousRole != TASK_UNSPECIFIED) {
            task_category_policy_data_t category{self.previousRole};
            const auto status = task_policy_set(mach_task_self(), TASK_CATEGORY_POLICY,
                reinterpret_cast<task_policy_t>(&category), TASK_CATEGORY_POLICY_COUNT);
            if (status != KERN_SUCCESS)
                std::fprintf(stderr, "nexus: normal scheduling could not be restored: %s\n", mach_error_string(status));
        }
    }
}
- (void)otherApplicationActivated:(NSNotification*)notification {
    NSRunningApplication* other = notification.userInfo[NSWorkspaceApplicationKey];
    if (!other || other.processIdentifier == NSRunningApplication.currentApplication.processIdentifier) return;
    if (!self.overlay.isVisible || self.overlay.alphaValue <= 0) return;
    self.yieldFocus = YES;
    // The person went to this app: a hand-back after this hide goes to it, never to the app from before the show.
    self.focusOwner = other;
    if (self.hideOverlay) self.hideOverlay();
}
- (void)suspendFocus:(NSNotification*)notification {
    (void)notification;
    self.yieldFocus = YES;
}
- (void)otherAppActivated:(NSNotification*)notification {
    NSRunningApplication* app = notification.userInfo[NSWorkspaceApplicationKey];
    if (app && ![app isEqual:NSRunningApplication.currentApplication]) self.lastOtherApp = app;
}
- (void)stopSwitcherRead {
    [self.switcherRead invalidate];
    self.switcherRead = nil;
}
// While the overlay has the keyboard and Command is held: from Command's press (the flagsChanged monitor), or from the
// overlay taking the keyboard with Command already held (the hotkey is Command-backtick).
- (void)startSwitcherRead {
    if (self.switcherRead || !self.appSwitched || !self.overlay.isKeyWindow ||
        !(NSEvent.modifierFlags & NSEventModifierFlagCommand)) return;
    __weak NexusForegroundActivity* weakSelf = self;
    NSTimer* read = [NSTimer timerWithTimeInterval:0.008 repeats:YES block:^(NSTimer*) {
        [weakSelf readSwitcher];
    }];
    [NSRunLoop.mainRunLoop addTimer:read forMode:NSRunLoopCommonModes];
    self.switcherRead = read;
}
// Command-Tab is the system's: nexus gets no event for its Tab, and the switch completes on Command's release, after Tab
// is up. So while the overlay has the keyboard with Command held, Tab's key state is read, and the press itself is the
// switch: the overlay hides while the switcher is up (overlay.h appSwitcherHeld, SwitcherOs::Mac).
- (void)readSwitcher {
    NSWindow* window = self.overlay;
    const bool command = (NSEvent.modifierFlags & NSEventModifierFlagCommand) != 0;
    if (!window || !window.isKeyWindow || !window.isVisible || !command) {
        [self stopSwitcherRead];
        return;
    }
    nexus::HeldKeys held;
    held.command = command;
    held.tab = CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, kVK_Tab);
    if (!nexus::appSwitcherHeld(nexus::SwitcherOs::Mac, held)) return;
    [self stopSwitcherRead];
    // A deliberate yield: no focus recovery follows (protectOverlayFocus).
    self.yieldFocus = YES;
    if (self.appSwitched) self.appSwitched();
}
- (void)dealloc {
    if (_switcherRead) [_switcherRead invalidate];
    if (_switcherMonitor) [NSEvent removeMonitor:_switcherMonitor];
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:self];
    [NSNotificationCenter.defaultCenter removeObserver:self];
    if (_quitMonitor) [NSEvent removeMonitor:_quitMonitor];
    if (_activity) [NSProcessInfo.processInfo endActivity:_activity];
    if (_qosOverride) pthread_override_qos_class_end_np(_qosOverride);
}
@end

namespace nexus {
namespace { char priorityObserverKey; }

std::string startErrorLog(const std::string& home) {
    if (home.empty()) return {};
    // The login item supplies /dev/null. Leave a terminal, a test's pipe, a shell redirection and the log
    // inherited across /restart alone.
    struct stat current{}, discard{};
    if (fstat(STDERR_FILENO, &current) == 0) {
        if (!S_ISCHR(current.st_mode) || stat("/dev/null", &discard) != 0 || current.st_rdev != discard.st_rdev)
            return {};
    } else if (errno != EBADF) {
        return {};
    }

    const std::string path = home + "/nexus.log";
    if (!appendStderrTo(path)) {
        syslog(LOG_ERR, "nexus: cannot append to the client log (%s). Check ~/.nexus/client/nexus.log and its permissions.",
               std::strerror(errno));
        return {};
    }
    std::clearerr(stderr);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    return path;
}

bool clientLogSize(const std::string& path, std::uintmax_t* size) {
    struct stat current{}, named{};
    if (fstat(STDERR_FILENO, &current) != 0 || !S_ISREG(current.st_mode) || lstat(path.c_str(), &named) != 0 ||
        current.st_dev != named.st_dev || current.st_ino != named.st_ino) return false;
    *size = static_cast<std::uintmax_t>(current.st_size);
    return true;
}

bool appendStderrTo(const std::string& path) {
    // A replacement may be a link or a pipe. Never follow it, block on it, or send diagnostics to it.
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0) return false;
    struct stat file{};
    int error = 0;
    if (fstat(fd, &file) != 0) error = errno;
    else if (!S_ISREG(file.st_mode) || file.st_uid != getuid() || file.st_nlink != 1) error = EINVAL;
    else if ((file.st_mode & 0777) != 0600 && fchmod(fd, 0600) != 0) error = errno;
    else if (dup2(fd, STDERR_FILENO) < 0) error = errno;
    if (fd != STDERR_FILENO || error) close(fd);
    if (error) errno = error;
    return error == 0;
}

void showLaunchError(const std::string&) {}

void prioritizeOverlayTransition(bool enabled) {
    if (!enabled) return;
    NSProcessInfo* process = NSProcessInfo.processInfo;
    id token = [process beginActivityWithOptions:(NSActivityUserInteractive & ~NSActivityIdleSystemSleepDisabled)
                                         reason:@"Showing or hiding the nexus overlay"];
    // AppKit orders the window asynchronously. Keep the activity across the ordering animation,
    // including when the key window notification arrives before the compositor finishes.
    const double duration = std::max(0.35, NSAnimationContext.currentContext.duration);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(duration * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        [process endActivity:token];
    });
}

void trackForegroundPriority(const PrSurface& surface, const std::function<void()>& hide, bool enabled) {
    if (surface.kind != PrSurfaceKind_NsView) return;
    NSWindow* window = ((__bridge NSView*)surface.handle).window;
    if (!window) return;
    if (objc_getAssociatedObject(window, &priorityObserverKey)) return;
    NexusForegroundActivity* observer = [NexusForegroundActivity new];
    observer.enabled = enabled;
    if (hide) {
        auto hideOverlay = hide;
        observer.overlay = window;
        observer.hideOverlay = ^{ hideOverlay(); };
        [NSWorkspace.sharedWorkspace.notificationCenter addObserver:observer selector:@selector(otherApplicationActivated:)
            name:NSWorkspaceDidActivateApplicationNotification object:nil];
        __weak NSWindow* overlayWindow = window;
        observer.quitMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
            handler:^NSEvent*(NSEvent* event) {
                const auto modifiers = event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagShift |
                    NSEventModifierFlagControl | NSEventModifierFlagOption);
                if (overlayWindow.isKeyWindow && modifiers == NSEventModifierFlagCommand &&
                    [event.charactersIgnoringModifiers.lowercaseString isEqualToString:@"q"]) {
                    if (!event.isARepeat) hideOverlay();
                    return nil;
                }
                return event;
            }];
    }
    objc_setAssociatedObject(window, &priorityObserverKey, observer, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    for (NSNotificationName name in @[NSWindowDidBecomeKeyNotification, NSWindowDidResignKeyNotification,
                                      NSWindowDidMiniaturizeNotification, NSWindowWillCloseNotification]) {
        [NSNotificationCenter.defaultCenter addObserver:observer selector:@selector(update:) name:name object:window];
    }
    for (NSNotificationName name in @[NSWorkspaceWillSleepNotification, NSWorkspaceScreensDidSleepNotification,
                                      NSWorkspaceSessionDidResignActiveNotification]) {
        [NSWorkspace.sharedWorkspace.notificationCenter addObserver:observer selector:@selector(suspendFocus:)
            name:name object:nil];
    }
    [NSWorkspace.sharedWorkspace.notificationCenter addObserver:observer selector:@selector(otherAppActivated:)
        name:NSWorkspaceDidActivateApplicationNotification object:nil];
    NSRunningApplication* front = NSWorkspace.sharedWorkspace.frontmostApplication;
    if (front && ![front isEqual:NSRunningApplication.currentApplication]) observer.lastOtherApp = front;
    [observer update:[NSNotification notificationWithName:NSWindowDidUpdateNotification object:window]];
}

void updateForegroundPriority(const PrSurface& surface, bool enabled) {
    if (surface.kind != PrSurfaceKind_NsView) return;
    NSWindow* window = ((__bridge NSView*)surface.handle).window;
    NexusForegroundActivity* observer = objc_getAssociatedObject(window, &priorityObserverKey);
    if (!observer || observer.enabled == enabled) return;
    observer.enabled = enabled;
    [observer update:[NSNotification notificationWithName:NSWindowDidUpdateNotification object:window]];
}

void protectOverlayFocus(const PrSurface& surface, bool enabled, bool restore) {
    if (surface.kind != PrSurfaceKind_NsView || !surface.handle) return;
    NSWindow* window = ((__bridge NSView*)surface.handle).window;
    NexusForegroundActivity* observer = objc_getAssociatedObject(window, &priorityObserverKey);
    if (!observer || !window) return;
    if (!enabled) { observer.yieldFocus = YES; return; }
    if (window.isKeyWindow) { observer.yieldFocus = NO; return; }
    const bool visible = window.isVisible && !window.isMiniaturized && window.alphaValue > 0;
    const bool yielded = observer.yieldFocus || NSApp.modalWindow || window.attachedSheet;
    if (!overlayMayRestoreFocus(enabled, visible, restore, yielded)) return;
    const pid_t other = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    [window makeKeyAndOrderFront:nil];
    std::fprintf(stderr, "nexus: focus recovery time=%.3f other_pid=%d restored=%d\n",
        NSDate.date.timeIntervalSince1970, int(other), int(window.isKeyWindow));
}

namespace {
NexusForegroundActivity* overlayObserver(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_NsView || !surface.handle) return nil;
    NSWindow* window = ((__bridge NSView*)surface.handle).window;
    return window ? objc_getAssociatedObject(window, &priorityObserverKey) : nil;
}
} // namespace

void watchAppSwitcher(const PrSurface& surface, std::function<void()> switched) {
    NexusForegroundActivity* observer = overlayObserver(surface);
    if (!observer || observer.switcherMonitor) return;
    NSWindow* window = ((__bridge NSView*)surface.handle).window;
    observer.overlay = window;
    auto call = std::move(switched);
    observer.appSwitched = ^{ if (call) call(); };
    __weak NexusForegroundActivity* weakObserver = observer;
    observer.switcherMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskFlagsChanged
        handler:^NSEvent*(NSEvent* event) {
            NexusForegroundActivity* o = weakObserver;
            if (!o) return event;
            const bool command = (event.modifierFlags & NSEventModifierFlagCommand) != 0;
            if (!command || !o.overlay.isKeyWindow) [o stopSwitcherRead];
            else [o startSwitcherRead];
            return event;
        }];
}

void watchLaunchers(const PrSurface& surface, std::function<std::vector<std::string>()> listed,
                    std::function<void()> opened) {
    NexusForegroundActivity* observer = overlayObserver(surface);
    if (!observer || observer.launcherOpened) return;
    observer.overlay = ((__bridge NSView*)surface.handle).window;
    [observer setLauncherList:std::move(listed)];
    auto call = std::move(opened);
    observer.launcherOpened = ^{ if (call) call(); };
    if (observer.overlay.isKeyWindow) [observer launcherKeyed];
}

void setScreenWindowSource(std::function<std::vector<ScreenWindow>()> source) {
    screenWindowSource() = std::move(source);
}

void setHeldInputSource(std::function<HeldInput()> source) {
    heldInputSource() = std::move(source);
}

void rememberOverlayFocusOwner(const PrSurface& surface) {
    NexusForegroundActivity* observer = overlayObserver(surface);
    if (!observer) return;
    NSRunningApplication* front = NSWorkspace.sharedWorkspace.frontmostApplication;
    if (front && ![front isEqual:NSRunningApplication.currentApplication]) observer.focusOwner = front;
    else if (!observer.focusOwner) observer.focusOwner = observer.lastOtherApp;
}

void returnOverlayFocus(const PrSurface& surface, bool giveBack) {
    NexusForegroundActivity* observer = overlayObserver(surface);
    if (!observer) return;
    NSRunningApplication* owner = observer.focusOwner;
    observer.focusOwner = nil;
    if (!giveBack) return;
    NSRunningApplication* me = NSRunningApplication.currentApplication;
    if (!owner || owner.terminated) {
        owner = NSWorkspace.sharedWorkspace.frontmostApplication;
        if (!owner || [owner isEqual:me]) owner = observer.lastOtherApp;
    }
    if (!owner || owner.terminated || [owner isEqual:me]) {
        std::fprintf(stderr, "nexus: the overlay hid with no other app to give the keyboard back to\n");
        return;
    }
    // Cooperative activation (macOS 14 and later): nexus, which has the keyboard, yields it to the app, then asks
    // for that app as if from itself. Asked of the app that is already frontmost, this gives its key window the
    // keyboard again, which is what the panel's orderOut left undone.
    [NSApp yieldActivationToApplication:owner];
    if (![owner activateFromApplication:me options:0]) {
        const char* name = owner.localizedName ? owner.localizedName.UTF8String : "the previous app";
        std::fprintf(stderr, "nexus: the keyboard could not be given back to %s (pid %d) after the overlay hid; "
            "click its window to type\n", name, int(owner.processIdentifier));
    }
}

PrRect displayNotch(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_NsView || !surface.handle) return {};
    NSView* view = (__bridge NSView*)surface.handle;
    NSWindow* window = view.window;
    NSScreen* screen = window.screen;
    if (!window || !screen) return {};
    if (@available(macOS 12.0, *)) {
        const CGFloat top = screen.safeAreaInsets.top;
        if (top <= 0) return {};
        const NSRect left = screen.auxiliaryTopLeftArea, right = screen.auxiliaryTopRightArea;
        // If the OS supplies no side areas, reserve the whole obstructed top band.
        const CGFloat x0 = NSIsEmptyRect(left) ? NSMinX(screen.frame) : NSMaxX(left);
        const CGFloat x1 = NSIsEmptyRect(right) ? NSMaxX(screen.frame) : NSMinX(right);
        if (x1 <= x0) return {};
        const NSRect global = NSMakeRect(x0, NSMaxY(screen.frame) - top, x1 - x0, top);
        const NSRect local = [view convertRect:[window convertRectFromScreen:global] fromView:nil];
        const NSRect clipped = NSIntersectionRect(local, view.bounds);
        if (NSIsEmptyRect(clipped)) return {};
        const CGFloat y0 = view.isFlipped ? NSMinY(clipped) - NSMinY(view.bounds) : NSMaxY(view.bounds) - NSMaxY(clipped);
        return {float(NSMinX(clipped) - NSMinX(view.bounds)), float(y0),
                float(NSMaxX(clipped) - NSMinX(view.bounds)), float(y0 + NSHeight(clipped))};
    }
    return {};
}

void prepareOverlayPanel(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_NsView || surface.handle == nullptr) return;
    NSWindow* window = ((__bridge NSView*)surface.handle).window;
    if (window == nil) return;
    window.animationBehavior = NSWindowAnimationBehaviorNone;
    window.restorable = NO;
}

namespace {

// The window server's transform of a window (SkyLight, which AppKit's own order-in and order-out zoom sets): from the
// screen's points to the window's. Looked up once, by name: CGSSetWindowTransform has been in CoreGraphics since
// Mac OS X 10.4 and is not in its headers.
using CgsConnection = int;
using CgsMainConnection = CgsConnection (*)();
using CgsSetTransform = int (*)(CgsConnection, int, CGAffineTransform);
struct WindowTransform {
    CgsMainConnection main = nullptr;
    CgsSetTransform set = nullptr;
};

const WindowTransform& windowTransform() {
    static const WindowTransform t = [] {
        WindowTransform found;
        found.main = reinterpret_cast<CgsMainConnection>(dlsym(RTLD_DEFAULT, "CGSMainConnectionID"));
        found.set = reinterpret_cast<CgsSetTransform>(dlsym(RTLD_DEFAULT, "CGSSetWindowTransform"));
        if (found.main == nullptr || found.set == nullptr)
            std::fprintf(stderr, "nexus: the window server's window transform (CGSSetWindowTransform) is not in this "
                "macOS, so the overlay's toggle fades without its zoom\n");
        return found;
    }();
    return t;
}

} // namespace

bool scaleOverlay(const PrSurface& surface, double scale) {
    if (surface.kind != PrSurfaceKind_NsView || surface.handle == nullptr) return false;
    NSWindow* window = ((__bridge NSView*)surface.handle).window;
    if (window == nil || window.windowNumber <= 0) return false;
    const WindowTransform& t = windowTransform();
    if (t.set == nullptr || !(scale > 0)) return false;
    // A screen point p shows the window's point (p - origin - centre) / scale + centre, in the window server's top-left
    // coordinates: at scale 1 that is p - origin, the window as it is.
    const NSRect frame = window.frame;
    const CGFloat top = NSMaxY(NSScreen.screens.firstObject.frame);
    const double x = frame.origin.x, y = top - NSMaxY(frame);
    const double w = frame.size.width, h = frame.size.height;
    const double k = 1 / scale;
    const CGAffineTransform m = CGAffineTransformMake(k, 0, 0, k, w / 2 - (x + w / 2) * k, h / 2 - (y + h / 2) * k);
    return t.set(t.main(), int(window.windowNumber), m) == 0;
}

bool coverScreen(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_NsView) {
        return false;
    }
    NSWindow* window = ((__bridge NSView*)surface.handle).window;
    if (window == nil)
        return false;
    NSScreen* screen = NSScreen.mainScreen;
    for (NSScreen* each in NSScreen.screens) {
        if (NSMouseInRect(NSEvent.mouseLocation, each.frame, NO)) {
            screen = each;
            break;
        }
    }
    if (screen == nil)
        return false;
    // AppKit does not hold a borderless window to the work area, so the frame stays the screen's whole frame.
    [window setFrame:screen.frame display:NO];
    return true;
}

} // namespace nexus

// ---- System notifications (platform.h) ----

namespace {
std::mutex gNotifyMutex;
std::vector<std::uint64_t> gNotifyClicks;
std::function<void()> gNotifyWake;
bool gNotifyAsked = false;
std::atomic<bool> gNotifyWhenActive{true};     // the latest post's ui_flags.notification_when_active
}

@interface NexusNotificationDelegate : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation NexusNotificationDelegate
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
    didReceiveNotificationResponse:(UNNotificationResponse*)response
             withCompletionHandler:(void (^)(void))completionHandler {
    (void)center;
    NSNumber* session = response.notification.request.content.userInfo[@"session"];
    std::function<void()> wake;
    {
        std::lock_guard<std::mutex> hold(gNotifyMutex);
        if ([session isKindOfClass:[NSNumber class]]) gNotifyClicks.push_back(session.unsignedLongLongValue);
        wake = gNotifyWake;
    }
    if (wake) wake();
    completionHandler();
}

// Shown even while nexus is the active app: its window may be hidden, or on another tab (ui_flags
// notification_when_active, on by default; off, the centre keeps it in its list without a banner or a sound).
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
       willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler {
    (void)center;
    (void)notification;
    // Asked only while nexus is the active app; the sound itself is the content's (notification_sound).
    completionHandler(nexus::noticeLook(true, gNotifyWhenActive.load(), true).banner ? (UNNotificationPresentationOptionBanner |
                          UNNotificationPresentationOptionList | UNNotificationPresentationOptionSound)
                      : UNNotificationPresentationOptionList);
}
@end

namespace nexus {

namespace {
NexusNotificationDelegate* gNotifyDelegate = nil;

UNUserNotificationCenter* notificationCenter() {
    // The centre refuses a process with no bundle (it throws): a test binary has none.
    if (NSBundle.mainBundle.bundleIdentifier == nil) return nil;
    return UNUserNotificationCenter.currentNotificationCenter;
}

NSString* identifierOf(std::uint64_t session) {
    return [NSString stringWithFormat:@"nexus-session-%llu", static_cast<unsigned long long>(session)];
}
}

void notificationsStart(std::function<void()> wake) {
    {
        std::lock_guard<std::mutex> hold(gNotifyMutex);
        gNotifyWake = std::move(wake);
    }
    UNUserNotificationCenter* center = notificationCenter();
    if (center == nil) return;
    gNotifyDelegate = [NexusNotificationDelegate new];
    center.delegate = gNotifyDelegate;
}

void postNotification(std::uint64_t session, const std::string& title, const std::string& body, bool sound,
                      bool whenActive, bool) {
    UNUserNotificationCenter* center = notificationCenter();
    if (center == nil) return;
    gNotifyWhenActive.store(whenActive);
    if (!gNotifyAsked) {
        gNotifyAsked = true;
        [center requestAuthorizationWithOptions:(UNAuthorizationOptionAlert | UNAuthorizationOptionSound)
                              completionHandler:^(BOOL granted, NSError* error) {
            if (!granted)
                std::fprintf(stderr, "nexus: notifications are off for nexus (%s); turn them on in System Settings, "
                    "Notifications, nexus, or set ui_flags.notifications to false\n",
                    error ? error.localizedDescription.UTF8String : "not allowed");
        }];
    }
    UNMutableNotificationContent* content = [UNMutableNotificationContent new];
    NSString* titleText = [NSString stringWithUTF8String:title.c_str()];
    NSString* bodyText = [NSString stringWithUTF8String:body.c_str()];
    content.title = titleText != nil ? titleText : @"nexus";
    content.body = bodyText != nil ? bodyText : @"";
    content.sound = sound ? UNNotificationSound.defaultSound : nil;
    content.threadIdentifier = identifierOf(session);
    content.userInfo = @{@"session": @(session)};
    UNNotificationRequest* request = [UNNotificationRequest requestWithIdentifier:identifierOf(session) content:content
                                                                          trigger:nil];
    [center addNotificationRequest:request withCompletionHandler:^(NSError* error) {
        if (error) std::fprintf(stderr, "nexus: a notification was not shown: %s\n", error.localizedDescription.UTF8String);
    }];
}

void withdrawNotification(std::uint64_t session) {
    UNUserNotificationCenter* center = notificationCenter();
    if (center == nil) return;
    [center removeDeliveredNotificationsWithIdentifiers:@[identifierOf(session)]];
    [center removePendingNotificationRequestsWithIdentifiers:@[identifierOf(session)]];
}

std::vector<std::uint64_t> takeNotificationClicks() {
    std::lock_guard<std::mutex> hold(gNotifyMutex);
    return std::exchange(gNotifyClicks, {});
}

} // namespace nexus
