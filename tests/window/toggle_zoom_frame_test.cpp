// The system hotkey's zoom and fade on Windows and Linux, measured on the frames nexus draws (Glenn, 2026-12-04: "get
// it back, and lock that in. we don't lose that." and "we need to get this working on the other platforms too...
// =p"). window_functional_toggle_zoom off macOS; on macOS the test of that name measures the window server
// (toggle_zoom_test.mm).
//
// Off macOS nexus draws the toggle's look in its own frame (src/toggle_frame.h): the window part at the look's alpha,
// scaled about its centre (View::toggleLook), over the overlay's transparent backdrop, and the window itself whole
// while any of it is seen, transparent while a show is veiled. Here nexus::ToggleMotion is stepped on the real clock
// as main.cpp steps it (carryOut, trace's reveal, beginFrame), its answers carried out as main.cpp carries them out off
// macOS (toggleCarry), and each step nexus's real window (view.h buildWindow: two AIs, a reply, the prompt) is drawn
// see-through, under a panel as Prax's studio window builds it, by Prax's CPU renderer (offscreen.h). What the screen
// shows is read from the pixels: the frame's, times the window's opacity on Windows (a layered window's alpha), as they
// are on Wayland (which has no window alpha); nothing once the window is off the screen. And:
//   - the hotkey's show: nothing until nexus's frame is drawn, then frames between nothing and whole, their coverage
//     (the pixels' alpha, summed) and their drawn box rising, never falling, ending exactly whole: byte for byte the
//     frame drawn with no toggle at all;
//   - every frame seen is nexus's own frame at the look of that step: its coverage that look's alpha times the area at
//     its scale, and its middle pixel the whole frame's at that alpha; a stale, blank or whole frame misses;
//   - the hotkey's hide: frames falling, never rising, then the window off the screen, nothing seen after, and the
//     frame drawn as it went off empty (nothing left to show again);
//   - a show not the hotkey's: nothing, then whole, nothing between.
// It is red with the zoom and fade missing: a window part drawn whole whatever the look shows the first frame whole.
// Real time and the system's fonts: a functional test.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>
#include <vector>

#include "pr/font_set.h"
#include "pr/text.h"

#include "model.h"
#include "offscreen.h"
#include "toggle_frame.h"
#include "toggle_motion.h"
#include "view.h"

namespace {

using namespace nexus;

int failures = 0;
void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

#if defined(_WIN32)
constexpr bool kWindowAlpha = true;     // a layered window's alpha (prAppWindowSetOpacity) applies
#else
constexpr bool kWindowAlpha = false;    // Wayland: no window alpha; the frame alone says what is seen
#endif

const ToggleTiming kShipped{};          // policy/rules/config.json ui_style: 0.12, 0.12, 0.98
constexpr PrVec2 kExtent{480, 300};

// What the screen shows of one step.
struct Seen {
    double at = 0;                      // seconds since the press
    ToggleLook look{1, 1};              // the look the frame was drawn at (View::toggleLook)
    double coverage = 0;                // the pixels' alpha, summed, over the whole frame's
    int left = 0, right = 0;            // the drawn box's columns (alpha above 0), or 0 and 0 with nothing drawn
    std::vector<std::uint8_t> pixels;   // premultiplied RGBA8, as seen
};

struct Rig {
    Model model{{AIInfo{"alex", "m1"}, AIInfo{"emma", "m2"}}};
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    Look look;
    View view;
    OffscreenFrame* frame = nullptr;
    ToggleMotion motion;
    bool onScreen = false;
    double opacity = 1;
    std::vector<std::uint8_t> whole;    // the frame drawn with no toggle, as seen
    double renderMs = 0;
    int renders = 0;
    double offAt = 0;                   // seconds from the last hide's press to the window going off the screen

    Rig() {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        look.overlay = true;
        view.model = &model;
        view.look = &look;
        view.extent = kExtent;
        view.pictureLoads.runner = [](std::function<void()> job) { job(); };
        model.append(0, {EntryKind::Person, "Show me the toggle."});
        model.append(0, {EntryKind::AI, "It zooms in from 0.98 of its size and fades in, then out the same way."});
        frame = new OffscreenFrame(view, fonts, kExtent, 1, true);
        frame->setUnderPanel(true);
        for (int i = 0; i < 4; ++i) frame->frame();
        whole = render();
    }
    ~Rig() {
        delete frame;
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    // nexus's frame at the view's toggle look, drawn now. Every frame at the same made-up time of the window's own
    // (the caret's blink, the scanner): the toggle's look is all that changes between them.
    std::vector<std::uint8_t> render() {
        const double start = nowSeconds();
        frame->frameAt(1000, 1 / 60.0);
        std::vector<std::uint8_t> rgba;
        CHECK(frame->pixels(rgba, false));
        renderMs += (nowSeconds() - start) * 1000;
        ++renders;
        return rgba;
    }

    // main.cpp applyLook off macOS.
    void give(ToggleLook l) {
        const ToggleCarry carry = toggleCarry(motion.phase(), l, motion.animates());
        opacity = carry.windowOpacity;
        view.toggleLook = carry.frame;
    }

    Seen see(double pressed) {
        Seen s;
        s.at = nowSeconds() - pressed;
        s.look = view.toggleLook;
        std::vector<std::uint8_t> drawn = render();
        const double alpha = onScreen ? (kWindowAlpha ? opacity : 1.0) : 0.0;
        s.pixels.resize(drawn.size());
        for (std::size_t i = 0; i < drawn.size(); ++i) s.pixels[i] = std::uint8_t(std::lround(drawn[i] * alpha));
        measure(s);
        return s;
    }

    void measure(Seen& s) const {
        const int w = int(kExtent.x), h = int(kExtent.y);
        double sum = 0, wholeSum = 0;
        s.left = w;
        s.right = -1;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const std::size_t i = (std::size_t(y) * w + x) * 4 + 3;
                sum += s.pixels[i];
                wholeSum += whole[i];
                if (s.pixels[i] > 0) {
                    s.left = std::min(s.left, x);
                    s.right = std::max(s.right, x);
                }
            }
        s.coverage = wholeSum > 0 ? sum / wholeSum : 0;
        if (s.right < 0) s.left = s.right = 0;
    }

