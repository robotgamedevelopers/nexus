// nexus core, layer 8: Apple (macOS AppKit + iOS UIKit) QuartzCore / IOSurface / CGBitmapContext presenter.
#include "window/internal.h"
#include "window/clipboard_shortcut.h"

#include <TargetConditionals.h>
#if !TARGET_OS_IPHONE
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <unistd.h>
#endif
#include <array>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#import <QuartzCore/QuartzCore.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#else
#import <AppKit/AppKit.h>
#include "window/place.h"
#include <vector>
#import <Carbon/Carbon.h>

@interface NexusWindowCloseDelegate : NSObject <NSWindowDelegate>
@property(nonatomic) BOOL closeRequested;
@property(nonatomic) BOOL holdPlace;
@property(nonatomic, copy) NSString* placePath;
@end

static bool current_window_place(NSWindow* window, nexus::core::window::PlaceFrame& out);

static bool same_window_place(const nexus::core::window::PlaceFrame& a, const nexus::core::window::PlaceFrame& b) {
    return a.display == b.display && a.width == b.width && a.height == b.height && a.x == b.x && a.y == b.y;
}

@interface NexusWindowCloseDelegate ()
- (void)keepPlaceForWindow:(NSWindow*)window;
- (void)rememberQuietForWindow:(NSWindow*)window;
@end

@implementation NexusWindowCloseDelegate {
    nexus::core::window::PlaceFrame quiet_;
    bool haveQuiet_ = false;
}
- (BOOL)windowShouldClose:(NSWindow*)sender {
    self.closeRequested = YES;
    [self keepPlaceForWindow:sender];
    [sender orderOut:nil];
    return NO;
}
- (void)windowDidMove:(NSNotification*)note {
    [self keepPlaceForWindow:note.object];
}
- (void)windowDidResize:(NSNotification*)note {
    [self keepPlaceForWindow:note.object];
}
- (void)keepPlaceForWindow:(NSWindow*)window {
    if (self.holdPlace || window == nil || self.placePath.length == 0) return;
    nexus::core::window::PlaceFrame frame;
    if (!current_window_place(window, frame)) return;
    if (haveQuiet_ && same_window_place(frame, quiet_)) return;
    if (!nexus::core::window::write_window_place(self.placePath.UTF8String, frame)) return;
    quiet_ = frame;
    haveQuiet_ = true;
}
- (void)rememberQuietForWindow:(NSWindow*)window {
    nexus::core::window::PlaceFrame frame;
    if (!current_window_place(window, frame)) return;
    quiet_ = frame;
    haveQuiet_ = true;
}
@end
#import "window/apple_overlay.h"
#include "window/apple_pointer.h"
#include "window/apple_clipboard.h"
#include "window/apple_cursor.h"
#include "window/apple_wake.h"
#include "window/secure_input.h"
#import "window/apple_text_input.h"
#endif

#include <algorithm>
#include <cmath>

#if !TARGET_OS_IPHONE
@interface NexusAppDelegate : NSObject <NSApplicationDelegate>
@property(nonatomic, readonly) NSHashTable<NSWindow*>* windows;     // the ones a click on the Dock's icon brings back
@property(nonatomic) BOOL reopened;
@property(nonatomic) BOOL quitAsked;
@property(nonatomic, copy) void (^prepareToQuit)(void);
@end

@implementation NexusAppDelegate

- (instancetype)init {
    self = [super init];
    if (self) _windows = [NSHashTable weakObjectsHashTable];
    return self;
}

- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)hasVisibleWindows {
    self.reopened = YES;
    if (app.activationPolicy != NSApplicationActivationPolicyRegular || hasVisibleWindows) return YES;

    NSWindow* window = self.windows.anyObject;
    if (!window) return YES;

    if (window.isMiniaturized) [window deminiaturize:nil];
    [window makeKeyAndOrderFront:nil];
    return NO;
}

// The menu's Quit, the Dock's and another program's are the loop's to carry out, in its own order. A log-out, a restart
// and a shutdown name a reason, and an app that says no stops them: there what has to be saved is saved before the
// answer, for the app is gone once it is given.
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
    (void)app;
    NSAppleEventDescriptor* event = NSAppleEventManager.sharedAppleEventManager.currentAppleEvent;
    if (![event attributeDescriptorForKeyword:kAEQuitReason] && self.prepareToQuit) {
        self.quitAsked = YES;
        return NSTerminateCancel;
    }
    if (self.prepareToQuit) self.prepareToQuit();
    return NSTerminateNow;
}
@end

namespace {
// The app's own menu, with the one item it needs. An accessory app shows none, and has its key all the same: an overlay
// takes Command-Q first, to hide (AppleOverlay::take_quit_key).
void give_app_menu(NSApplication* app, const std::string& label) {
    if (label.empty() || app.mainMenu) return;
    NSMenu* bar = [[NSMenu alloc] init];
    NSMenuItem* place = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    NSMenu* menu = [[NSMenu alloc] init];
    [menu addItemWithTitle:[NSString stringWithUTF8String:label.c_str()] action:@selector(terminate:) keyEquivalent:@"q"];
    place.submenu = menu;
    app.mainMenu = bar;
}
}  // namespace
#endif
#include <chrono>
#include <cstdio>
#include <poll.h>

#if !TARGET_OS_IPHONE
// The display link's target: it says when the display ticked, and when what is drawn now is shown.
@interface NexusDisplayTicker : NSObject
@property(nonatomic) BOOL ticked;
@property(nonatomic) CFTimeInterval shownAt;  // the frame's time on the display, on CACurrentMediaTime's clock
- (void)tick:(CADisplayLink*)link API_AVAILABLE(macos(14.0));
@end

@implementation NexusDisplayTicker
- (void)tick:(CADisplayLink*)link {
    _shownAt = link.targetTimestamp;
    if (!_ticked) nexus::core::window::post_wake();  // one wake is enough until the loop has seen the tick
    _ticked = YES;
}
@end

@interface NexusSurfaceView : NexusCoreTextInputView <NSDraggingDestination>
- (void)queueClipboard:(const nexus::core::window::MacClipboard&)held as:(nexus::core::interface::InputKind)kind
                   atX:(float)x y:(float)y;
- (void)setPresentationStretch:(BOOL)stretch;
- (void)setCursorShape:(std::uint32_t)shape;
@end

@implementation NexusSurfaceView {
    BOOL trackingResize_;
    BOOL presentationStretch_;
    std::uint32_t cursorShape_;
}

