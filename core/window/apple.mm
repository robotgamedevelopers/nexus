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
#endif

#include <algorithm>
#include <cstring>

namespace nexus::core::window {
namespace {

constexpr std::uint32_t kPixelBgra32 = 0x42475241u;

struct AppleBacking final : public SurfaceBacking {
    IOSurfaceRef io_surface = nullptr;
    std::uint32_t width_px = 0, height_px = 0, stride = 0;
    interface::SurfaceKind kind = interface::SurfaceKind::iosurface;
    platform::Handle handle;
    std::vector<std::uint8_t> shm_rgba;
    CGColorSpaceRef cs = nullptr;
    CGContextRef cg_ctx = nullptr;
    ~AppleBacking() override { release_resources(); }
    void release_resources() noexcept {
        if (cg_ctx) { CGContextRelease(cg_ctx); cg_ctx = nullptr; }
        if (cs) { CGColorSpaceRelease(cs); cs = nullptr; }
        if (io_surface) { CFRelease(io_surface); io_surface = nullptr; }
    }
};

#if !TARGET_OS_IPHONE
bool gui_session_available() noexcept {
    CFDictionaryRef d = CGSessionCopyCurrentDictionary();
    if (!d) return false;
    CFRelease(d);
    return true;
}
std::uint32_t map_ns_modifiers(NSEventModifierFlags flags) noexcept {
    std::uint32_t m = 0;
    if (flags & NSEventModifierFlagShift) m |= interface::mod::shift;
    if (flags & NSEventModifierFlagControl) m |= interface::mod::control;
    if (flags & NSEventModifierFlagOption) m |= interface::mod::alt;
    if (flags & NSEventModifierFlagCommand) m |= interface::mod::super;
    if (flags & NSEventModifierFlagCapsLock) m |= interface::mod::caps_lock;
    return m;
}
#endif

class AppleHost final : public BackendHost {
public: BackendKind kind() const noexcept override {
#if TARGET_OS_IPHONE
        return BackendKind::apple_uikit;
#else
        return BackendKind::apple_cocoa;
#endif
    }
    bool has_native_display() const noexcept override { return native_display_; }

