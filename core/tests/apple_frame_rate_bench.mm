// How evenly and how fast the display's ticks drive frames (core/window/apple.mm wait, frame_pacer.h): a real window on
// this Mac's screen for a few seconds, each tick answered with a surface at once, as a quick application would. Needs a
// person's desktop session and a Mac nobody is at: it opens a window. Run by hand:
//
//   NEXUS_TEST_DISPLAY=1 core_apple_frame_rate_bench [seconds]
//
// It fails when the frames come more than a tenth slower than the display goes. Its last half second says that a secret is
// typed: the system's secure keyboard entry must be held then, if the window has the keyboard, and not after.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

#include "display_guard.h"
#include "window/frame_pacer.h"
#include "window/window.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

int main(int argc, char** argv) {
    using namespace nexus::core;
    using Clock = std::chrono::steady_clock;
    if (!display_guard::allowed("core_apple_frame_rate_bench")) return 2;
    const double seconds = argc > 1 ? std::max(1.0, std::atof(argv[1])) : 5.0;
    @autoreleasepool {
        const bool secure_before = IsSecureEventInputEnabled();
        bool secure_during = false, focused = false;
        interface::FrameTick told;
        window::Presenter presenter;
        window::WindowOptions options;
        options.headless = false;
        options.initial = {2000, 1560, 2.0f, {}, true};
        options.title = "nexus frame rate";
        if (!presenter.open(options).ok() || !presenter.activate_initial(1).ok()) return 1;
        if (!presenter.has_native_display()) {
            std::printf("apple_frame_rate_bench: no desktop session here: nothing to measure\n");
            return 0;
        }
        window::FramePacer pacer(5'000'000'000ull);
        std::vector<double> gaps, ahead;
        std::vector<std::uint8_t> pixels;
        auto last = Clock::time_point{};
        const auto end = Clock::now() + std::chrono::duration<double>(seconds + 1.0);
        const auto settled = Clock::now() + std::chrono::seconds(1);   // the window coming up is not measured
        const auto secret_from = end - std::chrono::milliseconds(500);
        while (Clock::now() < end) {
            @autoreleasepool {
                window::FrameWake wake;
                if (!presenter.wait({}, wake).ok()) return 1;
                if (wake.display_ticked) pacer.display_ticked(wake.present_at_ns);
                interface::FrameTick tick;
                if (!presenter.tick_frame(tick).ok()) return 1;
                const auto now = Clock::now();
                const auto now_ns = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
                std::uint64_t present = 0;
                if (!pacer.take(tick.frame_number, now_ns, present)) continue;
                if (now > settled) {
                    if (last != Clock::time_point{}) gaps.push_back(std::chrono::duration<double, std::milli>(now - last).count());
                    if (present > now_ns) ahead.push_back(double(present - now_ns) / 1e6);
                    last = now;
                }
                // Two greys in turn, so every frame is a new one to the display.
                pixels.assign(64u * 64u * 4u, tick.frame_number % 2 == 0 ? 0x30 : 0x38);
                window::SurfaceDesc desc;
                desc.frame_number = tick.frame_number;
                desc.width_px = desc.height_px = 64;
                desc.stride = 64 * 4;
                desc.kind = interface::SurfaceKind::iosurface;
                desc.secret_input = now > secret_from;
                if (!presenter.submit_surface(1, desc, pixels.data()).ok() || !presenter.tick_frame(tick).ok()) return 1;
                told = tick;
                focused = presenter.geometry().focused;
                secure_during = desc.secret_input && IsSecureEventInputEnabled();
                (void)pacer.answered(pacer.in_flight(), window::FramePacer::Answer::surface);
            }
        }
        const double hz = double(NSScreen.mainScreen.maximumFramesPerSecond);
        presenter.close();
        const bool secure_after = IsSecureEventInputEnabled();
        std::printf("SECURE ENTRY before %d during %d after %d, the window had the keyboard %d; reduced motion %d, saving power %d, "
                    "overlay scroll bars %d\n",
                    secure_before, secure_during, secure_after, focused, told.reduced_motion, told.saving_power,
                    told.overlay_scrollbars);
        const bool secure_right = secure_before || (secure_during == focused && !secure_after);
        if (gaps.size() < 10) {
            std::printf("apple_frame_rate_bench: the display did not tick (%zu frames)\n", gaps.size());
            return 1;
        }
        double total = 0.0;
        for (const double gap : gaps) total += gap;
        std::sort(gaps.begin(), gaps.end());
        std::sort(ahead.begin(), ahead.end());
        const double rate = 1000.0 * double(gaps.size()) / total;
        std::printf("FRAME RATE %.1f a second on a display of %.0f Hz; between frames p50 %.2f p95 %.2f max %.2f ms; "
                    "the time to the display's next p50 %.2f ms\n",
                    rate, hz, gaps[gaps.size() / 2], gaps[gaps.size() * 95 / 100], gaps.back(),
                    ahead.empty() ? 0.0 : ahead[ahead.size() / 2]);
        return rate >= hz * 0.9 && secure_right ? 0 : 1;
    }
}