// AppKit shows the cursor of the rectangle the pointer is in, and asks for the rectangles again when they are out of date.
- (void)resetCursorRects {
    [self addCursorRect:self.bounds cursor:nexus::core::window::mac_cursor(cursorShape_)];
}

- (void)setCursorShape:(std::uint32_t)shape {
    if (shape == cursorShape_) return;
    cursorShape_ = shape;
    [self.window invalidateCursorRectsForView:self];
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        // Moves over the window with no button held, and its leaving, for the application's hover.
        [self addTrackingArea:[[NSTrackingArea alloc]
            initWithRect:NSZeroRect
                 options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow |
                         NSTrackingInVisibleRect
                   owner:self
                userInfo:nil]];
        [self registerForDraggedTypes:@[NSPasteboardTypeFileURL, NSPasteboardTypeString, NSPasteboardTypePNG,
                                        NSPasteboardTypeTIFF]];
    }
    return self;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    return (sender.draggingSourceOperationMask & NSDragOperationCopy) != 0 ? NSDragOperationCopy : NSDragOperationNone;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    nexus::core::window::WindowEvent at{};
    (void)nexus::core::window::mac_content_point(self, sender.draggingLocation, at);
    [self queueClipboard:nexus::core::window::read_mac_pasteboard(sender.draggingPasteboard)
                      as:nexus::core::interface::InputKind::drop atX:at.x y:at.y];
    return YES;
}

// Goes in at once, in its place among the keys: text, files, and an image that is a PNG already, which nearly every
// program gives. One that must be made a PNG first is made off the window's thread, so that a large one never holds up a
// frame, and the input after it waits for it: Return straight after a paste sends the prompt with the picture in it.
- (void)queueClipboard:(const nexus::core::window::MacClipboard&)held as:(nexus::core::interface::InputKind)kind
                   atX:(float)x y:(float)y {
    if (held.png.length != 0 || held.other_image.length == 0) {
        auto event = nexus::core::window::make_clipboard_event(kind, held);
        event.x = x; event.y = y;
        if (nexus::core::window::clipboard_event_holds_anything(event)) [self queueInput:event];
        return;
    }
    const nexus::core::window::MacClipboard kept = held;
    const std::uint64_t place = [self holdPlace];
    __weak NexusSurfaceView* weak = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        auto event = std::make_shared<nexus::core::window::WindowEvent>(
            nexus::core::window::make_clipboard_event(kind, kept));
        event->x = x; event->y = y;
        dispatch_async(dispatch_get_main_queue(), ^{
            [weak fillPlace:place with:nexus::core::window::clipboard_event_holds_anything(*event) ? event.get() : nullptr];
        });
    });
}

- (void)setPresentationStretch:(BOOL)stretch {
    presentationStretch_ = stretch;
    self.layer.contentsGravity = (trackingResize_ || stretch) ? kCAGravityResize : kCAGravityTopLeft;
}

- (void)viewWillStartLiveResize {
    [super viewWillStartLiveResize];
    // AppKit tracks the mouse inside sendEvent:, suspending the presenter's normal ticks.
    // Resize the retained surface in the compositor without waiting for a fresh frame.
    trackingResize_ = YES;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [self setPresentationStretch:presentationStretch_];
    [CATransaction commit];
}

- (void)viewDidEndLiveResize {
    [super viewDidEndLiveResize];
    trackingResize_ = NO;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [self setPresentationStretch:presentationStretch_];
    [CATransaction commit];
}

@end
#endif

namespace nexus::core::window { namespace {

constexpr std::uint32_t kPixelBgra32 = 0x42475241u;
[[maybe_unused]] constexpr std::uint32_t kPixelRgbaHalf = 0x52476841u;  // 'RGhA', kCVPixelFormatType_64RGBAHalf

struct AppleBacking final : public SurfaceBacking { IOSurfaceRef io_surface = nullptr; std::string imported_from; std::uint32_t width_px = 0, height_px = 0, stride = 0;
    interface::SurfaceKind kind = interface::SurfaceKind::iosurface; platform::Handle handle; std::uint32_t color_space = 0; std::vector<std::uint8_t> shm_rgba; CGColorSpaceRef cs = nullptr;
    CGContextRef cg_ctx = nullptr; ~AppleBacking() override { release_resources(); } void release_resources() noexcept {
        if (cg_ctx) { CGContextRelease(cg_ctx); cg_ctx = nullptr; }
        if (cs) { CGColorSpaceRelease(cs); cs = nullptr; }
        if (io_surface) { CFRelease(io_surface); io_surface = nullptr; } imported_from.clear(); }
};

#if !TARGET_OS_IPHONE
struct AppleIoCap { std::uint32_t magic, slot; std::uint64_t token; char name[48]; };
struct AppleMachReq { mach_msg_header_t hdr; std::uint32_t slot, pad; std::uint64_t token; };
struct AppleMachRep { mach_msg_header_t hdr; mach_msg_body_t body; mach_msg_port_descriptor_t port; mach_msg_trailer_t tr; };
IOSurfaceRef import_mach_iosurface(const AppleIoCap& c) noexcept { mach_port_t srv = MACH_PORT_NULL, rep = MACH_PORT_NULL;
    if (bootstrap_look_up(bootstrap_port, c.name, &srv) != KERN_SUCCESS || srv == MACH_PORT_NULL) return nullptr;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &rep) != KERN_SUCCESS) { mach_port_deallocate(mach_task_self(), srv); return nullptr; }
    AppleMachReq rq{}; rq.hdr.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
    rq.hdr.msgh_size = sizeof(rq); rq.hdr.msgh_remote_port = srv; rq.hdr.msgh_local_port = rep; rq.hdr.msgh_id = 0x4E58494Fu; rq.slot = c.slot; rq.token = c.token;
    AppleMachRep rp{};
    const kern_return_t kr = mach_msg(&rq.hdr, MACH_SEND_MSG, sizeof(rq), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) == KERN_SUCCESS
        ? mach_msg(&rp.hdr, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(rp), rep, 1000, MACH_PORT_NULL) : KERN_FAILURE;
    IOSurfaceRef surf = nullptr;
    if (kr == KERN_SUCCESS && (rp.hdr.msgh_bits & MACH_MSGH_BITS_COMPLEX) && rp.body.msgh_descriptor_count == 1 && rp.port.name != MACH_PORT_NULL) {
        surf = IOSurfaceLookupFromMachPort(rp.port.name); mach_port_deallocate(mach_task_self(), rp.port.name); }
    mach_port_mod_refs(mach_task_self(), rep, MACH_PORT_RIGHT_RECEIVE, -1); mach_port_deallocate(mach_task_self(), srv); return surf; }
