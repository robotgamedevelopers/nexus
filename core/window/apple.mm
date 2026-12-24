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

@interface NexusWindowCloseDelegate : NSObject <NSWindowDelegate>
@property(nonatomic, readonly) BOOL closeRequested;
@end

@implementation NexusWindowCloseDelegate
- (BOOL)windowShouldClose:(NSWindow*)sender {
    _closeRequested = YES;
    [sender orderOut:nil];
    return NO;
}
@end
#import <Carbon/Carbon.h>
#include "window/overlay_hotkey.h"

@interface NexusHotkeyWindow : NSWindow
@end

@implementation NexusHotkeyWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end
#include "window/apple_pointer.h"
#include "window/apple_clipboard.h"
#include "window/apple_cursor.h"
#import "window/apple_text_input.h"
#endif

#include <algorithm>
#include <cmath>

#if !TARGET_OS_IPHONE
@interface NexusDockReopenDelegate : NSObject <NSApplicationDelegate>
@property(nonatomic, readonly) NSHashTable<NSWindow*>* windows;
@end

@implementation NexusDockReopenDelegate

- (instancetype)init {
    self = [super init];
    if (self) _windows = [NSHashTable weakObjectsHashTable];
    return self;
}

- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)hasVisibleWindows {
    if (app.activationPolicy != NSApplicationActivationPolicyRegular || hasVisibleWindows) return YES;

    NSWindow* window = self.windows.anyObject;
    if (!window) return YES;

    if (window.isMiniaturized) [window deminiaturize:nil];
    [window makeKeyAndOrderFront:nil];
    return NO;
}
@end
#endif
#include <cstdio>

#if !TARGET_OS_IPHONE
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

struct AppleBacking final : public SurfaceBacking { IOSurfaceRef io_surface = nullptr; std::uint64_t imported_token = 0; std::uint32_t width_px = 0, height_px = 0, stride = 0;
    interface::SurfaceKind kind = interface::SurfaceKind::iosurface; platform::Handle handle; std::vector<std::uint8_t> shm_rgba; CGColorSpaceRef cs = nullptr;
    CGContextRef cg_ctx = nullptr; ~AppleBacking() override { release_resources(); } void release_resources() noexcept {
        if (cg_ctx) { CGContextRelease(cg_ctx); cg_ctx = nullptr; }
        if (cs) { CGColorSpaceRelease(cs); cs = nullptr; }
        if (io_surface) { CFRelease(io_surface); io_surface = nullptr; } imported_token = 0; }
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

void read_window_geometry(NSWindow* window, WindowGeometry& geom) noexcept {
    NSView* view = window.contentView;
    const NSRect backing = [view convertRectToBacking:view.bounds];
    const CGFloat scale = window.backingScaleFactor;
    geom.width_px = backing_extent(backing.size.width);
    geom.height_px = backing_extent(backing.size.height);
    geom.scale = static_cast<float>(scale > 0.0 ? scale : 1.0);
    geom.focused = window.isKeyWindow != NO;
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
                overlay_hotkey_enabled_ = opts.overlay && opts.global_overlay_hotkey;
                rescue_chord_ = opts.interface_rescue;
                intercept_rescue_ = opts.intercept_platform_rescue;
                NSWindow* window = overlay_hotkey_enabled_ ? [NexusHotkeyWindow alloc] : [NSWindow alloc];
                window_ = [window initWithContentRect:NSMakeRect(120.0, 120.0, w, h) styleMask:mask backing:NSBackingStoreBuffered defer:NO];
                window_.releasedWhenClosed = NO; window_.title = opts.title.empty() ? @"nexus" : [NSString stringWithUTF8String:opts.title.c_str()]; if (opts.overlay) {
                    window_.level = NSStatusWindowLevel;
                    window_.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary; }
                if (!opts.overlay) {
                    close_delegate_ = [[NexusWindowCloseDelegate alloc] init];
                    window_.delegate = close_delegate_;
                }
                NexusSurfaceView* view = [[NexusSurfaceView alloc] initWithFrame:window_.contentView.bounds];
                view.layer = layer_;
                view.wantsLayer = YES;
                view.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever;
                window_.contentView = view;
                [window_ makeFirstResponder:view];
                if (!opts.overlay) {
                    if ([app.delegate isKindOfClass:NexusDockReopenDelegate.class]) {
                        dock_delegate_ = (NexusDockReopenDelegate*)app.delegate;
                    } else if (!app.delegate) {
                        dock_delegate_ = [[NexusDockReopenDelegate alloc] init];
                        app.delegate = dock_delegate_;
                    }
                    [dock_delegate_.windows addObject:window_];
                }
                // The presenter pumps events directly instead of entering NSApplication.run.
                static bool finished_launching = false;
                if (!finished_launching) {
                    finished_launching = true;
                    if (!app.isRunning) [app finishLaunching];
                }
                if (!overlay_hotkey_enabled_ || !register_overlay_hotkey())
                    [window_ makeKeyAndOrderFront:nil];
                read_window_geometry(window_, in_out_geom);
                layer_.contentsScale = static_cast<CGFloat>(in_out_geom.scale);
                native_display_ = true; }
#endif
        } return Status{}; }

    void close() override { @autoreleasepool {
#if !TARGET_OS_IPHONE
            if (dock_delegate_) {
                [dock_delegate_.windows removeObject:window_];
                if (dock_delegate_.windows.count == 0 && NSApp.delegate == dock_delegate_) {
                    NSApp.delegate = nil;
                }
                dock_delegate_ = nil;
            }
            unregister_overlay_hotkey();
            focus_owner_ = nil;
            overlay_hotkey_enabled_ = false;
            if (window_) {
                if (close_delegate_) window_.delegate = nil;
                [window_ close];
                window_ = nil;
            }
            close_delegate_ = nil;
            for (auto& sl : imported_) { if (sl.second) { CFRelease(sl.second); sl.second = nullptr; } sl.first = 0; }
            buttons_ = {};
#endif
            layer_.contents = nil; layer_ = nil; native_display_ = false; has_presented_ = false; } }

    Status upload_surface(std::unique_ptr<SurfaceBacking>& backing, const SurfaceDesc& desc, const std::uint8_t* rgba_pixels, platform::Handle native_handle) override {
        std::uint32_t row_bytes = 0; std::size_t need = 0;
        if (Status vs = validate_surface_upload(desc, rgba_pixels != nullptr, row_bytes, need); !vs.ok()) return vs;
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
                    if (b->imported_token != cap.token || !b->io_surface || recreate) { IOSurfaceRef found = nullptr;
                        for (const auto& sl : imported_) if (sl.first == cap.token) { found = sl.second; break; }
                        if (!found) { if (!(found = import_mach_iosurface(cap))) return Status{Code::os, 0, "IOSurfaceLookupFromMachPort failed"};
                            auto& dst_sl = imported_[import_cursor_++ % imported_.size()];
                            if (dst_sl.second) CFRelease(dst_sl.second);
                            dst_sl = {cap.token, found}; } if (IOSurfaceGetWidth(found) != desc.width_px || IOSurfaceGetHeight(found) != desc.height_px)
                            return Status{Code::invalid, 0, "apple surface: IOSurface dimension mismatch"};
                        b->release_resources(); CFRetain(found); b->io_surface = found; b->imported_token = cap.token;
                        b->width_px = desc.width_px; b->height_px = desc.height_px;
                        b->stride = static_cast<std::uint32_t>(IOSurfaceGetBytesPerRow(found)); b->kind = desc.kind; } b->handle = std::move(native_handle); return Status{}; }
