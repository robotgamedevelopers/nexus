// The Android tablet's form and its insets, with no device (cmake/android.cmake runs it through qemu's user mode, like
// every Android test). No time, no files, no network.
//
// - The form factor (idiom.h idiomForWindow): a tablet's from a smaller side of 600 logical pixels, in either
//   orientation, else a phone's; every phone and tablet rule is keyed on it (AGENTS.md, "Phones and tablets").
// - The insets: the activity reports the window's insets in its pixels (NexusActivity.java: systemBars() |
//   displayCutout() on each side, and ime()'s bottom); Prax's Android backend makes them the frame's safe area and
//   keyboard in logical pixels (androidFrameInsets, the pinned source's own); nexus lays out in the box they leave
//   (keyboard_room.h roomAboveKeyboard and contentBox). These cases run that whole chain, from the activity's pixels to
//   nexus's box: points by the density, the input method over the navigation bar taking the larger of the two and never
//   their sum, a cutout on one side only, and no room for a keyboard while a hardware one is attached.
//
// Usage: android_form_unit [CASE]   (no CASE: every case)

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "app/backends/android/src/android_input.h"

#include "idiom.h"
#include "keyboard_room.h"

namespace {

int failures = 0;

void expect(bool ok, const char* what, const std::string& detail = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "  failed: %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
}

bool near(float a, float b) {
    return std::fabs(a - b) < 0.01f;
}

std::string text(float a, float b) {
    char s[64];
    std::snprintf(s, sizeof s, "%.2f, wanted %.2f", double(a), double(b));
    return s;
}

// The SM-X940's screen: 2960 by 1848 pixels at 280 dpi, a ratio of 1.75: 1691.4 by 1056 logical pixels.
constexpr float kRatio = 1.75f;
constexpr float kWide = 2960 / kRatio;
constexpr float kTall = 1848 / kRatio;
constexpr PrVec2 kLandscapePx{2960, 1848};
constexpr PrVec2 kPortraitPx{1848, 2960};

struct Laid {
    PrVec2 extent;              // the frame, logical pixels
    pr_impl::AndroidFrameInsets frame;
    float room;                 // roomAboveKeyboard
    PrVec2 box;                 // contentBox
};

// The activity's insets in pixels, through Prax's frame, to nexus's box.
Laid lay(PrVec2 px, pr_impl::AndroidInsets insets, bool hardwareKeyboard = false) {
    Laid l;
    l.extent = PrVec2{px.x / kRatio, px.y / kRatio};
    l.frame = pr_impl::androidFrameInsets(insets, px, kRatio);
    l.room = nexus::roomAboveKeyboard(l.extent, l.frame.safeArea, l.frame.keyboard, hardwareKeyboard);
    l.box = nexus::contentBox(l.extent, l.frame.safeArea, l.room);
    return l;
}

// A tablet in both orientations, a phone in both, and the line between them.
void formFactor() {
    const std::vector<std::pair<std::pair<float, float>, const char*>> cases{
        {{kWide, kTall}, "pad"},    // the SM-X940, landscape
        {{kTall, kWide}, "pad"},    // and portrait
        {{744, 1133}, "pad"},       // the smallest iPad, portrait
        {{1133, 744}, "pad"},
        {{600, 960}, "pad"},        // sw600dp, Android's line
        {{599.5f, 960}, "phone"},
        {{412, 915}, "phone"},      // a phone, portrait
        {{915, 412}, "phone"},      // and landscape: its long side is no tablet's
        {{440, 956}, "phone"},      // the largest iPhone
    };
    for (const auto& [size, want] : cases) {
        const std::string got = nexus::idiomForWindow(size.first, size.second);
        char what[64];
        std::snprintf(what, sizeof what, "%.1f by %.1f", double(size.first), double(size.second));
        expect(got == want, what, got + ", wanted " + want);
    }
}

// The status bar and the taskbar, in pixels, become points by the density, and the box is the screen less them.
void barsInPoints() {
    const Laid l = lay(kLandscapePx, {.left = 0, .top = 84, .right = 0, .bottom = 98, .ime = 0});
    expect(near(l.frame.safeArea.top, 48), "the status bar's 84 px are 48 points", text(l.frame.safeArea.top, 48));
    expect(near(l.frame.safeArea.bottom, 56), "the taskbar's 98 px are 56 points", text(l.frame.safeArea.bottom, 56));
    expect(l.frame.keyboard.bottom <= l.frame.keyboard.top, "no keyboard");
    expect(near(l.room, 0), "no room kept for a keyboard", text(l.room, 0));
    expect(near(l.box.x, kWide) && near(l.box.y, kTall - 48 - 56), "the box: the screen less the bars",
        text(l.box.y, kTall - 48 - 56));
    // The taskbar hidden (NexusActivity hide-bars navigation): the box reaches the screen's foot.
    const Laid hidden = lay(kLandscapePx, {.left = 0, .top = 84, .right = 0, .bottom = 0, .ime = 0});
    expect(near(hidden.box.y, kTall - 48), "the taskbar hidden: the box to the foot", text(hidden.box.y, kTall - 48));
}

// The input method's inset counts from the window's foot, over the taskbar: the content stops at the keyboard's top,
// the larger of the two insets, never their sum; a keyboard no taller than the taskbar (a hardware keyboard's toolbar,
// a stashed one) keeps none of the content's height.
void imeOverTheTaskbar() {
    const Laid l = lay(kPortraitPx, {.left = 0, .top = 84, .right = 0, .bottom = 98, .ime = 1100});
    const float keyboardTop = (2960 - 1100) / kRatio;
    expect(near(l.frame.keyboard.top, keyboardTop), "the keyboard's top", text(l.frame.keyboard.top, keyboardTop));
    expect(near(l.room, keyboardTop - 48), "the room from the safe area's top to the keyboard",
        text(l.room, keyboardTop - 48));
    expect(near(48 + l.box.y, keyboardTop), "the content's foot is the keyboard's top, the taskbar not added",
        text(48 + l.box.y, keyboardTop));
    const Laid small = lay(kPortraitPx, {.left = 0, .top = 84, .right = 0, .bottom = 98, .ime = 98});
    expect(small.frame.keyboard.bottom <= small.frame.keyboard.top, "an ime inset no taller than the taskbar: no keyboard");
    expect(near(small.box.y, kWide - 48 - 56), "and the content keeps its height", text(small.box.y, kWide - 48 - 56));
}

// A cutout on one side narrows the box on that side alone.
void cutoutOnOneSide() {
    const Laid l = lay(kLandscapePx, {.left = 77, .top = 84, .right = 0, .bottom = 98, .ime = 0});
    expect(near(l.frame.safeArea.left, 44) && near(l.frame.safeArea.right, 0), "44 points on the left, none on the right",
        text(l.frame.safeArea.left, 44));
    expect(near(l.box.x, kWide - 44), "the box 44 points narrower", text(l.box.x, kWide - 44));
}

// A hardware keyboard attached is the input (DeviceFacts::hardwareKeyboard): whatever ime inset the system still
// reports (an input method's toolbar), no room is kept and the content keeps its whole height.
void hardwareKeyboardKeepsHeight() {
    const Laid l = lay(kLandscapePx, {.left = 0, .top = 84, .right = 0, .bottom = 98, .ime = 180}, true);
    expect(l.frame.keyboard.bottom > l.frame.keyboard.top, "the system reports a keyboard band");
    expect(near(l.room, 0), "no room kept for it", text(l.room, 0));
    expect(near(l.box.y, kTall - 48 - 56), "the content keeps its height", text(l.box.y, kTall - 48 - 56));
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<const char*, std::function<void()>>> cases{
        {"formFactor", formFactor},
        {"barsInPoints", barsInPoints},
        {"imeOverTheTaskbar", imeOverTheTaskbar},
        {"cutoutOnOneSide", cutoutOnOneSide},
        {"hardwareKeyboardKeepsHeight", hardwareKeyboardKeepsHeight},
    };
    int ran = 0;
    for (const auto& [name, run] : cases) {
        if (argc > 1 && std::strcmp(argv[1], name) != 0) continue;
        const int before = failures;
        run();
        ++ran;
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    }
    if (ran == 0) {
        std::fprintf(stderr, "android_form_unit: no case named %s\n", argc > 1 ? argv[1] : "");
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