bool holds_format(IOSurfaceRef surface, PixelFormat format) noexcept {
    return IOSurfaceGetPixelFormat(surface) == (format == PixelFormat::rgba16f ? kPixelRgbaHalf : kPixelBgra32) &&
           IOSurfaceGetBytesPerElement(surface) == bytes_per_pixel(format);
}
// The colours a surface's numbers mean, for the window server; one that names no space keeps the display's own.
void tag_color_space(IOSurfaceRef surface, std::uint32_t space) noexcept {
    const CFStringRef name = space == interface::color_space::extended_srgb ? kCGColorSpaceExtendedSRGB
                             : space == interface::color_space::srgb        ? kCGColorSpaceSRGB
                                                                            : nullptr;
    if (name == nullptr) return;
    CGColorSpaceRef colors = CGColorSpaceCreateWithName(name);
    if (colors == nullptr) return;
    if (CFPropertyListRef list = CGColorSpaceCopyPropertyList(colors)) {
        IOSurfaceSetValue(surface, kIOSurfaceColorSpace, list);
        CFRelease(list);
    }
    CGColorSpaceRelease(colors);
}
bool gui_session_available() noexcept { CFDictionaryRef d = CGSessionCopyCurrentDictionary();
    if (!d) return false;
    CFRelease(d);
    return true; } std::uint32_t map_ns_modifiers(NSEventModifierFlags flags) noexcept { std::uint32_t m = 0;
    if (flags & NSEventModifierFlagShift) m |= interface::mod::shift;
    if (flags & NSEventModifierFlagControl) m |= interface::mod::control;
    if (flags & NSEventModifierFlagOption) m |= interface::mod::alt;
    if (flags & NSEventModifierFlagCommand) m |= interface::mod::super;
    if (flags & NSEventModifierFlagCapsLock) m |= interface::mod::caps_lock;
    return m; }

std::uint32_t backing_extent(CGFloat extent) noexcept {
    // Leave unsupported sizes to the existing window geometry validation.
    return static_cast<std::uint32_t>(
        std::clamp(std::round(extent), CGFloat{1}, static_cast<CGFloat>(kMaxSurfaceDimension + 1)));
}

// Where the screen's camera housing lies over the window's content (v1.0.80 src/platform_mac.mm displayNotch).
WindowGeometry::Notch window_notch(NSWindow* window) noexcept {
    NSView* view = window.contentView;
    NSScreen* screen = window.screen;
    if (!view || !screen) return {};
    if (@available(macOS 12.0, *)) {
        const CGFloat top = screen.safeAreaInsets.top;
        if (top <= 0) return {};
        const NSRect left = screen.auxiliaryTopLeftArea, right = screen.auxiliaryTopRightArea;
        // If the system gives no side areas, the whole band at the top is the housing's.
        const CGFloat x0 = NSIsEmptyRect(left) ? NSMinX(screen.frame) : NSMaxX(left);
        const CGFloat x1 = NSIsEmptyRect(right) ? NSMaxX(screen.frame) : NSMinX(right);
        if (x1 <= x0) return {};
        const NSRect global = NSMakeRect(x0, NSMaxY(screen.frame) - top, x1 - x0, top);
        const NSRect local = [view convertRect:[window convertRectFromScreen:global] fromView:nil];
        const NSRect clipped = NSIntersectionRect(local, view.bounds);
        if (NSIsEmptyRect(clipped)) return {};
        const CGFloat y0 = view.isFlipped ? NSMinY(clipped) - NSMinY(view.bounds) : NSMaxY(view.bounds) - NSMaxY(clipped);
        return {static_cast<float>(NSMinX(clipped) - NSMinX(view.bounds)), static_cast<float>(y0),
                static_cast<float>(NSMaxX(clipped) - NSMinX(view.bounds)), static_cast<float>(y0 + NSHeight(clipped))};
    }
    return {};
}


using nexus::core::window::PlaceChoice;
using nexus::core::window::PlaceFrame;
using nexus::core::window::PlaceScreen;
using nexus::core::window::place_window;
using nexus::core::window::read_window_place;
using nexus::core::window::write_window_place;

static std::uint32_t screen_number(NSScreen* screen) {
    id number = screen.deviceDescription[@"NSScreenNumber"];
    if (![number isKindOfClass:[NSNumber class]]) return 0;
    return static_cast<std::uint32_t>([number unsignedIntValue]);
}

static PlaceScreen place_screen(NSScreen* screen, NSWindowStyleMask style) {
    PlaceScreen out;
    out.id = screen_number(screen);
    const NSRect frame = screen.frame;
    const NSRect work = screen.visibleFrame;
    out.frame = {frame.origin.x, frame.origin.y, frame.size.width, frame.size.height};
    out.work = {work.origin.x, work.origin.y, work.size.width, work.size.height};
    const NSRect content = [NSWindow contentRectForFrameRect:work styleMask:style];
    out.max_w = content.size.width;
    out.max_h = content.size.height;
    return out;
}

static bool current_window_place(NSWindow* window, PlaceFrame& out) {
    if (window == nil) return false;
    NSScreen* screen = window.screen;
    if (screen == nil) return false;
    const NSRect content = [window contentRectForFrameRect:window.frame];
    PlaceFrame frame;
    frame.display = screen_number(screen);
    frame.x = NSMinX(content) - NSMinX(screen.frame);
    frame.y = NSMaxY(screen.frame) - NSMaxY(content);
    frame.width = static_cast<std::uint32_t>(std::llround(std::max<CGFloat>(content.size.width, 0)));
    frame.height = static_cast<std::uint32_t>(std::llround(std::max<CGFloat>(content.size.height, 0)));
    if (frame.width == 0 || frame.height == 0) return false;
    out = frame;
    return true;
}

// Puts the window where it was. A place file is left as it is: a display that is gone must still be there when it returns.
// With nothing stored, the window is centred and that place is written.
static void apply_window_place(NSWindow* window, NSString* path, CGFloat open_w, CGFloat open_h) {
    std::vector<PlaceScreen> screens;
    for (NSScreen* screen in NSScreen.screens) screens.push_back(place_screen(screen, window.styleMask));
    const bool stored = path.length != 0;
    std::optional<PlaceFrame> saved = stored ? read_window_place(path.UTF8String) : std::nullopt;
    const PlaceChoice choice = place_window(saved ? &*saved : nullptr, open_w, open_h, screens.data(), screens.size());
    if (!choice.have) {
        [window center];
        return;
    }
    [window setContentSize:NSMakeSize(choice.shown.width, choice.shown.height)];
    const NSRect content = NSMakeRect(choice.origin_x, choice.origin_y, choice.shown.width, choice.shown.height);
    [window setFrameOrigin:[window frameRectForContentRect:content].origin];
    if (!saved && stored) (void)write_window_place(path.UTF8String, choice.shown);
}