    Status open(const WindowOptions& opts, WindowGeometry& in_out_geom) override {
        in_out_geom = opts.initial; has_presented_ = false;
        @autoreleasepool {
            layer_ = [CALayer layer];
            layer_.frame = CGRectMake(0.0, 0.0, static_cast<CGFloat>(opts.initial.width_px) / opts.initial.scale,
                                      static_cast<CGFloat>(opts.initial.height_px) / opts.initial.scale);
            layer_.contentsScale = static_cast<CGFloat>(opts.initial.scale);
#if !TARGET_OS_IPHONE
            if (!opts.headless && gui_session_available()) {
                NSApplication* app = [NSApplication sharedApplication];
                (void)[app setActivationPolicy:opts.overlay ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular];
                const CGFloat w = static_cast<CGFloat>(opts.initial.width_px) / opts.initial.scale;
                const CGFloat h = static_cast<CGFloat>(opts.initial.height_px) / opts.initial.scale;
                const NSWindowStyleMask mask = opts.overlay ? NSWindowStyleMaskBorderless
                    : (NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
                window_ = [[NSWindow alloc] initWithContentRect:NSMakeRect(120.0, 120.0, w, h) styleMask:mask backing:NSBackingStoreBuffered defer:NO];
                window_.releasedWhenClosed = NO;
                window_.title = opts.title.empty() ? @"nexus" : [NSString stringWithUTF8String:opts.title.c_str()];
                if (opts.overlay) {
                    window_.level = NSStatusWindowLevel;
                    window_.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
                }
                NSView* view = window_.contentView;
                view.wantsLayer = YES; view.layer = layer_;
                [window_ makeKeyAndOrderFront:nil];
                in_out_geom.scale = static_cast<float>(window_.backingScaleFactor > 0.0 ? window_.backingScaleFactor : 1.0);
                if (@available(macOS 12.0, *)) {
                    const NSEdgeInsets ins = view.safeAreaInsets;
                    in_out_geom.safe_area = {static_cast<float>(ins.top), static_cast<float>(ins.left), static_cast<float>(ins.bottom), static_cast<float>(ins.right)};
                }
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
#endif
            layer_.contents = nil; layer_ = nil; native_display_ = false; has_presented_ = false;
        }
    }

    Status upload_surface(std::unique_ptr<SurfaceBacking>& backing, const SurfaceDesc& desc,
                          const std::uint8_t* rgba_pixels, platform::Handle native_handle) override {
        std::uint32_t row_bytes = 0; std::size_t need = 0;
        if (Status vs = validate_surface_upload(desc, rgba_pixels != nullptr, row_bytes, need); !vs.ok()) return vs;
        auto* b = static_cast<AppleBacking*>(backing.get());
        if (!b) { auto c = std::make_unique<AppleBacking>(); b = c.get(); backing = std::move(c); }
        const bool use_io = desc.kind == interface::SurfaceKind::iosurface;
        const bool recreate = b->width_px != desc.width_px || b->height_px != desc.height_px || b->kind != desc.kind;
        @autoreleasepool {
            if (use_io) {
                IOSurfaceRef target = (!recreate && b->io_surface) ? b->io_surface : nullptr;
                const bool fresh = (target == nullptr);
                if (fresh) {
                    NSDictionary* props = @{(__bridge NSString*)kIOSurfaceWidth : @(desc.width_px), (__bridge NSString*)kIOSurfaceHeight : @(desc.height_px),
                        (__bridge NSString*)kIOSurfaceBytesPerElement : @4, (__bridge NSString*)kIOSurfaceBytesPerRow : @(row_bytes), (__bridge NSString*)kIOSurfacePixelFormat : @(kPixelBgra32)};
                    target = IOSurfaceCreate((__bridge CFDictionaryRef)props);
                    if (!target) return Status{Code::os, 0, "IOSurfaceCreate failed"};
                }
                const auto dst_stride = static_cast<std::uint32_t>(IOSurfaceGetBytesPerRow(target));
                if (rgba_pixels) {
                    const std::size_t min_alloc = static_cast<std::size_t>(desc.height_px - 1u) * dst_stride + row_bytes;
                    if (dst_stride < row_bytes || IOSurfaceGetAllocSize(target) < min_alloc || IOSurfaceLock(target, 0, nullptr) != KERN_SUCCESS) {
                        if (fresh) CFRelease(target);
                        return Status{Code::os, 0, "IOSurfaceLock or bounds check failed"};
                    }
                    auto* dst = static_cast<std::uint8_t*>(IOSurfaceGetBaseAddress(target));
                    if (dst) {
                        if (desc.format == PixelFormat::bgra8) copy_rows_rgba(rgba_pixels, desc.stride, dst, dst_stride, desc.width_px, desc.height_px);
                        else swizzle_rgba_bgra(rgba_pixels, desc.stride, dst, dst_stride, desc.width_px, desc.height_px);
                    }
                    IOSurfaceUnlock(target, 0, nullptr);
                }
                if (fresh) { b->release_resources(); b->io_surface = target; b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = dst_stride; b->kind = desc.kind; }
            } else {
                if (recreate || !b->cg_ctx) {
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
            layer_.contentsGravity = stretch ? kCAGravityResize : kCAGravityTopLeft;
            layer_.contents = b->io_surface ? (__bridge id)b->io_surface : (__bridge id)img;
            if (img) CGImageRelease(img);
            [CATransaction commit];
        }
        has_presented_ = true;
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
            if (@available(macOS 12.0, *)) {
                const NSEdgeInsets ins = window_.contentView.safeAreaInsets;
                in_out_geom.safe_area = {static_cast<float>(ins.top), static_cast<float>(ins.left), static_cast<float>(ins.bottom), static_cast<float>(ins.right)};
            }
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
                            std::memcpy(tev.text, utf8, tev.text_len);
                            out[out_count++] = tev;
                        }
                    }
                } else if (t == NSEventTypeLeftMouseDown || t == NSEventTypeLeftMouseUp || t == NSEventTypeMouseMoved || t == NSEventTypeLeftMouseDragged) {
                    we.kind = (t == NSEventTypeLeftMouseDown) ? interface::InputKind::pointer_down
                            : (t == NSEventTypeLeftMouseUp ? interface::InputKind::pointer_up : interface::InputKind::pointer_move);
                    const NSPoint pt = [ev locationInWindow]; we.x = static_cast<float>(pt.x); we.y = static_cast<float>(pt.y);
                    we.button = static_cast<std::uint32_t>(ev.buttonNumber); out[out_count++] = we;
                } else if (t == NSEventTypeScrollWheel) {
                    we.kind = interface::InputKind::scroll; we.dx = static_cast<float>(ev.scrollingDeltaX); we.dy = static_cast<float>(ev.scrollingDeltaY);
                    out[out_count++] = we;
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
    NSWindow* window_ = nil;
#endif
};

}  // namespace

std::unique_ptr<BackendHost> make_backend_host() { return std::make_unique<AppleHost>(); }

}  // namespace nexus::core::window