    // carryOut Show, the veiled frame, then trace's reveal and the frames of beginFrame until it is still.
    std::vector<Seen> show(bool hotkey) {
        std::vector<Seen> seen;
        const double pressed = nowSeconds();
        const ToggleShow step = motion.show(hotkey, onScreen, pressed, kShipped);
        CHECK(step == ToggleShow::Veil);
        give(motion.look());
        onScreen = true;
        seen.push_back(see(pressed));                      // the veiled frame, nexus's own drawn first
        give(motion.revealed(nowSeconds()));
        for (int n = 0; n < 400; ++n) {
            seen.push_back(see(pressed));
            if (!motion.moving()) break;
            const ToggleMotion::Frame f = motion.frame(nowSeconds());
            give(f.look);
            if (f.orderOut) onScreen = false;
        }
        return seen;
    }

    // carryOut Hide, then the frames of beginFrame until the window is off the screen, and a few after.
    std::vector<Seen> hide(bool hotkey) {
        std::vector<Seen> seen;
        const double pressed = nowSeconds();
        offAt = 0;
        if (!motion.hide(hotkey, onScreen, pressed, kShipped)) onScreen = false;
        for (int n = 0; n < 400 && motion.moving(); ++n) {
            const double now = nowSeconds();
            const ToggleMotion::Frame f = motion.frame(now);
            give(f.look);
            if (f.orderOut) {
                onScreen = false;
                offAt = now - pressed;
            }
            seen.push_back(see(pressed));
        }
        for (int n = 0; n < 3; ++n) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            seen.push_back(see(pressed));
        }
        return seen;
    }
};

bool nothing(const Seen& s) {
    return s.coverage == 0 && s.right == 0;
}

// The mean of each channel over the 16 x 16 pixels at the frame's middle.
std::vector<double> middleOf(const std::vector<std::uint8_t>& rgba) {
    std::vector<double> mean(4, 0);
    const int cx = int(kExtent.x / 2), cy = int(kExtent.y / 2);
    for (int y = cy - 8; y < cy + 8; ++y)
        for (int x = cx - 8; x < cx + 8; ++x)
            for (int c = 0; c < 4; ++c) mean[c] += rgba[(std::size_t(y) * std::size_t(kExtent.x) + x) * 4 + c] / 256.0;
    return mean;
}

// The seen frame is nexus's frame at its look: its coverage the look's alpha times the area at its scale (the window
// part fills the window, see-through), and its middle the whole frame's times the alpha (the middle stays put as it
// scales about the centre; a mean, as the scale moves the text there by a fraction of a pixel).
bool isFrameAt(const Rig& rig, const Seen& s) {
    const ToggleLook l = s.look;
    const double expected = l.alpha * l.scale * l.scale;
    const std::vector<double> got = middleOf(s.pixels), want = middleOf(rig.whole);
    bool middle = true;
    for (std::size_t c = 0; c < 4; ++c) middle = middle && std::abs(got[c] - want[c] * l.alpha) <= 4;
    const bool ok = middle && std::abs(s.coverage - expected) <= 0.02;
    if (!ok)
        std::fprintf(stderr, "  at %.1f ms the frame drawn at alpha %.3f, scale %.4f covers %.3f (expected %.3f), its "
            "middle %s\n", s.at * 1000, l.alpha, l.scale, s.coverage, expected, middle ? "right" : "wrong");
    return ok;
}

void print(const char* what, const std::vector<Seen>& seen) {
    std::printf("%s:", what);
    for (const Seen& s : seen) std::printf(" %.0fms=%.3f[%d..%d]", s.at * 1000, s.coverage, s.left, s.right);
    std::printf("\n");
}