void read_window_geometry(NSWindow* window, WindowGeometry& geom) noexcept {
    NSView* view = window.contentView;
    const NSRect backing = [view convertRectToBacking:view.bounds];
    const CGFloat scale = window.backingScaleFactor;
    geom.width_px = backing_extent(backing.size.width);
    geom.height_px = backing_extent(backing.size.height);
    geom.scale = static_cast<float>(scale > 0.0 ? scale : 1.0);
    geom.focused = window.isKeyWindow != NO;
    if (NSScreen* screen = window.screen) {
        geom.headroom = static_cast<float>(screen.maximumExtendedDynamicRangeColorComponentValue);
        geom.potential_headroom = static_cast<float>(screen.maximumPotentialExtendedDynamicRangeColorComponentValue);
    }
    geom.notch = window_notch(window);
    if (@available(macOS 12.0, *)) {
        const NSEdgeInsets insets = view.safeAreaInsets;
        geom.safe_area = {static_cast<float>(insets.top), static_cast<float>(insets.left),
                          static_cast<float>(insets.bottom), static_cast<float>(insets.right)};
    }
}
#endif

class AppleHost final : public BackendHost { public: BackendKind kind() const noexcept override {
#if TARGET_OS_IPHONE
        return BackendKind::apple_uikit;
#else
        return BackendKind::apple_cocoa;
#endif
    } bool has_native_display() const noexcept override { return native_display_; }

    bool native_close_requested() const noexcept override {
#if TARGET_OS_IPHONE
        return false;
#else
        return close_delegate_.closeRequested == YES;
#endif
    }