#endif
                IOSurfaceRef target = (!recreate && b->io_surface && b->imported_token == 0) ? b->io_surface : nullptr; const bool fresh = (target == nullptr); if (fresh) {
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
#endif
        }
        has_presented_ = true;
#if !TARGET_OS_IPHONE
        if (std::exchange(reveal_after_present_, false)) show_overlay();
#endif
        return Status{};
    }

    void clear_surface() noexcept override {
        has_presented_ = false;
        @autoreleasepool {
#if !TARGET_OS_IPHONE
            auto* input_view = static_cast<NexusSurfaceView*>(window_.contentView);
            [input_view setTextCaretFraction:NSZeroRect];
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
                    } else if (!input_view.hasMarkedText && handle_overlay_quit(ev, t)) {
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
            if (src) swizzle_rgba_bgra(src, b->stride, out_rgba.data(), out_w * 4u, out_w, out_h);
            IOSurfaceUnlock(b->io_surface, kIOSurfaceLockReadOnly, nullptr);
            return Status{};
        }
        if (b->cg_ctx) { copy_rows_rgba(b->shm_rgba.data(), b->stride, out_rgba.data(), out_w * 4u, out_w, out_h); return Status{}; }
        return Status{Code::not_found, 0, "apple readback: uninitialized"};
    }

private: bool native_display_ = false, has_presented_ = false;
    CALayer* layer_ = nil;
