// nexus core, layer 8: Apple (macOS AppKit + iOS UIKit) QuartzCore / IOSurface / CGBitmapContext presenter.
#include "window/internal.h"

#include <TargetConditionals.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#import <QuartzCore/QuartzCore.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#else
#import <AppKit/AppKit.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <array>
#include <cstring>

namespace nexus::core::window {
namespace {

constexpr std::uint32_t kPixelBgra32 = 0x42475241u;

struct AppleBacking final : public SurfaceBacking {
    IOSurfaceRef io_surface = nullptr; std::uint64_t imported_token = 0;
    std::uint32_t width_px = 0, height_px = 0, stride = 0;
    interface::SurfaceKind kind = interface::SurfaceKind::iosurface; platform::Handle handle;
    std::vector<std::uint8_t> shm_rgba; CGColorSpaceRef cs = nullptr; CGContextRef cg_ctx = nullptr;
    ~AppleBacking() override { release_resources(); }
    void release_resources() noexcept {
        if (cg_ctx) { CGContextRelease(cg_ctx); cg_ctx = nullptr; }
        if (cs) { CGColorSpaceRelease(cs); cs = nullptr; }
        if (io_surface) { CFRelease(io_surface); io_surface = nullptr; }
        imported_token = 0;
    }
};

#if !TARGET_OS_IPHONE
struct AppleIoCap { std::uint32_t magic, slot; std::uint64_t token; char name[48]; };
struct AppleMachReq { mach_msg_header_t hdr; std::uint32_t slot, pad; std::uint64_t token; };
struct AppleMachRep { mach_msg_header_t hdr; mach_msg_body_t body; mach_msg_port_descriptor_t port; mach_msg_trailer_t tr; };

IOSurfaceRef import_mach_iosurface(const AppleIoCap& c) noexcept {
    mach_port_t srv = MACH_PORT_NULL, rep = MACH_PORT_NULL;
    if (bootstrap_look_up(bootstrap_port, c.name, &srv) != KERN_SUCCESS || srv == MACH_PORT_NULL) return nullptr;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &rep) != KERN_SUCCESS) { mach_port_deallocate(mach_task_self(), srv); return nullptr; }
    AppleMachReq rq{}; rq.hdr.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
    rq.hdr.msgh_size = sizeof(rq); rq.hdr.msgh_remote_port = srv; rq.hdr.msgh_local_port = rep; rq.hdr.msgh_id = 0x4E58494Fu; rq.slot = c.slot; rq.token = c.token;
    AppleMachRep rp{};
    const kern_return_t kr = mach_msg(&rq.hdr, MACH_SEND_MSG, sizeof(rq), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) == KERN_SUCCESS
        ? mach_msg(&rp.hdr, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(rp), rep, 1000, MACH_PORT_NULL) : KERN_FAILURE;
    IOSurfaceRef surf = nullptr;
    if (kr == KERN_SUCCESS && (rp.hdr.msgh_bits & MACH_MSGH_BITS_COMPLEX) && rp.body.msgh_descriptor_count == 1 && rp.port.name != MACH_PORT_NULL) {
        surf = IOSurfaceLookupFromMachPort(rp.port.name); mach_port_deallocate(mach_task_self(), rp.port.name);
    }
    mach_port_mod_refs(mach_task_self(), rep, MACH_PORT_RIGHT_RECEIVE, -1); mach_port_deallocate(mach_task_self(), srv); return surf;
}

bool gui_session_available() noexcept { CFDictionaryRef d = CGSessionCopyCurrentDictionary(); if (!d) return false; CFRelease(d); return true; }
std::uint32_t map_ns_modifiers(NSEventModifierFlags f) noexcept {
    return ((f & NSEventModifierFlagShift) ? interface::mod::shift : 0u) | ((f & NSEventModifierFlagControl) ? interface::mod::control : 0u) |
           ((f & NSEventModifierFlagOption) ? interface::mod::alt : 0u) | ((f & NSEventModifierFlagCommand) ? interface::mod::super : 0u) |
           ((f & NSEventModifierFlagCapsLock) ? interface::mod::caps_lock : 0u);
}
#endif

class AppleHost final : public BackendHost {
public:
    ~AppleHost() override { close(); }
#if TARGET_OS_IPHONE
    BackendKind kind() const noexcept override { return BackendKind::apple_uikit; }
#else
    BackendKind kind() const noexcept override { return BackendKind::apple_cocoa; }
#endif
    bool has_native_display() const noexcept override { return native_display_; }

