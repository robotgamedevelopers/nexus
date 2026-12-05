// The system hotkey's zoom and fade, measured on the window server (Glenn, 2026-12-04: "get it back, and lock that in.
// we don't lose that."). A panel made as the overlay's is (borderless, non-activating, AppKit's own animation off by
// prepareOverlayPanel), with a fixed picture for nexus's frame, is shown and hidden by nexus::ToggleMotion as main.cpp
// carries it out (alpha by the window's alphaValue, as prAppWindowSetOpacity sets it; scale by platform.h
// scaleOverlay), one step every few milliseconds of the real clock. Each step the window server's own record of the
// window is read (CGWindowListCopyWindowInfo: on screen, alpha, bounds, which ask no permission) with the window's own
// pixels (this process's window only), and:
//   - the hotkey's show has frames between hidden and whole, alpha and size rising and never falling, and ends exactly
//     at alpha 1 and the window's own bounds, its pixels those of the window shown without the animation;
//   - every frame on the screen has nexus's frame on it, unchanged: no stale or blank frame, no flicker (still frames);
//   - the hotkey's hide has frames between whole and gone, falling and never rising, the window off the screen at the
//     end and staying off (no afterimage, no second flash), on the screen no longer than the hide's time and a frame;
//   - a show not the hotkey's goes from hidden to whole with nothing between; launch's window is never on the screen.
// A real window server, real time: a functional test.

#include "display_guard.h"
#include "platform.h"
#include "toggle_motion.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <mach/mach_time.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

double nowSeconds() {
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    return double(mach_absolute_time()) * tb.numer / tb.denom / 1e9;
}

// Runs the app's loop for `seconds`, so AppKit and the window server take what was set.
void pump(double seconds) {
    NSDate* until = [NSDate dateWithTimeIntervalSinceNow:seconds];
    do {
        [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.001]];
    } while ([until timeIntervalSinceNow] > 0);
}

// The window server's record of one window.
struct Seen {
    bool listed = false;
    bool onScreen = false;
    double alpha = 0;
    CGRect bounds{};
};

Seen seenOf(CGWindowID wid) {
    Seen s;
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, wid);
    if (list != nullptr && CFArrayGetCount(list) > 0) {
        NSDictionary* d = (__bridge NSDictionary*)CFArrayGetValueAtIndex(list, 0);
        s.listed = true;
        s.onScreen = [d[(id)kCGWindowIsOnscreen] boolValue];
        s.alpha = [d[(id)kCGWindowAlpha] doubleValue];
        CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)d[(id)kCGWindowBounds], &s.bounds);
    }
    if (list != nullptr) CFRelease(list);
    return s;
}

// The window's own pixels, as the window server holds them (this process's own window: no permission). The function is
// looked up by name: macOS 15's headers mark it unavailable, and it still answers for a process's own windows.
using CreateImage = CGImageRef (*)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);
std::vector<std::uint8_t> pixelsOf(CGWindowID wid) {
    static const auto create = reinterpret_cast<CreateImage>(dlsym(RTLD_DEFAULT, "CGWindowListCreateImage"));
    std::vector<std::uint8_t> out;
    if (create == nullptr) return out;
    CGImageRef image = create(CGRectNull, kCGWindowListOptionIncludingWindow, wid, kCGWindowImageBoundsIgnoreFraming);
    if (image == nullptr) return out;
    // Drawn into a small bitmap of fixed format, so that two captures compare byte for byte.
    const size_t w = 64, h = 36;
    out.assign(w * h * 4, 0);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(out.data(), w, h, 8, w * 4, space, kCGImageAlphaPremultipliedLast);
    CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), image);
    CGContextRelease(ctx);
    CGColorSpaceRelease(space);
    CGImageRelease(image);
    return out;
}

// Whether a capture is nexus's frame at `alpha`: the window server hands a window's pixels back with its alpha applied
// (premultiplied), so each byte is the frame's times alpha, within rounding, and with its zoom applied, which moves the
// block's edges by a sample of the small capture. So: at least 95% of the pixels match; a blank frame, or another
// frame, misses by far more. Prints how many missed when too many did.
bool isFrameAt(const std::vector<std::uint8_t>& got, const std::vector<std::uint8_t>& frame, double alpha) {
    if (got.size() != frame.size() || got.empty()) return false;
    std::size_t missed = 0;
    for (std::size_t i = 0; i < got.size(); i += 4) {
        bool same = true;
        for (std::size_t c = 0; c < 4; ++c)
            same = same && std::abs(int(got[i + c]) - int(std::lround(frame[i + c] * alpha))) <= 4;
        missed += !same;
    }
    const std::size_t pixels = got.size() / 4;
    if (missed * 20 > pixels)
        std::fprintf(stderr, "  the capture at alpha %.3f misses nexus's frame at %zu of %zu pixels\n", alpha, missed,
            pixels);
    return missed * 20 <= pixels;
}

