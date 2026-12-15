// When the soft keyboard comes up (src/soft_keyboard.h), with no device: only a tap on the prompt brings it, and only
// with no hardware keyboard. Run through qemu's user mode like every Android test; no clock, no files, no network.
//
// Usage: android_soft_keyboard_unit [CASE]   (no CASE: every case)

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "soft_keyboard.h"

namespace {

using nexus::PromptTap;
using nexus::SoftKeyboardCause;
using nexus::SoftKeyboardMove;
using nexus::softKeyboardMove;

int failures = 0;

void expect(bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "  failed: %s\n", what);
}

const char* name(SoftKeyboardMove m) {
    return m == SoftKeyboardMove::Show ? "Show" : m == SoftKeyboardMove::Hide ? "Hide" : "Keep";
}

void expectMove(SoftKeyboardCause cause, bool hardware, SoftKeyboardMove want, const char* what) {
    const SoftKeyboardMove got = softKeyboardMove(cause, hardware);
    if (got == want) return;
    ++failures;
    std::fprintf(stderr, "  failed: %s: %s, wanted %s\n", what, name(got), name(want));
}

// The rule, cause by cause.
void onlyATapShows() {
    expectMove(SoftKeyboardCause::PromptTapped, false, SoftKeyboardMove::Show, "a tap on the prompt shows it");
    expectMove(SoftKeyboardCause::PromptTapped, true, SoftKeyboardMove::Keep, "not with a hardware keyboard");
    expectMove(SoftKeyboardCause::EditingStarted, false, SoftKeyboardMove::Keep,
        "the prompt focused at launch, on resume or by a tab switch: no keyboard");
    expectMove(SoftKeyboardCause::EditingStarted, true, SoftKeyboardMove::Keep, "nor with a hardware keyboard");
    expectMove(SoftKeyboardCause::EditingStopped, false, SoftKeyboardMove::Hide, "editing stops: down");
    expectMove(SoftKeyboardCause::EditingStopped, true, SoftKeyboardMove::Hide, "down with a hardware keyboard too");
    expectMove(SoftKeyboardCause::KeyboardAttached, true, SoftKeyboardMove::Hide, "a hardware keyboard attached: down");
    expectMove(SoftKeyboardCause::KeyboardDetached, false, SoftKeyboardMove::Keep,
        "the hardware keyboard detached: it waits for a tap");
    expectMove(SoftKeyboardCause::WindowResumed, false, SoftKeyboardMove::Hide,
        "the app back on the screen: the keyboard the system restores goes down");
}

// A day on the tablet: the app starts with the prompt focused, comes back, a tab switches; only the tap brings it up.
void aDay() {
    bool up = false;
    auto apply = [&](SoftKeyboardCause c, bool hw) {
        const SoftKeyboardMove m = softKeyboardMove(c, hw);
        if (m == SoftKeyboardMove::Show) up = true;
        if (m == SoftKeyboardMove::Hide) up = false;
    };
    apply(SoftKeyboardCause::EditingStarted, false);
    expect(!up, "launch: down");
    apply(SoftKeyboardCause::PromptTapped, false);
    expect(up, "the tap: up");
    up = true;   // away and back: the system puts it back up on its own
    apply(SoftKeyboardCause::WindowResumed, false);
    apply(SoftKeyboardCause::EditingStarted, false);
    expect(!up, "resume: down");
    apply(SoftKeyboardCause::PromptTapped, false);
    expect(up, "the tap: up");
    apply(SoftKeyboardCause::KeyboardAttached, true);
    expect(!up, "a keyboard attached: down");
    apply(SoftKeyboardCause::PromptTapped, true);
    expect(!up, "a tap with the keyboard attached: still down");
    apply(SoftKeyboardCause::KeyboardDetached, false);
    expect(!up, "detached: still down");
    apply(SoftKeyboardCause::PromptTapped, false);
    expect(up, "the next tap: up");
}

PrAppEvent pointer(PrAppEventKind kind, float x, float y, uint32_t id = 2, uint32_t button = 0) {
    PrAppEvent e{};
    e.kind = kind;
    e.pointer.id = id;
    e.pointer.button = button;
    e.pointer.position = PrVec2{x, y};
    return e;
}

// A press in the prompt's box lifted within the slop is a tap on the prompt; nothing else is.
void tapsOnThePrompt() {
    PromptTap tap;
    tap.event(pointer(PrAppEventKind_PointerDown, 100, 900), true, 4);
    tap.event(pointer(PrAppEventKind_PointerMove, 104, 903), false, 4);
    expect(!tap.event(pointer(PrAppEventKind_PointerUp, 104, 903), false, 4), "outside the tighter slop");

    expect(!tap.event(pointer(PrAppEventKind_PointerDown, 100, 900), true), "the press is no tap yet");
    expect(!tap.event(pointer(PrAppEventKind_PointerMove, 104, 903), false), "a move within the slop");
    expect(tap.event(pointer(PrAppEventKind_PointerUp, 104, 903), false), "lifted: a tap on the prompt");

    tap.event(pointer(PrAppEventKind_PointerDown, 100, 300), false);
    expect(!tap.event(pointer(PrAppEventKind_PointerUp, 100, 300), false), "a tap on the transcript is not");

    tap.event(pointer(PrAppEventKind_PointerDown, 100, 900), true);
    tap.event(pointer(PrAppEventKind_PointerMove, 100, 940), false);
    expect(!tap.event(pointer(PrAppEventKind_PointerUp, 100, 940), false), "a drag past the slop is not");

    tap.event(pointer(PrAppEventKind_PointerDown, 100, 900), true);
    tap.event(pointer(PrAppEventKind_PointerCancel, 100, 900), false);
    expect(!tap.event(pointer(PrAppEventKind_PointerUp, 100, 900), false), "a cancelled press (a pan) is not");

    tap.event(pointer(PrAppEventKind_PointerDown, 100, 900, 0, 1), true);
    expect(!tap.event(pointer(PrAppEventKind_PointerUp, 100, 900, 0, 1), false), "a secondary button is not");

    tap.event(pointer(PrAppEventKind_PointerDown, 100, 900, 2), true);
    expect(!tap.event(pointer(PrAppEventKind_PointerUp, 100, 300, 3), false), "another finger's lift is not");
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<const char*, std::function<void()>>> cases{
        {"onlyATapShows", onlyATapShows},
        {"aDay", aDay},
        {"tapsOnThePrompt", tapsOnThePrompt},
    };
    int ran = 0;
    for (const auto& [n, run] : cases) {
        if (argc > 1 && std::strcmp(argv[1], n) != 0) continue;
        const int before = failures;
        run();
        ++ran;
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", n);
    }
    if (ran == 0) {
        std::fprintf(stderr, "android_soft_keyboard_unit: no case named %s\n", argc > 1 ? argv[1] : "");
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
