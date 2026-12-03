// The Android app's sounds, with no device (cmake/android.cmake runs it through qemu's user mode, like every Android
// test). No time, no thread, no files, no network.
//
// The app wires its window to the one sound path every client shares (src/ui_sounds.h), as main_android.cpp does:
// UiSounds attached to the View. Each cue of AGENTS.md "Prompts and sending" must reach the voice on its press, through
// Android's own keys (Prax's androidKeyOf, compiled from the pinned source): the hold on an Enter with text, the send on
// an empty Enter with a queued bubble, the nudge on an empty Enter with none, and the cancel on the Escape that closes a
// modal. The voice here is a fake sink in place of src/ui_audio.cpp (UiAudio, whose worker thread and clock are the
// real output's, Prax's AAudio backend on the tablet): it records every cue that reaches it.
//
// Usage: android_sounds_unit

#include <android/keycodes.h>

#include <cstdio>
#include <string>
#include <vector>

#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/layout_tree.h"
#include "pr/text.h"
#include "pr/ui.h"

#include "app/backends/android/src/android_input.h"

#include "frame_host.h"
#include "model.h"
#include "style.h"
#include "ui_audio.h"
#include "ui_compositor.h"
#include "ui_sounds.h"
#include "view.h"
#include "window_app.h"

namespace {

int failures = 0;

void expect(bool ok, const char* what, const std::string& detail = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "  failed: %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
}

// What reached the voice, in order.
std::vector<nexus::Chirp> heard;

} // namespace

// The fake sink: the voice's interface (src/ui_audio.h), recording each cue in place of playing it.
namespace nexus {
UiAudio::~UiAudio() = default;
void UiAudio::play(const Chirp& cue) { heard.push_back(cue); }
void UiAudio::setQuiet(bool) {}
} // namespace nexus

namespace {

using namespace nexus;

bool same(const Chirp& a, const Chirp& b) {
    return a.startHz == b.startHz && a.endHz == b.endHz && a.durationMs == b.durationMs && a.gain == b.gain &&
           a.synth == b.synth && a.notes == b.notes;
}

// The window as the app has it, with no window: the view over a model of two AIs and a kit over a UI context over a
// layout tree, with the app's sounds attached as main_android.cpp attaches them.
struct Tablet {
    Model model{std::vector<AIInfo>{AIInfo{"alex", "m1"}, AIInfo{"emma", "m2"}}, std::vector<std::string>{}};
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTree* tree = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    Look look;
    View view;
    FrameHost host;
    UiSounds sounds;
    double time = 1000;

    Tablet() {
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 1};
        tree = prLayoutTreeCreate(&desc);
        ui = createUi(tree);
        PrKitTheme theme = windowTheme(fonts, false);
        kit = prKitCreate(ui, &theme);
        view.model = &model;
        view.look = &look;
        view.extent = PrVec2{1000, 780};
        view.pictureLoads.runner = [](std::function<void()> job) { job(); };
        host.model = &model;
        host.view = &view;
        host.ui = ui;
        // As main_android.cpp attaches them.
        sounds.attach(view, [this] { return host.soundScope(); });
        frame();
        frame();
        heard.clear();
    }

    ~Tablet() {
        prKitDestroy(kit);
        destroyUi(ui);
        prLayoutTreeDestroy(tree);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    void frame() {
        time += 1.0 / 60;
        host.beginFrame(kit, fonts, time, prAppDisplayDefault());
        PrUiFrameDesc desc{.time = time, .delta = 1.0 / 60, .extent = view.extent, .maxRounds = 8,
            .display = prAppDisplayDefault(), .preferences = {}};
        prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            Tablet& t = *static_cast<Tablet*>(context);
            PrKitPanelStyle style{
                .box = {.overflow = PrKitOverflow_Clip, .place = {.width = prKitPercent(100), .height = prKitPercent(100)}},
                .background = PrKitBackground(PrKitBackground_App),
            };
            t.host.build(t.kit, prKitPanel(t.kit, kPrLayoutNodeNone, {}, style));
        }, this);
    }

    // An event as the app hands it on (main_android.cpp event): to the host first, then, unless it took it, to the tree.
    void push(PrAppEvent e) {
        e.time = time;
        if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
    }

    // A hardware key as Android sends it: its key code through Prax's Android table, down and up.
    void key(int32_t keycode) {
        pr_impl::AndroidKey k{};
        expect(pr_impl::androidKeyOf(keycode, &k), "Prax's Android backend knows the key");
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.keyboard.key = k.key;
        e.keyboard.code = k.code;
        push(e);
        e.kind = PrAppEventKind_KeyUp;
        push(e);
        frame();
    }

    // Text as the soft keyboard commits it, a character at a time.
    void type(const char* text) {
        for (const char* c = text; *c != 0; ++c) {
            PrAppEvent e{};
            e.kind = PrAppEventKind_Text;
            e.input.text = PrStringView{c, 1};
            push(e);
            frame();
        }
    }

    const auto& cues() const { return view.windowApp.surface; }
};