#if !TARGET_OS_IPHONE
    static constexpr EventHotKeyID overlay_hotkey_id{0x4E585648u, 1}; // NXVH

    static OSStatus handle_overlay_hotkey(EventHandlerCallRef, EventRef event, void* context) {
        EventHotKeyID id{};
        const OSStatus status = GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID,
                                                   nullptr, sizeof(id), nullptr, &id);
        if (status != noErr || id.signature != overlay_hotkey_id.signature || id.id != overlay_hotkey_id.id)
            return eventNotHandledErr;
        auto& host = *static_cast<AppleHost*>(context);
        auto* view = static_cast<NexusSurfaceView*>(host.window_.contentView);
        if (host.hotkey_press_.update(GetEventKind(event) == kEventHotKeyPressed) && !view.hasMarkedText)
            host.toggle_overlay();
        return noErr;
    }

    bool register_overlay_hotkey() {
        const EventTypeSpec events[] = {
            {kEventClassKeyboard, kEventHotKeyPressed},
            {kEventClassKeyboard, kEventHotKeyReleased},
        };
        EventTargetRef target = GetApplicationEventTarget();
        OSStatus status = InstallEventHandler(target, &AppleHost::handle_overlay_hotkey,
                                              2, events, this, &hotkey_handler_);
        if (status == noErr) {
            status = RegisterEventHotKey(kVK_ANSI_Grave, cmdKey, overlay_hotkey_id, target,
                                         kEventHotKeyExclusive, &hotkey_registration_);
            if (status == noErr) return true;
        }
        unregister_overlay_hotkey();
        std::fprintf(stderr, "nexus: could not register Command-backtick (macOS error %d). "
                            "The overlay opened. Free the shortcut and relaunch Nexus to enable it.\n", status);
        return false;
    }

    void unregister_overlay_hotkey() {
        if (hotkey_registration_) UnregisterEventHotKey(hotkey_registration_);
        if (hotkey_handler_) RemoveEventHandler(hotkey_handler_);
        hotkey_registration_ = nullptr;
        hotkey_handler_ = nullptr;
        hotkey_press_ = {};
        reveal_after_present_ = false;
    }

    bool handle_overlay_quit(NSEvent* ev, NSEventType type) {
        if (!overlay_hotkey_enabled_ || ev.window != window_ ||
            (type != NSEventTypeKeyDown && type != NSEventTypeKeyUp) ||
            (map_ns_modifiers(ev.modifierFlags) & ~interface::mod::caps_lock) != interface::mod::super ||
            ![ev.charactersIgnoringModifiers.lowercaseString isEqualToString:@"q"])
            return false;
        if (type == NSEventTypeKeyDown && !ev.isARepeat) hide_overlay();
        return true;
    }

    void hide_overlay() {
        NSRunningApplication* me = NSRunningApplication.currentApplication;
        NSRunningApplication* previous = focus_owner_;
        focus_owner_ = nil;
        [window_ orderOut:nil];
        if (!previous || previous.terminated) return;
        BOOL restored = NO;
        if (@available(macOS 14.0, *)) {
            [NSApp yieldActivationToApplication:previous];
            restored = [previous activateFromApplication:me options:0];
        } else restored = [previous activateWithOptions:0];
        if (!restored)
            std::fputs("nexus: could not restore keyboard focus after hiding the overlay. "
                       "Click the previous window to resume typing.\n", stderr);
    }

    void show_overlay() {
        @autoreleasepool {
            NSRunningApplication* me = NSRunningApplication.currentApplication;
            NSRunningApplication* front = NSWorkspace.sharedWorkspace.frontmostApplication;
            if (front && ![front isEqual:me]) focus_owner_ = front;
            if (@available(macOS 14.0, *)) [NSApp activate];
            else [NSApp activateIgnoringOtherApps:YES];
            [window_ makeKeyAndOrderFront:nil];
        }
    }

    void toggle_overlay() {
        @autoreleasepool {
            if (overlay_hotkey_hides(window_.isVisible, window_.isKeyWindow && NSApp.isActive)) {
                hide_overlay();
            } else if (has_presented_) {
                show_overlay();
            } else {
                // A second press before the first surface cancels the requested reveal.
                reveal_after_present_ = !reveal_after_present_;
            }
        }
    }

    EventHotKeyRef hotkey_registration_ = nullptr;
    EventHandlerRef hotkey_handler_ = nullptr;
    OverlayHotkeyPress hotkey_press_;
    bool overlay_hotkey_enabled_ = false;
    interface::RescueChord rescue_chord_{};
    bool intercept_rescue_ = true;
    bool reveal_after_present_ = false;
    NSRunningApplication* focus_owner_ = nil;
    std::array<std::pair<std::uint64_t, IOSurfaceRef>, 6> imported_{}; std::size_t import_cursor_ = 0;
    MacButtons buttons_{};
    bool scroll_began_inside_ = false;
    NSWindow* window_ = nil;
    NexusDockReopenDelegate* dock_delegate_ = nil;
    NexusWindowCloseDelegate* close_delegate_ = nil;
#endif
};

}  // namespace

std::unique_ptr<BackendHost> make_backend_host() { return std::make_unique<AppleHost>(); }

bool write_native_clipboard_text(std::string_view text) {
#if !TARGET_OS_IPHONE
    @autoreleasepool {
        NSString* value = [[NSString alloc] initWithBytes:text.data() length:text.size()
                                                 encoding:NSUTF8StringEncoding];
        NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
        if (value.length > 0 && [item setString:value forType:NSPasteboardTypeString]) {
            NSPasteboard* board = NSPasteboard.generalPasteboard;
            [board clearContents];
            if ([board writeObjects:@[item]]) return true;
        }
        NSLog(@"nexus: clipboard write failed. Try copying the selection again.");
    }
#else
    (void)text;
#endif
    return false;
}

}  // namespace nexus::core::window