int failures = 0;
void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

constexpr double kStep = 0.004;     // how often the test steps the motion and reads the window server

struct Sample {
    double t = 0;
    Seen seen;
    bool sameFrame = false;     // the window's pixels are nexus's frame
};

} // namespace

int main() {
    if (const int refused = nexus_test::refuseWithoutTestDisplay("nexus_toggle_zoom_test")) return refused;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        const NSRect screen = NSScreen.mainScreen.frame;
        // The overlay's panel as Prax makes it, over the whole screen, and a fixed picture for nexus's frame: a dark
        // ground at the overlay's opacity with a light block, so a scaled or faded frame differs from it.
        auto* panel = [[NSPanel alloc] initWithContentRect:screen
            styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel backing:NSBackingStoreBuffered
            defer:NO];
        panel.releasedWhenClosed = NO;
        panel.opaque = NO;
        panel.hasShadow = NO;
        panel.backgroundColor = NSColor.clearColor;
        panel.level = NSStatusWindowLevel;
        NSView* content = panel.contentView;
        content.wantsLayer = YES;
        content.layer.backgroundColor = [NSColor colorWithSRGBRed:0.05 green:0.06 blue:0.07 alpha:0.9].CGColor;
        CALayer* block = [CALayer layer];
        block.frame = CGRectMake(screen.size.width * 0.25, screen.size.height * 0.25, screen.size.width * 0.5,
            screen.size.height * 0.5);
        block.backgroundColor = [NSColor colorWithSRGBRed:0.9 green:0.8 blue:0.2 alpha:1].CGColor;
        [content.layer addSublayer:block];
        const PrSurface surface{.kind = PrSurfaceKind_NsView, .handle = (__bridge void*)content};
        nexus::prepareOverlayPanel(surface);
        CHECK(panel.animationBehavior == NSWindowAnimationBehaviorNone);

        // Launch: the window exists and is never on the screen until a show.
        const CGWindowID wid = CGWindowID(panel.windowNumber);
        for (int i = 0; i < 25; ++i) {
            pump(kStep);
            CHECK(!seenOf(wid).onScreen);
        }

        // The frame shown without any animation: what the show must end at, byte for byte.
        panel.alphaValue = 1;
        [panel orderFrontRegardless];
        pump(0.15);
        const Seen whole = seenOf(wid);
        const auto frame = pixelsOf(wid);
        CHECK(whole.onScreen && whole.alpha == 1.0);
        CHECK(!frame.empty());
        [panel orderOut:nil];
        pump(0.1);
        CHECK(!seenOf(wid).onScreen);

        const nexus::ToggleTiming timing{};     // the shipped ui_style: 0.12 s, 0.12 s, 0.98
        nexus::ToggleMotion motion;

        // The hotkey's show, as carryOut, trace and beginFrame carry it out.
        auto apply = [&](nexus::ToggleLook look) {
            panel.alphaValue = look.alpha;
            CHECK(nexus::scaleOverlay(surface, look.scale));
        };
        std::vector<Sample> in;
        const double pressed = nowSeconds();
        CHECK(motion.show(true, false, pressed, timing) == nexus::ToggleShow::Veil);
        panel.alphaValue = 0;
        [panel orderFrontRegardless];
        pump(kStep);
        CHECK(seenOf(wid).alpha == 0);   // veiled: nothing of the window seen before nexus's frame is on it
        apply(motion.revealed(nowSeconds()));
        for (int i = 0; i < 400; ++i) {
            pump(kStep);
            const double t = nowSeconds() - pressed;
            const Seen seen = seenOf(wid);
            in.push_back({t, seen, isFrameAt(pixelsOf(wid), frame, seen.alpha)});
            if (!motion.moving()) break;
            apply(motion.frame(nowSeconds()).look);
        }
        CHECK(!motion.moving());
        int partial = 0, narrower = 0;
        for (std::size_t i = 0; i < in.size(); ++i) {
            const Seen& s = in[i].seen;
            CHECK(s.onScreen);
            CHECK(in[i].sameFrame);     // nexus's own frame on every step: never stale, never blank, no flicker
            if (s.alpha > 0 && s.alpha < 1) {
                ++partial;
                narrower += s.bounds.size.width < whole.bounds.size.width;
                CHECK(s.bounds.size.width <= whole.bounds.size.width);
                CHECK(s.bounds.size.width >= std::floor(whole.bounds.size.width * timing.scaleFrom) - 2);
            }
            if (i > 0) {
                CHECK(s.alpha >= in[i - 1].seen.alpha);
                CHECK(s.bounds.size.width >= in[i - 1].seen.bounds.size.width);
            }
        }
        CHECK(partial >= 3);    // frames between hidden and whole: the show is animated
        CHECK(narrower >= 3);   // and zoomed: smaller than whole on the window server
        CHECK(in.back().seen.alpha == 1.0);
        CHECK(CGRectEqualToRect(in.back().seen.bounds, whole.bounds));
        CHECK(pixelsOf(wid) == frame);   // the last frame is the one shown without the animation
        std::printf("show: %zu steps, %d between hidden and whole, whole at %.0f ms after the press\n", in.size(),
            partial, in.back().t * 1000);
        for (const Sample& s : in)
            std::printf("  in  %6.1f ms alpha %.3f width %.0f\n", s.t * 1000, s.seen.alpha, s.seen.bounds.size.width);

        // The hotkey's hide.
        std::vector<Sample> out;
        const double hid = nowSeconds();
        CHECK(motion.hide(true, true, hid, timing));
        double offAt = -1;
        for (int i = 0; i < 400; ++i) {
            const auto f = motion.frame(nowSeconds());
            apply(f.look);
            if (f.orderOut) {
                [panel orderOut:nil];
                nexus::scaleOverlay(surface, 1);
                offAt = nowSeconds() - hid;
            }
            pump(kStep);
            out.push_back({nowSeconds() - hid, seenOf(wid), false});
            if (f.orderOut) break;
        }
        CHECK(offAt >= timing.hideSeconds);
        CHECK(offAt < timing.hideSeconds + 0.05);
        partial = 0;
        for (std::size_t i = 0; i < out.size(); ++i) {
            const Seen& s = out[i].seen;
            if (s.onScreen && s.alpha > 0 && s.alpha < 1) ++partial;
            if (i > 0 && s.onScreen && out[i - 1].seen.onScreen) {
                CHECK(s.alpha <= out[i - 1].seen.alpha);
                CHECK(s.bounds.size.width <= out[i - 1].seen.bounds.size.width);
            }
        }
        CHECK(partial >= 3);
        CHECK(!out.back().seen.onScreen);
        // No afterimage and no second flash: off the screen from the end on.
        for (int i = 0; i < 75; ++i) {
            pump(kStep);
            CHECK(!seenOf(wid).onScreen);
        }
        std::printf("hide: %zu steps, %d between whole and gone, off the screen %.0f ms after the press\n", out.size(),
            partial, offAt * 1000);
        for (const Sample& s : out)
            std::printf("  out %6.1f ms on %d alpha %.3f width %.0f\n", s.t * 1000, s.seen.onScreen, s.seen.alpha,
                s.seen.bounds.size.width);

        // A show not the hotkey's: from hidden to whole, nothing between.
        CHECK(motion.show(false, false, nowSeconds(), timing) == nexus::ToggleShow::Veil);
        panel.alphaValue = 0;
        [panel orderFrontRegardless];
        pump(kStep);
        apply(motion.revealed(nowSeconds()));
        CHECK(!motion.moving());
        for (int i = 0; i < 25; ++i) {
            pump(kStep);
            const Seen s = seenOf(wid);
            CHECK(s.onScreen && s.alpha == 1.0 && CGRectEqualToRect(s.bounds, whole.bounds));
        }
        CHECK(!motion.hide(false, true, nowSeconds(), timing));
        [panel orderOut:nil];
        pump(kStep);
        CHECK(!seenOf(wid).onScreen);
        [panel close];
    }
    if (failures != 0) {
        std::fprintf(stderr, "window_functional_toggle_zoom: %d failures\n", failures);
        return 1;
    }
    std::puts("window_functional_toggle_zoom: the hotkey's show and hide zoom and fade on the window server, end "
              "exactly, leave no afterimage, and nothing else animates");
    return 0;
}