    Status open(const WindowOptions& opts, WindowGeometry& in_out_geom) override {
        in_out_geom = opts.initial; has_presented_ = false;
        @autoreleasepool {
            layer_ = [CALayer layer];
            layer_.frame = CGRectMake(0.0, 0.0, static_cast<CGFloat>(opts.initial.width_px) / opts.initial.scale, static_cast<CGFloat>(opts.initial.height_px) / opts.initial.scale);
            layer_.contentsScale = static_cast<CGFloat>(opts.initial.scale);
#if !TARGET_OS_IPHONE
            if (!opts.headless && gui_session_available()) {
                NSApplication* app = [NSApplication sharedApplication];
                (void)[app setActivationPolicy:opts.overlay ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular];
                const CGFloat w = static_cast<CGFloat>(opts.initial.width_px) / opts.initial.scale, h = static_cast<CGFloat>(opts.initial.height_px) / opts.initial.scale;
                const NSWindowStyleMask mask = opts.overlay ? NSWindowStyleMaskBorderless : (NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
                window_ = [[NSWindow alloc] initWithContentRect:NSMakeRect(120.0, 120.0, w, h) styleMask:mask backing:NSBackingStoreBuffered defer:NO];
                window_.releasedWhenClosed = NO; window_.title = opts.title.empty() ? @"nexus" : [NSString stringWithUTF8String:opts.title.c_str()];
                if (opts.overlay) { window_.level = NSStatusWindowLevel; window_.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary; }
                NSView* view = window_.contentView; view.wantsLayer = YES; view.layer = layer_; [window_ makeKeyAndOrderFront:nil];
                in_out_geom.scale = static_cast<float>(window_.backingScaleFactor > 0.0 ? window_.backingScaleFactor : 1.0);
                if (@available(macOS 12.0, *)) { const NSEdgeInsets ins = view.safeAreaInsets; in_out_geom.safe_area = {static_cast<float>(ins.top), static_cast<float>(ins.left), static_cast<float>(ins.bottom), static_cast<float>(ins.right)}; }
                native_display_ = true;
            }
#endif
        }
        return Status{};
    }

    void close() override {
        @autoreleasepool {
#if !TARGET_OS_IPHONE
            if (window_) { [window_ close]; window_ = nil; }
            for (auto& sl : imported_) { if (sl.second) { CFRelease(sl.second); sl.second = nullptr; } sl.first = 0; }
#endif
            layer_.contents = nil; layer_ = nil; native_display_ = false; has_presented_ = false;
        }
    }

    Status upload_surface(std::unique_ptr<SurfaceBacking>& backing, const SurfaceDesc& desc, const std::uint8_t* rgba_pixels, platform::Handle native_handle) override {
        auto* b = static_cast<AppleBacking*>(backing.get());
        if (!b) { auto c = std::make_unique<AppleBacking>(); b = c.get(); backing = std::move(c); }
        const bool use_io = desc.kind == interface::SurfaceKind::iosurface;
        const bool recreate = b->width_px != desc.width_px || b->height_px != desc.height_px || b->kind != desc.kind;
        b->handle = std::move(native_handle);
        @autoreleasepool {
            if (use_io) {
#if !TARGET_OS_IPHONE
                if (!rgba_pixels && b->handle.valid()) {
                    AppleIoCap cap{};
                    if (::pread(static_cast<int>(b->handle.get()), &cap, sizeof(cap), 0) != sizeof(cap) || cap.magic != 0x4F49584Eu || cap.token == 0 || cap.name[47] != '\0')
                        return Status{Code::invalid, 0, "apple surface: invalid NXIO handle"};
                    if (b->imported_token != cap.token || !b->io_surface) {
                        IOSurfaceRef found = nullptr;
                        for (const auto& sl : imported_) if (sl.first == cap.token) { found = sl.second; break; }
                        if (!found) {
                            if (!(found = import_mach_iosurface(cap))) return Status{Code::os, 0, "IOSurfaceLookupFromMachPort failed"};
                            auto& dst_sl = imported_[import_cursor_++ % imported_.size()];
                            if (dst_sl.second) CFRelease(dst_sl.second);
                            dst_sl = {cap.token, found};
                        }
                        if (IOSurfaceGetWidth(found) != desc.width_px || IOSurfaceGetHeight(found) != desc.height_px) return Status{Code::invalid, 0, "apple surface: IOSurface dimension mismatch"};
                        b->release_resources(); CFRetain(found); b->io_surface = found; b->imported_token = cap.token;
                        b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = static_cast<std::uint32_t>(IOSurfaceGetBytesPerRow(found)); b->kind = desc.kind;
                    }
                    return Status{};
                }
#endif
                if (recreate || !b->io_surface || b->imported_token != 0) {
                    b->release_resources();
                    NSDictionary* props = @{(__bridge NSString*)kIOSurfaceWidth : @(desc.width_px), (__bridge NSString*)kIOSurfaceHeight : @(desc.height_px),
                                            (__bridge NSString*)kIOSurfaceBytesPerElement : @4, (__bridge NSString*)kIOSurfaceBytesPerRow : @(desc.width_px * 4u), (__bridge NSString*)kIOSurfacePixelFormat : @(kPixelBgra32)};
                    b->io_surface = IOSurfaceCreate((__bridge CFDictionaryRef)props);
                    if (!b->io_surface) return Status{Code::os, 0, "IOSurfaceCreate failed"};
                    b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = static_cast<std::uint32_t>(IOSurfaceGetBytesPerRow(b->io_surface)); b->kind = desc.kind;
                }
                if (rgba_pixels) {
                    if (IOSurfaceLock(b->io_surface, 0, nullptr) != KERN_SUCCESS) return Status{Code::os, 0, "IOSurfaceLock write failed"};
                    if (auto* dst = static_cast<std::uint8_t*>(IOSurfaceGetBaseAddress(b->io_surface))) {
                        if (desc.format == PixelFormat::bgra8) copy_rows_rgba(rgba_pixels, desc.stride, dst, b->stride, desc.width_px, desc.height_px);
                        else swizzle_rgba_bgra(rgba_pixels, desc.stride, dst, b->stride, desc.width_px, desc.height_px);
                    }
                    IOSurfaceUnlock(b->io_surface, 0, nullptr);
                }
            } else {
                const std::uint32_t row_bytes = desc.width_px * 4u; const std::size_t need = static_cast<std::size_t>(row_bytes) * desc.height_px;
                if (recreate || !b->cg_ctx) {
                    b->release_resources(); if (b->shm_rgba.size() != need) b->shm_rgba.resize(need); b->cs = CGColorSpaceCreateDeviceRGB();
                    const CGBitmapInfo bi = static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) | static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big);
                    b->cg_ctx = CGBitmapContextCreate(b->shm_rgba.data(), desc.width_px, desc.height_px, 8, row_bytes, b->cs, bi);
                    if (!b->cg_ctx) return Status{Code::os, 0, "CGBitmapContextCreate failed"};
                    b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = row_bytes; b->kind = desc.kind;
                }
                if (rgba_pixels) {
                    if (desc.format == PixelFormat::bgra8) swizzle_rgba_bgra(rgba_pixels, desc.stride, b->shm_rgba.data(), row_bytes, desc.width_px, desc.height_px);
                    else copy_rows_rgba(rgba_pixels, desc.stride, b->shm_rgba.data(), row_bytes, desc.width_px, desc.height_px);
                }
            }
        }
        return Status{};
    }

    Status present_surface(const SurfaceBacking* backing, const SurfaceDesc& desc, const WindowGeometry& geom, bool stretch) override {
        const auto* b = static_cast<const AppleBacking*>(backing);
        if (!b || desc.width_px == 0 || desc.height_px == 0) return Status{Code::invalid, 0, "apple present: invalid backing"};
        has_presented_ = true;
        @autoreleasepool {
            [CATransaction begin]; [CATransaction setDisableActions:YES];
            layer_.contentsScale = static_cast<CGFloat>(geom.scale); layer_.contentsGravity = stretch ? kCAGravityResize : kCAGravityTopLeft;
            if (b->io_surface) layer_.contents = (__bridge id)b->io_surface;
            else if (b->cg_ctx) { CGImageRef img = CGBitmapContextCreateImage(b->cg_ctx); layer_.contents = (__bridge id)img; if (img) CGImageRelease(img); }
            [CATransaction commit];
        }
        return Status{};
    }

    void clear_surface() noexcept override {
        has_presented_ = false;
        @autoreleasepool { [CATransaction begin]; [CATransaction setDisableActions:YES]; layer_.contents = nil; [CATransaction commit]; }
    }

    Status poll_events(WindowEvent* out, std::size_t cap, std::size_t& out_count, WindowGeometry& in_out_geom) override {
        out_count = 0;
#if !TARGET_OS_IPHONE
        if (!native_display_ || !window_) return Status{};
        @autoreleasepool {
            const NSRect r = [window_.contentView bounds];
            const float s = static_cast<float>(window_.backingScaleFactor > 0.0 ? window_.backingScaleFactor : 1.0);
            in_out_geom.width_px = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(r.size.width * s));
            in_out_geom.height_px = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(r.size.height * s));
            in_out_geom.scale = s; in_out_geom.focused = window_.isKeyWindow != NO;
            if (@available(macOS 12.0, *)) { const NSEdgeInsets ins = window_.contentView.safeAreaInsets; in_out_geom.safe_area = {static_cast<float>(ins.top), static_cast<float>(ins.left), static_cast<float>(ins.bottom), static_cast<float>(ins.right)}; }
            while (out_count < cap) {
                NSEvent* ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES];
                if (!ev) break;
                WindowEvent we{}; const NSEventType t = ev.type;
                if (t == NSEventTypeKeyDown || t == NSEventTypeKeyUp) {
                    we.kind = (t == NSEventTypeKeyDown) ? interface::InputKind::key_down : interface::InputKind::key_up;
                    we.modifiers = map_ns_modifiers(ev.modifierFlags); we.key_code = static_cast<std::uint32_t>(ev.keyCode); we.repeated = ev.isARepeat != NO;
                    if (ev.charactersIgnoringModifiers.length > 0) we.key_sym = static_cast<std::uint32_t>([ev.charactersIgnoringModifiers characterAtIndex:0]);
                    out[out_count++] = we;
                    if (t == NSEventTypeKeyDown && ev.characters.length > 0 && out_count < cap) {
                        const char* utf8 = ev.characters.UTF8String;
                        if (utf8 && utf8[0] != '\0') {
                            WindowEvent tev{}; tev.kind = interface::InputKind::text; tev.modifiers = we.modifiers;
                            tev.text_len = static_cast<std::uint8_t>(std::min<std::size_t>(std::strlen(utf8), kInputTextMaxBytes));
                            std::memcpy(tev.text, utf8, tev.text_len); out[out_count++] = tev;
                        }
                    }
                } else if (t == NSEventTypeLeftMouseDown || t == NSEventTypeLeftMouseUp || t == NSEventTypeMouseMoved || t == NSEventTypeLeftMouseDragged) {
                    we.kind = (t == NSEventTypeLeftMouseDown) ? interface::InputKind::pointer_down : (t == NSEventTypeLeftMouseUp ? interface::InputKind::pointer_up : interface::InputKind::pointer_move);
                    const NSPoint pt = [ev locationInWindow]; we.x = static_cast<float>(pt.x); we.y = static_cast<float>(pt.y); we.button = static_cast<std::uint32_t>(ev.buttonNumber); out[out_count++] = we;
                } else if (t == NSEventTypeScrollWheel) {
                    we.kind = interface::InputKind::scroll; we.dx = static_cast<float>(ev.scrollingDeltaX); we.dy = static_cast<float>(ev.scrollingDeltaY); out[out_count++] = we;
                }
                if (!is_platform_rescue_chord(we)) [NSApp sendEvent:ev];
            }
        }
