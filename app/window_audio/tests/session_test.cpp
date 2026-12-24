// The UI voice's session (ui_audio_session.h; v1.0.80 tests/window/test_ui_audio_session.cpp): a refused output, an output lost mid-burst, quiet, on a fake clock
// and a fake output. Pure logic: no real time, no audio device, no thread, no socket.

#include <cstdint>
#include <cstdio>

#include "app/window_audio/ui_audio_session.h"

namespace {

using namespace nexus::app::window_audio;
using Check = UiAudioSession::Check;
using Note = UiAudioSession::Note;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

// A fake output, driven the way UiAudio::run drives Core Audio's: it starts or refuses, and while it renders it takes
// the cue in hand and plays it for `toneChecks` of the worker's looks.
struct Output {
    enum Mode { Renders, Refuses, Stops } mode = Renders;
    std::uint64_t renders = 0, inHand = 0, playing = 0;
    int left = 0, toneChecks = 1, played = 0;
    void tick() {
        if (mode != Renders) return;
        renders += 15;
        if (left && --left == 0) playing = 0;
        if (!playing && inHand) {
            playing = inHand;
            inHand = 0;
            left = toneChecks;
            ++played;
        }
    }
    bool busy() const { return inHand || playing; }
};

// The worker, step by step: each step is one 150 ms wait of UiAudio::run (timedOut unless `woke`).
struct Rig {
    UiAudioSession s;
    Output out;
    double ms = 1000;
    int opens = 0;
    bool openNow() {
        if (!s.wantsOpen()) return false;
        ++opens;
        out.renders = out.inHand = out.playing = 0;
        out.left = 0;
        s.opened(out.mode != Output::Refuses, ms);
        return s.open();
    }
    // One wait and look; returns what the session decided, Keep if closed.
    Check step(bool woke = false) {
        if (!s.open()) {
            openNow();
            if (!s.open()) return Check::Keep;
        }
        if (const auto cue = s.take()) out.inHand = cue;
        ms += 150;
        out.tick();
        const auto why = s.check(out.renders, out.busy(), !woke, ms);
        if (why != Check::Keep && why != Check::Drained) {     // drained: kept open, as UiAudio::look keeps it
            const auto untaken = out.inHand;
            out.inHand = out.playing = 0;
            s.closed(why, untaken);
        }
        return why;
    }
    void run(int steps) {
        for (int i = 0; i < steps; ++i) step();
    }
};

void aCueOpensPlaysAndTheOutputStays() {
    Rig r;
    CHECK(!r.s.wantsOpen());
    r.s.request(7);
    CHECK(r.s.wantsOpen());
    CHECK(r.step() == Check::Keep);     // played
    CHECK(r.out.played == 1);
    CHECK(r.step() == Check::Drained);  // its tone over, nothing waits: the output stays open for the next press
    CHECK(r.s.open() && r.opens == 1);
    r.s.request(8);
    r.step();
    CHECK(r.out.played == 2 && r.opens == 1);
    CHECK(r.s.note() == Note::None);
}

void theNewestCueWins() {
    UiAudioSession s;
    s.request(1);
    s.request(2);
    s.opened(true, 0);
    CHECK(s.take() == 2);
    CHECK(s.take() == 0);
    s.request(0);   // none
    CHECK(!s.waiting());
}

// The bug of 2026-11-29: Core Audio refused every start (coreaudiod could not wire its IO buffer). Each refusal drops
// only its cue, is reported once per streak, and the first cue after the system recovers plays.
void aRefusalDropsOnlyItsCue() {
    Rig r;
    r.out.mode = Output::Refuses;
    for (int i = 0; i < 5; ++i) {
        r.s.request(9);
        r.step();
        CHECK(!r.s.open());
        CHECK(!r.s.waiting());  // dropped, not retried for ever
        CHECK(!r.s.wantsOpen());
        CHECK(r.s.note() == (i == 0 ? Note::Refused : Note::None));
    }
    CHECK(r.s.refusals() == 5);
    CHECK(r.opens == 5);
    r.out.mode = Output::Renders;
    r.s.request(9);
    r.step();
    CHECK(r.out.played == 1);
    CHECK(r.s.note() == Note::Recovered);
    CHECK(r.s.refusals() == 0);
}

// The latch: an output that stops rendering with a tone in hand (its device gone, a sleep, coreaudiod restarted) is
// let go within kUiAudioStallMs, and its cue goes to a fresh output, which plays it and every cue after.
void aLostOutputIsLetGoAndReopened() {
    Rig r;
    r.out.toneChecks = 4;
    r.s.request(5);
    r.step();
    CHECK(r.out.played == 1);
    r.out.mode = Output::Stops;   // dies mid-tone
    r.s.request(6);
    CHECK(r.step(true) == Check::Keep);     // 150 ms without a render: not yet
    CHECK(r.step() == Check::Lost);         // 300 ms: lost
    CHECK(!r.s.open());
    CHECK(r.s.note() == Note::Lost);
    CHECK(r.s.waiting());                   // the cue it never took waits for the next output
    r.out.mode = Output::Renders;
    r.step();
    CHECK(r.opens == 2);
    CHECK(r.out.played == 2);               // the fresh output played the cue the lost one never took
    r.s.request(8);
    r.run(12);
    CHECK(r.out.played == 3);
    CHECK(r.s.open() && r.opens == 2);
}

// An output that keeps starting and never renders: the cue gets kUiAudioReplays more outputs, then is dropped, and the
// worker rests; a later cue opens again.
void aDeadOutputDoesNotSpin() {
    Rig r;
    r.out.mode = Output::Stops;
    r.s.request(3);
    r.run(40);
    CHECK(r.opens == 1 + kUiAudioReplays);
    CHECK(!r.s.open());
    CHECK(!r.s.wantsOpen());
    r.out.mode = Output::Renders;
    r.s.request(4);
    r.run(3);
    CHECK(r.out.played == 1);
}

// Nothing in hand and no render (a quiet stretch between tones): drained, not lost.
void silenceWithNothingInHandDrains() {
    UiAudioSession s;
    s.request(1);
    s.opened(true, 0);
    s.take();
    CHECK(s.check(10, true, true, 150) == Check::Keep);
    CHECK(s.check(10, false, true, 1000) == Check::Drained);
}

// Quiet drops what waits and lets the output go, and holds only until it is turned off: it never latches.
void quietNeverLatches() {
    Rig r;
    r.s.request(1);
    r.s.setQuiet(true);
    CHECK(!r.s.waiting());
    r.s.request(2);
    CHECK(!r.s.wantsOpen());
    r.s.setQuiet(false);
    r.s.request(3);
    CHECK(r.s.wantsOpen());
    r.step();
    CHECK(r.out.played == 1);
    r.s.setQuiet(true);
    CHECK(r.step(true) == Check::Quiet);
    CHECK(!r.s.open());
    r.s.setQuiet(false);
    r.s.request(4);
    r.run(3);
    CHECK(r.out.played == 2);
}

// A cue asked for after /loud, while the worker destroys the output quiet let go (it holds no lock then), opens the
// next output: quiet drops only what waited while it was on (models/UiAudio.tla, Closed).
void aCueAfterLoudSurvivesTheQuietClose() {
    Rig r;
    r.s.request(1);
    r.step();
    r.s.setQuiet(true);
    const auto why = r.s.check(r.out.renders, r.out.busy(), false, r.ms);
    CHECK(why == Check::Quiet);
    r.s.setQuiet(false);
    r.s.request(2);
    r.s.closed(why, 0);
    CHECK(!r.s.open() && r.s.waiting() && r.s.wantsOpen());
    r.run(2);
    CHECK(r.out.played == 2);
}

// A refusal streak, then a loss, then a refusal: each change is told once, in order.
void notesAreOnePerChange() {
    Rig r;
    r.out.mode = Output::Refuses;
    r.s.request(1);
    r.step();
    r.s.request(1);
    r.step();
    CHECK(r.s.note() == Note::Refused);
    CHECK(r.s.note() == Note::None);
    r.out.mode = Output::Renders;
    r.s.request(1);
    r.step();
    CHECK(r.s.note() == Note::Recovered);
    r.out.mode = Output::Stops;
    r.s.request(2);
    r.run(3);
    CHECK(r.s.note() == Note::Lost);
}

}

int main() {
    aCueOpensPlaysAndTheOutputStays();
    theNewestCueWins();
    aRefusalDropsOnlyItsCue();
    aLostOutputIsLetGoAndReopened();
    aDeadOutputDoesNotSpin();
    silenceWithNothingInHandDrains();
    quietNeverLatches();
    aCueAfterLoudSurvivesTheQuietClose();
    notesAreOnePerChange();
    if (failures) {
        std::fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    std::puts("ui audio session: all passed");
    return 0;
}