    Status open(const WindowOptions& opts, WindowGeometry& in_out_geom) override { in_out_geom = opts.initial; has_presented_ = false;
        @autoreleasepool { layer_ = [CALayer layer]; layer_.frame = CGRectMake(0.0, 0.0, static_cast<CGFloat>(opts.initial.width_px) / opts.initial.scale,
                                      static_cast<CGFloat>(opts.initial.height_px) / opts.initial.scale); layer_.contentsScale = static_cast<CGFloat>(opts.initial.scale);
#if !TARGET_OS_IPHONE
            if (!opts.headless && gui_session_available()) { NSApplication* app = [NSApplication sharedApplication];
                (void)[app setActivationPolicy:opts.overlay ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular];
                const CGFloat w = static_cast<CGFloat>(opts.initial.width_px) / opts.initial.scale;
                const CGFloat h = static_cast<CGFloat>(opts.initial.height_px) / opts.initial.scale;
                const NSWindowStyleMask mask = opts.overlay ? NSWindowStyleMaskBorderless
                    : (NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
                rescue_chord_ = opts.interface_rescue;
                intercept_rescue_ = opts.intercept_platform_rescue;
                const NSRect content = NSMakeRect(120.0, 120.0, w, h);
                const bool hotkey_overlay = opts.overlay && opts.global_overlay_hotkey;
                window_ = hotkey_overlay ? make_overlay_panel(content)
                    : [[NSWindow alloc] initWithContentRect:content styleMask:mask backing:NSBackingStoreBuffered defer:NO];
                window_.releasedWhenClosed = NO; window_.title = opts.title.empty() ? @"nexus" : [NSString stringWithUTF8String:opts.title.c_str()]; if (opts.overlay && !hotkey_overlay) {
                    window_.level = NSStatusWindowLevel;
                    window_.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary; }
                if (!opts.overlay) {
                    close_delegate_ = [[NexusWindowCloseDelegate alloc] init];
                    close_delegate_.placePath = opts.place_path.empty() ? nil : [NSString stringWithUTF8String:opts.place_path.c_str()];
                    close_delegate_.holdPlace = YES;
                    window_.delegate = close_delegate_;
                    // v1 opens centred at window_width by window_height, and otherwise where the window last was.
                    apply_window_place(window_, close_delegate_.placePath, w, h);
                    [close_delegate_ rememberQuietForWindow:window_];
                    layer_.frame = CGRectMake(0.0, 0.0, window_.contentView.bounds.size.width, window_.contentView.bounds.size.height);
                    close_delegate_.holdPlace = NO;
                }
                NexusSurfaceView* view = [[NexusSurfaceView alloc] initWithFrame:window_.contentView.bounds];
                view.layer = layer_;
                view.wantsLayer = YES;
                view.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever;
                window_.contentView = view;
                [window_ makeFirstResponder:view];
                if ([app.delegate isKindOfClass:NexusAppDelegate.class]) {
                    app_delegate_ = (NexusAppDelegate*)app.delegate;
                } else if (!app.delegate) {
                    app_delegate_ = [[NexusAppDelegate alloc] init];
                    app.delegate = app_delegate_;
                }
                if (!opts.overlay) [app_delegate_.windows addObject:window_];
                give_app_menu(app, opts.quit_label);
                // The presenter pumps events directly instead of entering NSApplication.run.
                static bool finished_launching = false;
                if (!finished_launching) {
                    finished_launching = true;
                    if (!app.isRunning) [app finishLaunching];
                }
                if (hotkey_overlay) {
                    overlay_ = std::make_unique<AppleOverlay>(window_, opts.overlay_settings);
                    overlay_->start(opts.overlay_settings_follow);
                } else {
                    priority_ = [[NexusForegroundPriority alloc] initWithWindow:window_
                                                                        enabled:opts.overlay_settings.foreground_priority];
                    [window_ makeKeyAndOrderFront:nil];
                }
                read_window_geometry(window_, in_out_geom);
                layer_.contentsScale = static_cast<CGFloat>(in_out_geom.scale);
                native_display_ = true; }
#endif
        } return Status{}; }

    void close() override { @autoreleasepool {
#if !TARGET_OS_IPHONE
            if (app_delegate_) {
                [app_delegate_.windows removeObject:window_];
                app_delegate_.prepareToQuit = nil;
                if (app_delegate_.windows.count == 0 && NSApp.delegate == app_delegate_) {
                    NSApp.delegate = nil;
                }
                app_delegate_ = nil;
            }
            stop_display_link();
            unwatch();
            overlay_.reset();
            [priority_ stop];
            priority_ = nil;
            if (window_) {
                if (close_delegate_) window_.delegate = nil;
                [window_ close];
                window_ = nil;
            }
            close_delegate_ = nil;
            for (auto& sl : imported_) { if (sl.second) { CFRelease(sl.second); sl.second = nullptr; } sl.first.clear(); }
            buttons_ = {};
            secret_input_ = false;
            hold_secure_input();
#endif
            layer_.contents = nil; layer_ = nil; native_display_ = false; has_presented_ = false; } }

    Status upload_surface(std::unique_ptr<SurfaceBacking>& backing, const SurfaceDesc& desc, const std::uint8_t* rgba_pixels, platform::Handle native_handle) override {
        std::uint32_t row_bytes = 0; std::size_t need = 0;
        if (Status vs = validate_surface_upload(desc, rgba_pixels != nullptr, row_bytes, need,
                                                    desc.kind == interface::SurfaceKind::iosurface && !rgba_pixels); !vs.ok()) return vs;
        auto* b = static_cast<AppleBacking*>(backing.get());
        if (!b) { auto c = std::make_unique<AppleBacking>(); b = c.get(); backing = std::move(c); }
        const bool use_io = desc.kind == interface::SurfaceKind::iosurface;
        const bool recreate = b->width_px != desc.width_px || b->height_px != desc.height_px || b->kind != desc.kind;
        @autoreleasepool { if (use_io) {
#if !TARGET_OS_IPHONE
                const int ext_fd = native_handle.valid() ? static_cast<int>(native_handle.get()) : (b->handle.valid() ? static_cast<int>(b->handle.get()) : -1);
                if (!rgba_pixels && ext_fd >= 0) { AppleIoCap cap{};
                    if (::pread(ext_fd, &cap, sizeof(cap), 0) != sizeof(cap) || cap.magic != 0x4F49584Eu || cap.token == 0 || cap.name[47] != '\0')
                        return Status{Code::invalid, 0, "apple surface: invalid NXIO handle"};
                    // A token is its process's own count, and another window's process counts from the same number.
                    const std::string from = std::string(cap.name) + ":" + std::to_string(cap.token);
                    if (b->imported_from != from || !b->io_surface || recreate) { IOSurfaceRef found = nullptr;
                        for (const auto& sl : imported_) if (sl.first == from) { found = sl.second; break; }
                        if (!found) { if (!(found = import_mach_iosurface(cap))) return Status{Code::os, 0, "IOSurfaceLookupFromMachPort failed"};
                            auto& dst_sl = imported_[import_cursor_++ % imported_.size()];
                            if (dst_sl.second) CFRelease(dst_sl.second);
                            dst_sl = {from, found}; } if (IOSurfaceGetWidth(found) != desc.width_px || IOSurfaceGetHeight(found) != desc.height_px)
                            return Status{Code::invalid, 0, "apple surface: IOSurface dimension mismatch"};
                        if (!holds_format(found, desc.format)) return Status{Code::invalid, 0, "apple surface: the IOSurface is not of the format named"};
                        b->release_resources(); CFRetain(found); b->io_surface = found; b->imported_from = from;
                        b->width_px = desc.width_px; b->height_px = desc.height_px;
                        b->stride = static_cast<std::uint32_t>(IOSurfaceGetBytesPerRow(found)); b->kind = desc.kind; b->color_space = 0; }
                    // Each time, not only for a surface new to the slot: the format is the application's word.
                    if (!holds_format(b->io_surface, desc.format)) return Status{Code::invalid, 0, "apple surface: the IOSurface is not of the format named"};
                    if (b->color_space != desc.color_space) { tag_color_space(b->io_surface, desc.color_space); b->color_space = desc.color_space; }
                    b->handle = std::move(native_handle); return Status{}; }
#endif
                IOSurfaceRef target = (!recreate && b->io_surface && b->imported_from.empty()) ? b->io_surface : nullptr; const bool fresh = (target == nullptr); if (fresh) {
                    NSDictionary* props = @{(__bridge NSString*)kIOSurfaceWidth : @(desc.width_px), (__bridge NSString*)kIOSurfaceHeight : @(desc.height_px),
                        (__bridge NSString*)kIOSurfaceBytesPerElement : @4, (__bridge NSString*)kIOSurfaceBytesPerRow : @(row_bytes), (__bridge NSString*)kIOSurfacePixelFormat : @(kPixelBgra32)};
                    target = IOSurfaceCreate((__bridge CFDictionaryRef)props);
                    if (!target) return Status{Code::os, 0, "IOSurfaceCreate failed"}; }
                const auto dst_stride = static_cast<std::uint32_t>(IOSurfaceGetBytesPerRow(target));
                if (rgba_pixels) { const std::size_t min_alloc = static_cast<std::size_t>(desc.height_px - 1u) * dst_stride + row_bytes;
                    if (dst_stride < row_bytes || IOSurfaceGetAllocSize(target) < min_alloc || IOSurfaceLock(target, 0, nullptr) != KERN_SUCCESS) {
                        if (fresh) CFRelease(target);
                        return Status{Code::os, 0, "IOSurfaceLock or bounds check failed"}; } auto* dst = static_cast<std::uint8_t*>(IOSurfaceGetBaseAddress(target));
                    if (dst) { if (desc.format == PixelFormat::bgra8) copy_rows_rgba(rgba_pixels, desc.stride, dst, dst_stride, desc.width_px, desc.height_px);
                        else swizzle_rgba_bgra(rgba_pixels, desc.stride, dst, dst_stride, desc.width_px, desc.height_px); }
                    IOSurfaceUnlock(target, 0, nullptr); }
                if (fresh) { b->release_resources(); b->io_surface = target; b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = dst_stride; b->kind = desc.kind; }
            } else { if (recreate || !b->cg_ctx) {
                    std::vector<std::uint8_t> next_rgba;
                    try { next_rgba.resize(need); } catch (...) { return Status{Code::os, 0, "apple shm alloc failed"}; }
                    CGColorSpaceRef next_cs = CGColorSpaceCreateDeviceRGB();
                    const CGBitmapInfo bi = static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) | static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big);
                    CGContextRef next_ctx = next_cs ? CGBitmapContextCreate(next_rgba.data(), desc.width_px, desc.height_px, 8, row_bytes, next_cs, bi) : nullptr;
                    if (!next_ctx) { if (next_cs) CGColorSpaceRelease(next_cs); return Status{Code::os, 0, "CGBitmapContextCreate failed"}; }
                    if (rgba_pixels) {
                        if (desc.format == PixelFormat::bgra8) swizzle_rgba_bgra(rgba_pixels, desc.stride, next_rgba.data(), row_bytes, desc.width_px, desc.height_px);
                        else copy_rows_rgba(rgba_pixels, desc.stride, next_rgba.data(), row_bytes, desc.width_px, desc.height_px);
                    }
                    b->release_resources(); b->shm_rgba = std::move(next_rgba); b->cs = next_cs; b->cg_ctx = next_ctx;
                    b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = row_bytes; b->kind = desc.kind;
                } else if (rgba_pixels) {
                    if (desc.format == PixelFormat::bgra8) swizzle_rgba_bgra(rgba_pixels, desc.stride, b->shm_rgba.data(), row_bytes, desc.width_px, desc.height_px);
                    else copy_rows_rgba(rgba_pixels, desc.stride, b->shm_rgba.data(), row_bytes, desc.width_px, desc.height_px);
                }
            }
        }
        b->handle = std::move(native_handle);
        return Status{};
    }

    Status present_surface(const SurfaceBacking* backing, const SurfaceDesc& desc, const WindowGeometry& geom, bool stretch) override {
        const auto* b = static_cast<const AppleBacking*>(backing);
        if (!b || (!b->io_surface && !b->cg_ctx) || desc.width_px == 0 || desc.height_px == 0) return Status{Code::invalid, 0, "apple present: invalid backing"};
        @autoreleasepool {
            CGImageRef img = (!b->io_surface && b->cg_ctx) ? CGBitmapContextCreateImage(b->cg_ctx) : nullptr;
            if (!b->io_surface && !img) return Status{Code::os, 0, "apple present: image creation failed"};
            [CATransaction begin]; [CATransaction setDisableActions:YES];
            layer_.contentsScale = static_cast<CGFloat>(geom.scale);
#if !TARGET_OS_IPHONE
            if (@available(macOS 14.0, *)) {
                const BOOL extended = desc.color_space == interface::color_space::extended_srgb ? YES : NO;
                // Deprecated from macOS 26 for preferredDynamicRange, which 14 and 15 lack: a build that names no oldest macOS
                // (the app's own legs) would take that for an error.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                if (layer_.wantsExtendedDynamicRangeContent != extended) layer_.wantsExtendedDynamicRangeContent = extended;
#pragma clang diagnostic pop
            }
            if (window_) {
                [(NexusSurfaceView*)window_.contentView setPresentationStretch:stretch];
            } else
#endif
            {
                layer_.contentsGravity = stretch ? kCAGravityResize : kCAGravityTopLeft;
            }
            layer_.contents = b->io_surface ? (__bridge id)b->io_surface : (__bridge id)img;
            if (img) CGImageRelease(img);
            [CATransaction commit];
#if !TARGET_OS_IPHONE
            const auto& caret = desc.text_caret;
            NSRect fraction = NSZeroRect;
            if (caret.width && caret.height && caret.x < desc.width_px && caret.y < desc.height_px &&
                caret.width <= desc.width_px - caret.x && caret.height <= desc.height_px - caret.y) {
                fraction = NSMakeRect(static_cast<CGFloat>(caret.x) / desc.width_px,
                                      static_cast<CGFloat>(caret.y) / desc.height_px,
                                      static_cast<CGFloat>(caret.width) / desc.width_px,
                                      static_cast<CGFloat>(caret.height) / desc.height_px);
            }
            auto* input_view = static_cast<NexusSurfaceView*>(window_.contentView);
            [input_view setTextCaretFraction:fraction];
            [input_view setCursorShape:desc.cursor];
            secret_input_ = desc.secret_input;
            if (desc.text_epoch != text_epoch_) {
                text_epoch_ = desc.text_epoch;
                [input_view cancelComposition];
            }
            hold_secure_input();
#endif
        }
        has_presented_ = true;
        return Status{};
    }