#else
        (void)out; (void)cap; (void)in_out_geom;
#endif
        return Status{};
    }

    Status readback(const SurfaceBacking* backing, const SurfaceDesc& desc, std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba) override {
        const auto* b = static_cast<const AppleBacking*>(backing);
        if (!has_presented_ || !b || desc.width_px == 0 || desc.height_px == 0) return Status{Code::not_found, 0, "apple readback: no surface"};
        out_w = desc.width_px; out_h = desc.height_px; out_rgba.resize(static_cast<std::size_t>(out_w) * out_h * 4u);
        if (b->io_surface) {
            if (IOSurfaceLock(b->io_surface, kIOSurfaceLockReadOnly, nullptr) != KERN_SUCCESS) return Status{Code::os, 0, "IOSurfaceLock read failed"};
            if (const auto* src = static_cast<const std::uint8_t*>(IOSurfaceGetBaseAddress(b->io_surface))) swizzle_rgba_bgra(src, b->stride, out_rgba.data(), out_w * 4u, out_w, out_h);
            IOSurfaceUnlock(b->io_surface, kIOSurfaceLockReadOnly, nullptr); return Status{};
        }
        if (b->cg_ctx) { copy_rows_rgba(b->shm_rgba.data(), b->stride, out_rgba.data(), out_w * 4u, out_w, out_h); return Status{}; }
        return Status{Code::not_found, 0, "apple readback: uninitialized"};
    }

private:
    bool native_display_ = false, has_presented_ = false; CALayer* layer_ = nil;
#if !TARGET_OS_IPHONE
    NSWindow* window_ = nil;
    std::array<std::pair<std::uint64_t, IOSurfaceRef>, 6> imported_{}; std::size_t import_cursor_ = 0;
#endif
};

}  // namespace

std::unique_ptr<BackendHost> make_backend_host() { return std::make_unique<AppleHost>(); }

}  // namespace nexus::core::window
