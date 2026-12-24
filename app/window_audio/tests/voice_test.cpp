// The UI voice (ui_audio.h), a turn at a time: no thread, no device, no real time. What it renders is the cue's own
// samples (ui_audio_cue.h); a new cue starts at the next render and the one it cuts fades out under it; a burst is
// ducked and never clips; the output opens once and stays; quiet closes it; a voice given no output does nothing.
#include "ui_audio_steps.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

using namespace nexus::app::window_audio;

int failures = 0;
void check(bool ok, const std::string& what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

struct Rig {
    std::shared_ptr<Tape> tape = std::make_shared<Tape>();
    UiAudio voice{silentOutput(tape), false};
    UiAudioSteps steps{voice};
};

const Chirp kTap{710, 510, 42, 0.07f};
const Chirp kLong{185, 555, 850, 0.11f, true};

float peak(const std::vector<float>& x) {
    float most = 0;
    for (float s : x) most = std::max(most, std::fabs(s));
    return most;
}

// A cue on silence is its own samples, from the first frame of the next render, then silence.
void aCuePlaysItsSamples() {
    Chirp two = kTap;
    Chirp second{300, 270, 60, 0.03f};
    second.attackMs = 3;
    second.decayMs = 70;
    second.gapMs = 4;
    two.then.push_back(second);
    for (const Chirp& cue : {kTap, two}) {
        Rig r;
        r.voice.play(cue);
        r.steps.press(0);
        const auto want = renderCue(cue, 48000);
        auto heard = r.tape->frames(100);   // whatever the device's buffer: the samples run on
        const auto rest = r.tape->frames(static_cast<std::uint32_t>(want.size()) + 500 - 100);
        heard.insert(heard.end(), rest.begin(), rest.end());
        CHECK(std::equal(want.begin(), want.end(), heard.begin()));
        CHECK(peak({heard.begin() + static_cast<std::ptrdiff_t>(want.size()), heard.end()}) == 0);
        CHECK(!r.steps.sounding());
    }
}

// A cue that cuts in starts at the next render, at 0.7 of the level, over the old one's 5 ms fade.
void aCueCutsTheOneBeforeIt() {
    Rig r;
    r.voice.play(kLong);
    r.steps.press(0);
    const std::uint32_t at = 20000;
    (void)r.tape->frames(at);
    r.voice.play(kTap);
    r.steps.press(1);
    CHECK(r.tape->opens == 1);
    const auto was = renderCue(kLong, 48000), now = renderCue(kTap, 48000);
    const auto heard = r.tape->frames(2016);
    const std::uint32_t fade = 48000 / 200;
    bool same = true;
    for (std::uint32_t i = 0; i < 2016; ++i) {
        float want = 0.7f * now[i];
        if (i < fade) want += float(fade - i) / float(fade) * was[at + i];
        same = same && std::fabs(heard[i] - want) < 1e-6f;
    }
    CHECK(same);
}

// A burst of presses plays at 1, 0.7, 0.49, 0.35, 0.35 of its level and never clips; the next cue on silence is whole.
void aBurstIsDucked() {
    Rig r;
    const Chirp loud{440, 440, 100, 1};
    const auto alone = renderCue(loud, 48000);
    const float levels[] = {1, 0.7f, 0.49f, 0.35f, 0.35f};
    for (float level : levels) {
        r.voice.play(loud);
        r.steps.press(0);
        const auto heard = r.tape->frames(600);
        CHECK(peak(heard) <= 1);
        bool same = true;
        for (std::size_t i = 240; i < 600; ++i) same = same && std::fabs(heard[i] - level * alone[i]) < 1e-5f;
        check(same, "a press of the burst at " + std::to_string(level), __LINE__);
    }
    (void)r.tape->frames(48000);
    r.voice.play(loud);
    r.steps.press(1);
    CHECK(r.tape->frames(600)[500] == alone[500]);
}

// Several presses before the worker wakes: the newest plays, the rest never do.
void theNewestWins() {
    Rig r;
    r.voice.play(kLong);
    r.voice.play(Chirp{440, 440, 30, 0.1f});
    r.voice.play(kTap);
    r.steps.press(0);
    const auto want = renderCue(kTap, 48000);
    const auto heard = r.tape->frames(static_cast<std::uint32_t>(want.size()) + 4000);
    CHECK(std::equal(want.begin(), want.end(), heard.begin()));
    CHECK(peak({heard.begin() + static_cast<std::ptrdiff_t>(want.size()), heard.end()}) == 0);
}

// More presses than the ring has slots, with the first still in the output's hands: its slot is a newer cue's now, and
// the render starts nothing for it; the newest plays when it is handed over.
void aTakenSlotStartsNothing() {
    Rig r;
    r.voice.play(kTap);
    r.steps.press(0);
    Chirp last = kTap;
    for (std::uint64_t i = 0; i < UiAudioSteps::slots(); ++i) {
        last.startHz = 700 + static_cast<float>(i);
        r.voice.play(last);
    }
    CHECK(peak(r.tape->frames(300)) == 0);
    r.steps.press(1);
    const auto want = renderCue(last, 48000);
    const auto heard = r.tape->frames(static_cast<std::uint32_t>(want.size()));
    CHECK(want == heard);
}

// A silent cue opens nothing; quiet closes the output and drops cues until it is off; a refused output drops its cue.
void silenceQuietAndRefusal() {
    Rig r;
    r.voice.play(Chirp{440, 440, 50, 0});
    CHECK(!r.steps.wantsOpen());
    r.voice.play(kTap);
    r.steps.press(0);
    CHECK(r.tape->open);
    r.voice.setQuiet(true);
    CHECK(!r.steps.look(false, 1));
    r.steps.takeBack();
    r.steps.destroy();
    r.steps.closed();
    CHECK(!r.tape->open);
    r.voice.play(kTap);
    CHECK(!r.steps.wantsOpen());
    r.voice.setQuiet(false);
    CHECK(!r.steps.wantsOpen());    // what was dropped stays dropped
    r.tape->refuses = true;
    r.voice.play(kTap);
    r.steps.press(2);
    CHECK(!r.tape->open && !r.steps.wantsOpen());
    r.tape->refuses = false;
    r.voice.play(kTap);
    r.steps.press(3);
    CHECK(r.tape->open && peak(r.tape->frames(500)) > 0);
}

// The server's voice, and every engine's that was given no output.
void noOutputNoSound() {
    UiAudio voice{UiAudioOpen{}};       // threaded, as the server's would be: it starts no thread
    voice.play(kTap);
    CHECK(!UiAudioSteps{voice}.wantsOpen() && UiAudioSteps{voice}.tickets() == 0);
    // NEXUS_SILENT=1, and only that, takes the system's output away.
    CHECK(!systemUiAudio("1"));
    for (const char* other : {"", "0", "11", "yes"}) CHECK(static_cast<bool>(systemUiAudio(other)));
    CHECK(static_cast<bool>(systemUiAudio(nullptr)));
}

}  // namespace

int main() {
    aCuePlaysItsSamples();
    aCueCutsTheOneBeforeIt();
    aBurstIsDucked();
    theNewestWins();
    aTakenSlotStartsNothing();
    silenceQuietAndRefusal();
    noOutputNoSound();
    if (failures) return 1;
    std::puts("ui audio voice: all passed");
    return 0;
}