#if !TARGET_OS_IPHONE
    void configure_overlay(const OverlaySettings& settings) override {
        @autoreleasepool { if (overlay_) overlay_->configure(settings); }
    }
    void hide_overlay(bool hand_off) override { @autoreleasepool { if (overlay_) overlay_->dismiss(hand_off); } }
    void show_overlay() override { @autoreleasepool { if (overlay_) overlay_->present(); } }
    void set_there(bool there) override {
        @autoreleasepool {
            if (overlay_) return overlay_->set_there(there);
            if (!window_) return;
            close_delegate_.closeRequested = NO;
            if (there) [window_ makeKeyAndOrderFront:nil];
            else [window_ orderOut:nil];
        }
    }
    bool take_reopened() override {
        if (!app_delegate_.reopened) return false;
        app_delegate_.reopened = NO;
        return true;
    }
    bool take_quit_asked() override {
        if (!app_delegate_.quitAsked) return false;
        app_delegate_.quitAsked = NO;
        return true;
    }
    void on_terminate(std::function<void()> prepare) override {
        app_delegate_.prepareToQuit = ^{ if (prepare) prepare(); };
    }
    bool take_overlay_notice(OverlayNotice& out) override { return overlay_ && overlay_->take_notice(out); }
    bool wants_frames() const noexcept override { return !overlay_ || overlay_->wants_frames(); }
    void tick_begins(std::uint64_t tick) noexcept override { if (overlay_) overlay_->tick_begins(tick); }
    void frame_shown(std::uint64_t answers) override {
        @autoreleasepool { if (overlay_) overlay_->frame_shown(answers); }
    }