std::string names(const Tablet& t) {
    std::string out;
    for (const auto& cue : heard) {
        const char* name = same(cue, t.cues().holdChirp) ? "hold" : same(cue, t.cues().sendChirp) ? "send" :
            same(cue, t.cues().nudgeChirp) ? "nudge" : same(cue, t.cues().cancelChirp) ? "cancel" : "other";
        out += (out.empty() ? "" : " ") + std::string(name);
    }
    return "[" + out + "]";
}

void check(const Tablet& t, const char* event, const std::string& want) {
    const std::string got = names(t);
    expect(got == want, event, "heard " + got + ", want " + want);
    heard.clear();
}

void cuesReachTheVoiceOnTheirPress() {
    Tablet t;
    // The cues are the shipped profile's, each its own, so the sink tells them apart. The profile's hold is silent
    // (policy/rules/config.json sounds.hold, gain 0), which the real voice drops (UiAudio::play); it reaches the voice
    // all the same, so a profile that gives it a gain is heard.
    expect(!same(t.cues().holdChirp, t.cues().sendChirp) && !same(t.cues().sendChirp, t.cues().nudgeChirp) &&
           !same(t.cues().nudgeChirp, t.cues().cancelChirp) && !same(t.cues().holdChirp, t.cues().cancelChirp) &&
           !same(t.cues().holdChirp, t.cues().nudgeChirp) && !same(t.cues().sendChirp, t.cues().cancelChirp) &&
           t.cues().sendChirp.gain > 0 && t.cues().nudgeChirp.gain > 0 &&
           t.cues().cancelChirp.gain > 0, "hold, send, nudge and cancel are four cues",
           std::to_string(t.cues().holdChirp.gain) + " " + std::to_string(t.cues().sendChirp.gain) + " " +
           std::to_string(t.cues().nudgeChirp.gain) + " " + std::to_string(t.cues().cancelChirp.gain));
    t.type("hi");
    check(t, "typing", "[]");
    t.key(AKEYCODE_ENTER);                          // text: it joins the queued bubble
    check(t, "Enter with text", "[hold]");
    expect(t.model.tab(t.model.active()).held == "hi", "the text is held");
    t.key(AKEYCODE_ENTER);                          // empty, a queued bubble: it is sent
    check(t, "an empty Enter with a queued bubble", "[send]");
    expect(t.model.tab(t.model.active()).held.empty(), "the bubble is sent");
    t.key(AKEYCODE_ENTER);                          // empty, nothing queued: the nudge
    check(t, "an empty Enter with nothing queued", "[nudge]");
    expect(openHelp(t.view), "the help sheet opens");
    t.frame();
    heard.clear();
    t.key(AKEYCODE_ESCAPE);                         // Escape closes the modal
    check(t, "Escape on the help sheet", "[cancel]");
    expect(!t.view.help.open, "the help sheet closes");
}

// Locked (View::lockScreen), no cue reaches the voice, whatever plays it (View::chirp): no sound says what an AI did.
// Unlocked, the same cue does.
void lockedIsSilent() {
    Tablet t;
    t.view.lockScreen.emplace();
    t.view.chirp(t.cues().cancelChirp);
    check(t, "a cue while locked", "[]");
    t.view.lockScreen.reset();
    t.view.chirp(t.cues().cancelChirp);
    check(t, "the cue unlocked", "[cancel]");
}

} // namespace

int main() {
    cuesReachTheVoiceOnTheirPress();
    lockedIsSilent();
    if (failures != 0) {
        std::fprintf(stderr, "android_sounds_unit: %d failed\n", failures);
        return 1;
    }
    std::puts("android_sounds_unit: hold, send, nudge and cancel reach the voice on their press");
    return 0;
}