void hotkeyShowRisesToWhole(Rig& rig) {
    const std::vector<Seen> seen = rig.show(true);
    print("hotkey show", seen);
    CHECK(seen.size() >= 3);
    if (seen.size() < 3) return;
    // Nothing until nexus's frame is drawn: the veiled frame is the look the show starts from, nothing seen.
    CHECK(nothing(seen.front()));
    int between = 0;
    for (std::size_t i = 1; i < seen.size(); ++i) {
        const Seen& s = seen[i];
        CHECK(isFrameAt(rig, s));
        CHECK(s.coverage + 1e-9 >= seen[i - 1].coverage);
        CHECK(i == 1 || s.right - s.left >= seen[i - 1].right - seen[i - 1].left);
        between += s.coverage > 0.02 && s.coverage < 0.98;
    }
    // Frames between nothing and whole: the zoom and fade is there (red when it is missing: the first is whole).
    CHECK(between >= 2);
    CHECK(seen[1].coverage < 0.98);
    // Exactly whole at the end: the frame drawn with no toggle, byte for byte, the window whole.
    CHECK(seen.back().pixels == rig.whole);
    CHECK(seen.back().look == (ToggleLook{1, 1}));
    CHECK(rig.opacity == 1);
    const double end = seen.back().at;
    std::printf("hotkey show: whole after %.1f ms (ui_style overlay_show_seconds %.0f ms), %zu frames, %d between\n",
        end * 1000, kShipped.showSeconds * 1000, seen.size(), between);
}

void hotkeyHideLeavesNothing(Rig& rig) {
    const std::vector<Seen> seen = rig.hide(true);
    print("hotkey hide", seen);
    CHECK(seen.size() >= 4);
    if (seen.size() < 4) return;
    int between = 0;
    std::size_t gone = seen.size();
    for (std::size_t i = 0; i < seen.size(); ++i) {
        const Seen& s = seen[i];
        if (nothing(s)) {
            if (gone == seen.size()) gone = i;
            continue;
        }
        CHECK(gone == seen.size());     // once nothing is seen, nothing is seen again: no second flash
        CHECK(isFrameAt(rig, s));
        CHECK(i == 0 || s.coverage <= seen[i - 1].coverage + 1e-9);
        between += s.coverage > 0.02 && s.coverage < 0.98;
    }
    CHECK(between >= 2);
    CHECK(gone < seen.size());
    CHECK(!rig.onScreen);
    // The frame drawn as the window went off is empty: no afterimage for a window that shows its last frame again.
    rig.onScreen = true;
    const double saved = rig.opacity;
    rig.opacity = 1;
    const Seen last = rig.see(nowSeconds());
    rig.onScreen = false;
    rig.opacity = saved;
    CHECK(nothing(last));
    if (gone < seen.size())
        std::printf("hotkey hide: nothing seen after %.1f ms, off the screen at %.1f ms (ui_style overlay_hide_seconds "
            "%.0f ms), %d between\n", seen[gone].at * 1000, rig.offAt * 1000, kShipped.hideSeconds * 1000, between);
    CHECK(rig.offAt >= kShipped.hideSeconds);
}

void otherShowIsAtOnce(Rig& rig) {
    const std::vector<Seen> seen = rig.show(false);
    print("other show", seen);
    CHECK(!seen.empty());
    if (seen.empty()) return;
    // On Windows the veiled frame is unseen (the window transparent), then whole; on Wayland it is whole as committed.
    for (std::size_t i = 0; i < seen.size(); ++i) {
        const bool first = i == 0;
        if (first && kWindowAlpha) {
            CHECK(nothing(seen[i]));
            continue;
        }
        if (seen[i].pixels != rig.whole) {
            std::size_t differ = 0, firstAt = 0;
            for (std::size_t k = 0; k < rig.whole.size(); ++k)
                if (seen[i].pixels[k] != rig.whole[k] && differ++ == 0) firstAt = k;
            std::fprintf(stderr, "  frame %zu of the other show: %zu bytes differ from the whole frame, the first at "
                "pixel (%zu, %zu)\n", i, differ, firstAt / 4 % std::size_t(kExtent.x), firstAt / 4 / std::size_t(kExtent.x));
        }
        CHECK(seen[i].pixels == rig.whole);
    }
    CHECK(seen.size() >= 2);
}

void otherHideIsAtOnce(Rig& rig) {
    const std::vector<Seen> seen = rig.hide(false);
    print("other hide", seen);
    for (const Seen& s : seen) CHECK(nothing(s));
}

} // namespace

int main() {
    Rig rig;
    CHECK(!rig.whole.empty());
    if (rig.whole.empty()) return 1;
    hotkeyShowRisesToWhole(rig);
    hotkeyHideLeavesNothing(rig);
    otherShowIsAtOnce(rig);
    otherHideIsAtOnce(rig);
    // The hotkey again after the others: the same motion, from a still window.
    hotkeyShowRisesToWhole(rig);
    hotkeyHideLeavesNothing(rig);
    std::printf("render: %.2f ms a frame on the CPU over %d frames (%.0f x %.0f)\n", rig.renderMs / rig.renders,
        rig.renders, double(kExtent.x), double(kExtent.y));
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("toggle zoom (frame): the hotkey's show rises to whole, its hide leaves nothing, others at once\n");
    return 0;
}