#endif

    void clear_surface() noexcept override {
        has_presented_ = false;
        @autoreleasepool {
#if !TARGET_OS_IPHONE
            auto* input_view = static_cast<NexusSurfaceView*>(window_.contentView);
            [input_view setTextCaretFraction:NSZeroRect];
            secret_input_ = false;
            hold_secure_input();
#endif
            [CATransaction begin]; [CATransaction setDisableActions:YES]; layer_.contents = nil; [CATransaction commit]; }
    }

    Status poll_events(WindowEvent* out, std::size_t cap, std::size_t& out_count, WindowGeometry& in_out_geom) override {
        out_count = 0;
#if !TARGET_OS_IPHONE
        if (!native_display_ || !window_) return Status{};
        @autoreleasepool {
            auto* input_view = static_cast<NexusSurfaceView*>(window_.contentView);
            while (out_count < cap) {
                if (!window_.isKeyWindow) {
                    [input_view cancelComposition];
                    buttons_.held = 0;
                }
                if ([input_view popInput:out[out_count]]) {
                    ++out_count;
                    continue;
                }
                NSEvent* ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES];
                if (!ev) break;
                if (is_wake(ev)) continue;
                WindowEvent we{}; const NSEventType t = ev.type;
                if (t == NSEventTypeKeyDown || t == NSEventTypeKeyUp) {
                    if (ev.window != window_ || !window_.isKeyWindow) {
                        [NSApp sendEvent:ev];
                        continue;
                    }
                    we.kind = (t == NSEventTypeKeyDown) ? interface::InputKind::key_down : interface::InputKind::key_up;
                    we.modifiers = map_ns_modifiers(ev.modifierFlags);
                    we.key_code = static_cast<std::uint32_t>(ev.keyCode);
                    we.repeated = t == NSEventTypeKeyDown && ev.isARepeat != NO;
                    NSString* key = ev.charactersIgnoringModifiers;
                    if (key.length > 0) we.key_sym = [key characterAtIndex:0];
                    if (is_platform_rescue_chord(we, rescue_chord_, intercept_rescue_)) {
                        [input_view cancelComposition];
                        // The way out waits for nothing, a picture still being made included; and what was typed behind
                        // that picture goes with it, never on to the rescue terminal.
                        if (input_view.holding) [input_view dropInput];
                        [input_view queueInput:we];
                    } else if (overlay_ && overlay_->take_quit_key(ev)) {
                    } else if (!input_view.hasMarkedText && is_plain_paste_shortcut(we.modifiers, we.key_sym)) {
                        if (t == NSEventTypeKeyDown && !we.repeated) {
                            [input_view cancelComposition];
                            [input_view queueClipboard:read_mac_pasteboard(NSPasteboard.generalPasteboard)
                                                    as:interface::InputKind::paste atX:0.0f y:0.0f];
                        }
                    } else if (!input_view.hasMarkedText && clipboard_command(we.modifiers, we.key_sym) != ClipboardCommand::none) {
                        if (t == NSEventTypeKeyDown && !we.repeated) [input_view queueInput:we];
                    } else if (t == NSEventTypeKeyDown) {
                        if ([input_view interpretNexusEvent:ev key:we]) [NSApp sendEvent:ev];
                    } else {
                        if (!input_view.hasMarkedText) [input_view queueInput:we];
                        [NSApp sendEvent:ev];
                    }
                    continue;
                } else if (t == NSEventTypeFlagsChanged) {
                    if (ev.window == window_ && window_.isKeyWindow && translate_mac_command_key(ev.keyCode, ev.modifierFlags, we)) {
                        we.modifiers = map_ns_modifiers(ev.modifierFlags);
                        we.composing = input_view.hasMarkedText != NO;
                        [input_view queueInput:we];
                    }
                } else if (is_mac_pointer_event(t)) {
                    const bool pressed_or_released = is_mac_button_event(t);
                    const std::uint32_t button =
                        is_mac_hover_event(t) ? 0u : static_cast<std::uint32_t>(ev.buttonNumber);
                    if (ev.window == window_ &&
                        translate_mac_pointer(window_.contentView, t, ev.locationInWindow, button, buttons_, we)) {
                        if (we.kind == interface::InputKind::pointer_down) [input_view cancelComposition];
                        we.modifiers = map_ns_modifiers(ev.modifierFlags);
                        if (pressed_or_released) we.clicks = static_cast<std::uint32_t>(std::max<NSInteger>(1, ev.clickCount));
                        [input_view queueInput:we];
                    }
                } else if (t == NSEventTypeScrollWheel && ev.window == window_) {
                    if (translate_mac_scroll(window_.contentView, scroll_began_inside_, ev.locationInWindow, ev.scrollingDeltaX,
                                             ev.scrollingDeltaY, ev.hasPreciseScrollingDeltas,
                                             mac_scroll_phase(ev.phase, ev.momentumPhase), we)) {
                        we.modifiers = map_ns_modifiers(ev.modifierFlags);
                        [input_view queueInput:we];
                    }
                }
                [NSApp sendEvent:ev];
            }
            if (overlay_) overlay_->frame();
            hold_secure_input();  // the keyboard may have come or gone with these events
            read_window_geometry(window_, in_out_geom);
        }
#else
        (void)out; (void)cap; (void)in_out_geom;
#endif
        return Status{};
    }

    Status readback(const SurfaceBacking* backing, const SurfaceDesc& desc, std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba) override {
        const auto* b = static_cast<const AppleBacking*>(backing);
        if (!has_presented_ || !b || desc.width_px == 0 || desc.height_px == 0) return Status{Code::not_found, 0, "apple readback: no surface"};
        out_w = desc.width_px; out_h = desc.height_px;
        out_rgba.resize(static_cast<std::size_t>(out_w) * out_h * 4u);
        if (b->io_surface) {
            if (IOSurfaceLock(b->io_surface, kIOSurfaceLockReadOnly, nullptr) != KERN_SUCCESS) return Status{Code::os, 0, "IOSurfaceLock read failed"};
            const auto* src = static_cast<const std::uint8_t*>(IOSurfaceGetBaseAddress(b->io_surface));
            if (src && desc.format == PixelFormat::rgba16f) {
                for (std::uint32_t y = 0; y < out_h; ++y) {
                    const auto* row = reinterpret_cast<const __fp16*>(src + static_cast<std::size_t>(y) * b->stride);
                    std::uint8_t* to = out_rgba.data() + static_cast<std::size_t>(y) * out_w * 4u;
                    for (std::uint32_t i = 0; i < out_w * 4u; ++i)
                        to[i] = static_cast<std::uint8_t>(std::lround(std::clamp(static_cast<float>(row[i]), 0.0f, 1.0f) * 255.0f));
                }
            } else if (src) swizzle_rgba_bgra(src, b->stride, out_rgba.data(), out_w * 4u, out_w, out_h);
            IOSurfaceUnlock(b->io_surface, kIOSurfaceLockReadOnly, nullptr);
            return Status{};
        }
        if (b->cg_ctx) { copy_rows_rgba(b->shm_rgba.data(), b->stride, out_rgba.data(), out_w * 4u, out_w, out_h); return Status{}; }
        return Status{Code::not_found, 0, "apple readback: uninitialized"};
    }

