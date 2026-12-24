// The UI voice's cues (ui_audio_cue.h). Every sound v1.0.80 ships renders here as v1.0.80's own code rendered it, against
// the recorded fixture (tests/fixtures/window-sounds, whose record.py says how it was made); and v1's own checks of the
// synthesis (v1.0.80 tests/window/test_ui_audio_cue.cpp): notes step cleanly, shaped parts render as said. No device, no
// real time, no socket.
#include "app/window_audio/ui_audio_cue.h"
#include "sound_fixture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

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

constexpr std::uint32_t kRate = 48000;

void shippedCuesRenderAsV1() {
    const auto cues = sound_fixture::load(NEXUS_WINDOW_SOUNDS_FIXTURE);
    CHECK(cues.size() == 20);   // v1.0.80's config.json sounds, and copy, the window's own default
    for (const auto& cue : cues) {
        const auto samples = renderCue(cue.chirp, kRate);
        check(sound_fixture::same(samples, cue.samples), cue.name + " does not render as v1.0.80 rendered it", __LINE__);
        check(cue.name == "hold" ? samples.empty() : !samples.empty(), cue.name + ": its length", __LINE__);
    }
}

// Notes: each struck afresh at its pitch, silent at every step so it never clicks, the pitch stepping from from_hz to
// to_hz; the packed word keeps every field, and a silent cue packs to none.
void notesStepCleanly() {
    const Chirp tap{880, 880, 200, 0.1f, false, 2};
    const auto samples = renderCue(tap, kRate);
    CHECK(samples.size() == 9600);
    CHECK(std::fabs(samples[0]) == 0 && std::fabs(samples[4800]) == 0);
    double first = 0, second = 0;
    for (std::size_t i = 0; i < 4800; ++i) first = std::max(first, double(std::fabs(samples[i])));
    for (std::size_t i = 4800; i < 9600; ++i) second = std::max(second, double(std::fabs(samples[i])));
    CHECK(first > 0.05 && std::fabs(first - second) < 0.01);   // two equal strikes
    const Chirp chime{700, 1400, 300, 0.2f, true, 3};
    const auto tone = unpackCue(packCue(chime), kRate);
    CHECK(tone.startHz == 700 && tone.deltaHz == 700 && tone.length == 14400 && tone.notes == 3 && tone.synth);
    CHECK(std::fabs(tone.gain - 0.2) < 1e-4);
    CHECK(packCue(Chirp{700, 1400, 300, 0, false, 2}) == 0);
    const Chirp longest{40, 8000, 1500, 1, true, 4};
    const auto most = unpackCue(packCue(longest), kRate);
    CHECK(most.startHz == 40 && most.deltaHz == 7960 && most.length == 72000 && most.notes == 4 && most.gain == 1);
}

int crossingsIn(const std::vector<float>& x, std::size_t from, std::size_t to) {
    int n = 0;
    for (std::size_t i = from + 1; i < to && i < x.size(); ++i) n += (x[i - 1] < 0) != (x[i] < 0);
    return n;
}
double peakIn(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double p = 0;
    for (std::size_t i = from; i < to && i < x.size(); ++i) p = std::max(p, double(std::fabs(x[i])));
    return p;
}

// Shaped parts: a kick (180 Hz falling
// to 60 Hz within 40 ms, 2 ms rise, -60 dB 100 ms after it) rises from silence to its peak by the end of its attack, is
// down 60 dB at attack + decay, ends at nothing, and its pitch has fallen to the end pitch (zero crossings) after the
// sweep; a gap is silence; a noise tick is the same samples every render and broadband (crossings far above any
// tone's); parts play in order, each its own length; a shape packs and unpacks to the samples asked for. Plants: drop
// the decay's exp (the -60 dB check fails), the sweep (the late-pitch check fails), the gap (the silence check fails),
// seed the noise from the clock (the same-samples check fails).
void shapedPartsRenderAsSaid() {
    Chirp kick{180, 60, 120, 0.2f};
    kick.attackMs = 2;
    kick.decayMs = 100;
    kick.sweepMs = 40;
    const auto k = renderCue(kick, kRate);
    CHECK(k.size() == 120 * 48 && k[0] == 0);
    const double peak = peakIn(k, 0, k.size());
    CHECK(peak > 0.1 && peakIn(k, 0, 4 * 48) >= 0.9 * peak);     // up by the end of the attack
    CHECK(peakIn(k, 102 * 48, 108 * 48) <= peak * 0.0016);         // -56 dB and below at attack + decay
    CHECK(std::fabs(k.back()) <= peak * 1e-3);
    const int late = crossingsIn(k, 60 * 48, 100 * 48);            // 40 ms at ~60 Hz: ~4.8 crossings
    CHECK(late >= 3 && late <= 7);
    CHECK(crossingsIn(k, 0, 10 * 48) >= 2);                         // 10 ms near 150 Hz and up
    Chirp gapped = kick;
    gapped.gapMs = 15;
    const auto g = renderCue(gapped, kRate);
    CHECK(g.size() == 135 * 48 && peakIn(g, 0, 15 * 48) == 0 && peakIn(g, 15 * 48, g.size()) > 0.1);
    Chirp tick{1000, 1000, 8, 0.1f};
    tick.noise = true;
    tick.attackMs = 0.2f;
    tick.decayMs = 5;
    const auto t1 = renderCue(tick, kRate), t2 = renderCue(tick, kRate);
    CHECK(t1 == t2 && t1.size() == 8 * 48 && peakIn(t1, 0, t1.size()) > 0.03);
    CHECK(crossingsIn(t1, 0, t1.size()) > 100);                    // broadband: far past a 1 kHz tone's 16
    Chirp both = tick;
    both.then.push_back(gapped);
    const auto b = renderCue(both, kRate);
    CHECK(b.size() == t1.size() + g.size());
    CHECK(std::equal(t1.begin(), t1.end(), b.begin()) && std::equal(g.begin(), g.end(), b.begin() + static_cast<std::ptrdiff_t>(t1.size())));
    const auto tone = unpackCue(packCue(gapped), kRate, packShape(gapped));
    CHECK(tone.attack == 96 && tone.decay == 4800 && tone.sweep == 1920 && tone.gap == 720 && tone.length == 135 * 48);
    CHECK(packShape(Chirp{}) == 0 && !unpackCue(packCue(Chirp{440, 440, 50, 0.1f}), kRate).shaped());
    const auto words = cueWords(both);
    CHECK(words.count == 2 && words.words[0] == packCue(tick) && words.words[3] == packShape(gapped));
}

}  // namespace

int main() {
    shippedCuesRenderAsV1();
    notesStepCleanly();
    shapedPartsRenderAsSaid();
    if (failures) return 1;
    std::puts("ui audio cues: all passed");
    return 0;
}