#if !TARGET_OS_IPHONE
    void unwatch() noexcept override {
        for (CFFileDescriptorRef fd : watchers_) {
            CFFileDescriptorInvalidate(fd);
            CFRelease(fd);
        }
        watchers_.clear();
        watched_.clear();
    }

    Status wait(const std::vector<platform::native_handle>& connections, FrameWake& out) override {
        using Clock = std::chrono::steady_clock;
        out = FrameWake{};
        @autoreleasepool {
            // The display's link ticks only while the display shows the window. Hidden or covered, the window is still
            // asked for a frame now and then, so that what it does each frame goes on and a show finds it close to new;
            // with no link at all (no window, or macOS 13) a timer stands in for the display.
            const bool linked = start_display_link();
            // An overlay coming or going is stepped at the display's rate, though it is still veiled or already leaving.
            const bool moving = overlay_ && (overlay_->state().veiled() || overlay_->state().motion().moving());
            const auto interval = linked && !moving ? std::chrono::milliseconds(kHiddenTickMs) : std::chrono::milliseconds(kTimerTickMs);
            // A tick that came while the events were being read has had its wake read with them: no wait then.
            const auto left = ticker_.ticked
                ? std::chrono::duration<double>(0)
                : std::max(std::chrono::duration<double>(last_tick_ + interval - Clock::now()), std::chrono::duration<double>(0));
            if (!window_) {
                std::vector<pollfd> fds;
                for (const auto handle : connections) fds.push_back({static_cast<int>(handle), POLLIN, 0});
                (void)::poll(fds.data(), static_cast<nfds_t>(fds.size()),
                             static_cast<int>(std::ceil(left.count() * 1000.0)));
            } else {
                watch(connections);
                // Returns as soon as an event is in the queue, the person's or a wake of ours, and leaves it there for
                // poll_events. The run loop it turns calls the link and the connections' watchers.
                (void)[NSApp nextEventMatchingMask:NSEventMaskAny
                                         untilDate:[NSDate dateWithTimeIntervalSinceNow:left.count()]
                                            inMode:NSDefaultRunLoopMode
                                           dequeue:NO];
            }
            const auto now = Clock::now();
            if (ticker_.ticked) {
                ticker_.ticked = NO;
                out.display_ticked = true;
                const auto shown = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(std::max(0.0, ticker_.shownAt - CACurrentMediaTime())));
                out.present_at_ns = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(shown.time_since_epoch()).count());
            } else if (now >= last_tick_ + interval) {
                out.display_ticked = true;
            }
            if (out.display_ticked) last_tick_ = now;
        }
        return Status{};
    }
#endif

private: bool native_display_ = false, has_presented_ = false;
    CALayer* layer_ = nil;
#if !TARGET_OS_IPHONE
    // The key window, and not whether the application is active: the overlay's panel has the keyboard without that.
    void hold_secure_input() { secure_input_.want(secret_input_, window_ != nil && window_.isKeyWindow); }
    bool secret_input_ = false;  // the surface shown says so
    std::uint32_t text_epoch_ = 0;
    SecureInput secure_input_{[] { (void)EnableSecureEventInput(); }, [] { (void)DisableSecureEventInput(); }};

    static constexpr int kHiddenTickMs = 100, kTimerTickMs = 16;

    bool start_display_link() {
        if (!window_) return false;
        if (@available(macOS 14.0, *)) {
            if (!link_) {
                if (!ticker_) ticker_ = [[NexusDisplayTicker alloc] init];
                // The view's own link follows the window from display to display.
                CADisplayLink* made = [window_.contentView displayLinkWithTarget:ticker_ selector:@selector(tick:)];
                [made addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
                link_ = made;
            }
            // The fastest the window's display goes, asked for again when the window is on another.
            const NSInteger fastest = window_.screen.maximumFramesPerSecond;
            if (fastest > 0 && fastest != link_rate_) {
                link_rate_ = fastest;
                const float rate = static_cast<float>(fastest);
                static_cast<CADisplayLink*>(link_).preferredFrameRateRange = CAFrameRateRangeMake(rate, rate, rate);
            }
            return link_ != nil;
        }
        return false;
    }

    void stop_display_link() {
        if (@available(macOS 14.0, *)) [static_cast<CADisplayLink*>(link_) invalidate];
        link_ = nil;
        ticker_ = nil;
        link_rate_ = 0;
    }

    static void connection_readable(CFFileDescriptorRef, CFOptionFlags, void*) { post_wake(); }

    // Watches the connections for something to read. A watcher calls once and is then armed again here, after the loop
    // has read what there was.
    void watch(const std::vector<platform::native_handle>& connections) {
        if (connections != watched_) {
            unwatch();
            for (const auto handle : connections) {
                CFFileDescriptorRef fd = CFFileDescriptorCreate(kCFAllocatorDefault, static_cast<int>(handle), false,
                                                                &AppleHost::connection_readable, nullptr);
                if (!fd) continue;
                CFRunLoopSourceRef source = CFFileDescriptorCreateRunLoopSource(kCFAllocatorDefault, fd, 0);
                if (source) {
                    CFRunLoopAddSource(CFRunLoopGetMain(), source, kCFRunLoopCommonModes);
                    CFRelease(source);
                }
                watchers_.push_back(fd);
            }
            watched_ = connections;
        }
        for (CFFileDescriptorRef fd : watchers_) CFFileDescriptorEnableCallBacks(fd, kCFFileDescriptorReadCallBack);
    }

    std::vector<CFFileDescriptorRef> watchers_;
    std::vector<platform::native_handle> watched_;
    NexusDisplayTicker* ticker_ = nil;
    id link_ = nil;  // a CADisplayLink, from macOS 14
    NSInteger link_rate_ = 0;
    std::chrono::steady_clock::time_point last_tick_{};

    std::unique_ptr<AppleOverlay> overlay_;
    NexusForegroundPriority* priority_ = nil;
    interface::RescueChord rescue_chord_{};
    bool intercept_rescue_ = true;
    std::array<std::pair<std::string, IOSurfaceRef>, 6> imported_{}; std::size_t import_cursor_ = 0;
    MacButtons buttons_{};
    bool scroll_began_inside_ = false;
    NSWindow* window_ = nil;
    NexusAppDelegate* app_delegate_ = nil;
    NexusWindowCloseDelegate* close_delegate_ = nil;
#endif
};

}  // namespace

std::unique_ptr<BackendHost> make_backend_host() { return std::make_unique<AppleHost>(); }

}  // namespace nexus::core::window
