// The UI voice's cues (src/ui_audio_cue.h), rendered as the window plays them and measured: no device, no real time, no
// socket. The shipped nudge (policy/rules/config.json sounds.nudge, the empty Enter that interrupts a working AI; Glenn,
// 2026-12-01: "a new sound, slightly louder") is its own sound, a few decibels above the send blip it replaces there;
// a one-note cue renders exactly as the voice rendered every cue before notes; and the notes step cleanly. The close cue
// (sounds.session_close, Glenn, 2026-12-04: "iconic, for closing a session, and distinct from other sounds") is its own
// sound, as loud as the family; the Escape cue lets go; and no two cues of the table are the same.
//
// With `--wav DIR` it also writes every cue of the shipped table to DIR/<name>.wav (48 kHz, 16-bit, mono), rendered by
// renderCue, the voice's own synthesis, so a person can hear them without the window: nothing is played. Each argument
// after DIR, NAME=FROM_HZ,TO_HZ,DURATION_MS,GAIN[,NOTES[,SYNTH[,KEEP]]][+...], writes one more sound to audition,
// DIR/NAME.wav: its parts one after another, each cut to its first KEEP notes when KEEP is set; or NAME={...}, a sounds
// entry as the config takes it (shapes, parts, the audition preset "chick" by name).
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

#include "ui_audio_cue.h"
#include "window_app.h"

namespace {
using namespace nexus;

int failures = 0;
void check(bool ok, const std::string& what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

constexpr std::uint32_t kRate = 48000;

std::string read(const std::string& path) {
    std::ifstream in(std::string(NEXUS_SRC_ROOT) + "/" + path);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// The voice's render before notes (src/ui_audio.cpp up to 2026-12-01), sample for sample: one glide, struck, or for a
// synth cue layered and swelling.
std::vector<float> renderedBeforeNotes(const Chirp& cue) {
    const double start = std::lround(cue.startHz), delta = double(std::lround(cue.endHz)) - start;
    const double gain = double(std::lround(cue.gain * 65535)) / 65535;
    const std::uint32_t length = std::max(1u, std::uint32_t(std::lround(cue.durationMs)) * kRate / 1000);
    std::vector<float> out;
    double phase = 0;
    for (std::uint32_t position = 0; position < length; ++position) {
        const double t = double(position) / length;
        double wave = std::sin(phase);
        double amplitude = std::min(1.0, t * 10) * (1 - t) * (1 - t);
        if (cue.synth) {
            wave = 0.55 * wave + 0.25 * std::sin(phase * 1.501) + 0.14 * std::sin(phase * 2.008) + 0.06 * std::sin(phase * 3);
            const double shape = std::sin(std::numbers::pi * t);
            amplitude = shape * shape;
        }
        out.push_back(float(wave * amplitude * gain));
        phase += 2 * std::numbers::pi * (start + t * delta) / kRate;
    }
    return out;
}

CueLevel levelOf(const Chirp& cue) {
    return cueLevel(renderCue(cue, kRate), kRate * kCueLoudnessMs / 1000);
}

// The shipped sounds: the nudge (Glenn chose nudge-a, 2026-12-01: "nudge-a for sure. 100%": two plain sine notes,
// 660 then 990 Hz) is set, is not the send blip, and sounds a little louder than it: 3 to 4.5 dB by the loudest 50 ms
// (the aim is 3.5, "slightly louder", never alarming). Its peak stays above the blip's and never more than 4.5 dB
// above: a longer, gentler strike, about 1.6 dB up.
void shippedNudgeIsSlightlyLouderThanTheBlip() {
    AccountSurface surface;
    CHECK(readSurfaceFrom(read("policy/rules/config.json"), surface));
    const Chirp& send = surface.sendChirp;
    const Chirp& nudge = surface.nudgeChirp;
    CHECK(send.gain > 0 && nudge.gain > 0);
    CHECK(packCue(nudge) != packCue(send));
    CHECK(nudge.notes == 2 && nudge.endHz > nudge.startHz && !nudge.synth);    // a rising two-note sine chime
    CHECK(nudge.durationMs >= 150 && nudge.durationMs <= 300);
    const auto blip = levelOf(send), nudged = levelOf(nudge);
    const double louder = cueDecibels(nudged.loudest) - cueDecibels(blip.loudest);
    const double peak = cueDecibels(nudged.peak) - cueDecibels(blip.peak);
    std::printf("send: peak %.2f dBFS, loudest 50 ms %.2f dBFS, rms %.2f dBFS\n", cueDecibels(blip.peak),
        cueDecibels(blip.loudest), cueDecibels(blip.rms));
    std::printf("nudge: peak %.2f dBFS, loudest 50 ms %.2f dBFS, rms %.2f dBFS (+%.2f dB loudest, +%.2f dB peak)\n",
        cueDecibels(nudged.peak), cueDecibels(nudged.loudest), cueDecibels(nudged.rms), louder, peak);
    CHECK(louder >= 3 && louder <= 4.5);
    CHECK(peak > 0 && peak <= 4.5);
    // The example client profile ships the same nudge.
    AccountSurface example;
    CHECK(readSurfaceFrom(read("policy/examples/keyboard-client.json"), example));
    CHECK(packCue(example.nudgeChirp) == packCue(nudge));
}

// The sweep restarts only once the nudge sound has finished (Glenn, 2026-12-02: "flashes, then goes dark, before
// restarting the knight rider sweep left to right (after the sound finishes basically)."), and the whole delay is a
// quarter of what it was (Glenn, same day: "reduce the delay after nudge before it goes to scanning again on knight
// rider to 25% of current time"): the shipped fade plus dark, and the window's defaults, are 0.355 s, past
// sounds.nudge duration_ms.
void shippedNudgeDarkIsTheNudgeSound() {
    AccountSurface surface;
    const std::string config = read("policy/rules/config.json");
    CHECK(readSurfaceFrom(config, surface));
    const auto number = [&](const std::string& name) {
        const std::string key = "\"" + name + "\":";
        const auto at = config.find(key);
        CHECK(at != std::string::npos);
        return at == std::string::npos ? 0.0 : std::strtod(config.c_str() + at + key.size(), nullptr);
    };
    const double shipped = number("scanner_nudge_seconds") + number("scanner_nudge_dark_seconds");
    CHECK(std::lround(shipped * 1000) == 355);
    CHECK(shipped * 1000 >= surface.nudgeChirp.durationMs);
    const TranscriptStyle defaults;
    CHECK(std::lround((double(defaults.scannerNudgeSeconds) + defaults.scannerNudgeDarkSeconds) * 1000) == 355);
}

// Every one-note cue, the shipped ones among them, renders as it did before notes.
void oneNoteRendersAsBefore() {
    AccountSurface surface;
    CHECK(readSurfaceFrom(read("policy/rules/config.json"), surface));
    for (const Chirp* cue : {&surface.sendChirp, &surface.startupChirp, &surface.readyChirp, &surface.stepChirp,
                             &surface.copyChirp, &surface.tabChirp}) {
        CHECK(cue->notes == 1);
        const auto now = renderCue(*cue, kRate), before = renderedBeforeNotes(*cue);
        CHECK(now.size() == before.size());
        bool same = now.size() == before.size();
        for (std::size_t i = 0; same && i < now.size(); ++i) same = now[i] == before[i];
        CHECK(same);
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

// Every cue of the shipped table by its name in sounds (copy is the window's default: the table does not set it).
std::vector<std::pair<std::string, const Chirp*>> namedCues(const AccountSurface& s) {
    return {{"cancel", &s.cancelChirp}, {"close", &s.closeChirp}, {"confirm", &s.confirmChirp}, {"copy", &s.copyChirp},
            {"dialog", &s.dialogChirp}, {"discard", &s.discardChirp}, {"hold", &s.holdChirp}, {"nudge", &s.nudgeChirp},
            {"open", &s.openChirp}, {"ready", &s.readyChirp}, {"send", &s.sendChirp}, {"startup", &s.startupChirp},
            {"step", &s.stepChirp}, {"tab", &s.tabChirp}, {"session_close", &s.sessionCloseChirp},
            {"session_new", &s.sessionNewChirp}};
}

double semitones(double a, double b) { return std::fabs(12 * std::log2(a / b)); }
int direction(const Chirp& c) { return (c.endHz > c.startHz) - (c.endHz < c.startHz); }

// A cue's body: its last part, the one a listener follows the pitch of (a click before it is a click); its length:
// every part and gap.
const Chirp& body(const Chirp& c) { return c.then.empty() ? c : c.then.back(); }
double lengthMs(const Chirp& c) {
    double ms = c.durationMs + c.gapMs;
    for (const auto& p : c.then) ms += p.durationMs + p.gapMs;
    return ms;
}
bool anyNoise(const Chirp& c) {
    return c.noise || std::any_of(c.then.begin(), c.then.end(), [](const Chirp& p) { return p.noise; });
}

// How two cues differ, by the margins a listener hears: the number of parts, a noise tick in it or not, and of the
// body its envelope (shaped: a soft rise and a decay of its own, or the strike), the contour (notes: a glide or struck
// steps), the timbre (synth), the direction of the pitch, the first and the
// last pitch (by at least `step` semitones each), and the whole length (the longer at least `ratio` times the shorter).
// The count of those 9 that differ.
int differences(const Chirp& a, const Chirp& b, double step, double ratio) {
    const Chirp &x = body(a), &y = body(b);
    const auto shaped = [](const Chirp& c) { return c.attackMs > 0 || c.decayMs > 0 || c.sweepMs > 0 || c.noise; };
    return int(a.then.size() != b.then.size()) + int(anyNoise(a) != anyNoise(b)) + int(shaped(x) != shaped(y)) +
        int(x.notes != y.notes) +
        int(x.synth != y.synth) + int(direction(x) != direction(y)) + int(semitones(x.startHz, y.startHz) >= step) +
        int(semitones(x.endHz, y.endHz) >= step) +
        int(std::max(lengthMs(a), lengthMs(b)) >= ratio * std::min(lengthMs(a), lengthMs(b)));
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

// The frequency, 80 to 4000 Hz in 5 Hz steps, where the samples' spectrum is strongest (a plain DFT: a cue is short).
double magnitudeAt(const std::vector<float>& x, double hz) {
    double re = 0, im = 0;
    const double w = 2 * std::numbers::pi * hz / kRate;
    for (std::size_t i = 0; i < x.size(); ++i) {
        re += x[i] * std::cos(w * double(i));
        im -= x[i] * std::sin(w * double(i));
    }
    return std::hypot(re, im);
}
double strongest(const std::vector<float>& x) {
    double best = 0, at = 0;
    for (double hz = 80; hz <= 4000; hz += 5)
        if (const double m = magnitudeAt(x, hz); m > best) best = m, at = hz;
    return at;
}
// The strongest magnitude within `semis` semitones of `hz`, in dB (relative to nothing: compare two of them).
double levelAt(const std::vector<float>& x, double hz, double semis) {
    double best = 1e-12;
    for (double f = hz * std::exp2(-semis / 12); f <= hz * std::exp2(semis / 12) + 0.5; f += 2.5)
        best = std::max(best, magnitudeAt(x, f));
    return 20 * std::log10(best);
}

// The close cue, sounds.session_close (Glenn, 2026-12-04: "iconic, for closing a session, and distinct from other
// sounds"; "too long. more like a short click, not a tink."; "please don't play the close overlay sound when i go cmd-w
// on an ai session"), whatever the owner picks by ear: 220 ms or less, never the overlay's `close`, and at least 3 of
// the 9 margins of `differences` (at 2 semitones and 25%) from every other audible cue; its loudest 50 ms within the
// family's range (the softest to the loudest of open, close, confirm, dialog, nudge, tab, discard). Plants: set it to
// the overlay close's numbers (the overlay and margin checks fail); 400 ms (the length check fails); gain 0.5 (the
// loudness check fails).
void closeCueIsDistinct() {
    AccountSurface surface;
    CHECK(readSurfaceFrom(read("policy/rules/config.json"), surface));
    const Chirp& close = surface.sessionCloseChirp;
    CHECK(close.gain > 0 && lengthMs(close) <= 220);
    CHECK(cueWords(close).words != cueWords(surface.closeChirp).words);
    for (const auto& [name, cue] : namedCues(surface)) {
        if (cue == &close || cue->gain <= 0) continue;
        const int d = differences(close, *cue, 2, 1.25);
        std::printf("session_close vs %s: %d of 9 margins differ\n", name.c_str(), d);
        check(d >= 3, "session_close too like " + name, __LINE__);
    }
    const double loud = cueDecibels(levelOf(close).loudest);
    double softest = 0, loudest = -200;
    for (const Chirp* cue : {&surface.openChirp, &surface.closeChirp, &surface.confirmChirp, &surface.dialogChirp,
                             &surface.nudgeChirp, &surface.tabChirp, &surface.discardChirp}) {
        const double l = cueDecibels(levelOf(*cue).loudest);
        softest = std::min(softest, l);
        loudest = std::max(loudest, l);
    }
    std::printf("session_close: loudest 50 ms %.2f dBFS (family %.2f to %.2f), peak %.2f dBFS\n", loud, softest,
                loudest, cueDecibels(levelOf(close).peak));
    // Never louder than the family. Its floor is the owner's ear, not the family's softest: he halved it twice (Glenn,
    // 2026-12-04: "the close sound is too impactful. halve its volume please.", "halve cmd-w AI archive sound again"),
    // which puts it under the softest of the others on purpose; it must still be audible (within 12 dB of the softest).
    CHECK(loud <= loudest && loud >= softest - 12.0);
    // High, then unmistakably low (Glenn, 2026-12-04: "for the cmd-w sound, the second sound should be lower than the
    // first ok"): two parts, the second's strongest partial at least 5 semitones under the first's, measured on the
    // rendered samples; and the second carries nothing within a semitone of the first's pitch above -20 dB. (The two
    // bell notes of one cue, 587 then 392 Hz, did not: the second's 1.501 partial sat at 588 Hz, 7 dB under its own
    // fundamental, the first note's pitch again, and on small speakers that roll off under 400 Hz it was heard as the
    // same note.) Plants: those two bell notes (the parts check fails); a bell second part (the partial check fails).
    CHECK(close.then.size() == 1);
    if (close.then.size() != 1) return;
    Chirp first = close;
    first.then.clear();
    const auto a = renderCue(first, kRate), b = renderCue(close.then[0], kRate);
    const auto pa = strongest(a), pb = strongest(b);
    std::printf("session_close: first part strongest %.0f Hz, second %.0f Hz (%.1f semitones lower)\n", pa, pb,
                12 * std::log2(pa / pb));
    CHECK(pa > pb && semitones(pa, pb) >= 5);
    CHECK(levelAt(b, pa, 1) <= levelAt(b, pb, 0) - 20);
}

// The Escape cue, sounds.cancel (Glenn, 2026-12-04: "the escape sound is too solid", "it feels too much like something
// was done. whereas, it was selected that something is NOT done", "cancel-c5 but lower pitched", "octave below new"):
// a thin flat tone that comes in softly and dissolves, never struck: one note, flat, a soft attack of 15 ms or more,
// 80 ms or less, nothing left in its last tenth, an octave (within 2 semitones) under the new-session cue's rising
// note, and softer than the old struck cancel. Plants: give it no attack (the soft-start check fails); a downward glide
// (the flat check fails); the old 455 -> 335 Hz (the octave check fails).
void cancelLetsGo() {
    AccountSurface surface;
    CHECK(readSurfaceFrom(read("policy/rules/config.json"), surface));
    const Chirp& cancel = surface.cancelChirp;
    CHECK(cancel.gain > 0 && cancel.notes == 1 && cancel.then.empty() && !cancel.noise);
    // A soft start: the rise is at least a third of the cue (it was 15 ms of 60; he halved the length: "make the esc
    // sound from popup dialog 50% shorter").
    CHECK(cancel.startHz == cancel.endHz && cancel.attackMs >= cancel.durationMs / 3 && cancel.durationMs <= 80);
    const Chirp& ah = body(surface.sessionNewChirp);
    const double middle = std::sqrt(double(ah.startHz) * ah.endHz);
    CHECK(semitones(2 * cancel.startHz, middle) <= 2);
    const auto x = renderCue(cancel, kRate);
    CHECK(!x.empty() && peakIn(x, x.size() * 9 / 10, x.size()) <= peakIn(x, 0, x.size()) / 4);
    Chirp old{455, 335, 65, 0.075f};
    std::printf("cancel: loudest 50 ms %.2f dBFS (the old struck cancel %.2f)\n", cueDecibels(levelOf(cancel).loudest),
                cueDecibels(levelOf(old).loudest));
    CHECK(levelOf(cancel).loudest < levelOf(old).loudest);
}

// Shaped parts (Glenn, 2026-12-04: "chick-oom", "oom is like a light low drum kick", "chick-ah"): a kick (180 Hz falling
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
    CHECK(std::equal(t1.begin(), t1.end(), b.begin()) && std::equal(g.begin(), g.end(), b.begin() + t1.size()));
    const auto tone = unpackCue(packCue(gapped), kRate, packShape(gapped));
    CHECK(tone.attack == 96 && tone.decay == 4800 && tone.sweep == 1920 && tone.gap == 720 && tone.length == 135 * 48);
    CHECK(packShape(Chirp{}) == 0 && !unpackCue(packCue(Chirp{440, 440, 50, 0.1f}), kRate).shaped());
    const auto words = cueWords(both);
    CHECK(words.count == 2 && words.words[0] == packCue(tick) && words.words[3] == packShape(gapped));
}

// The config's parts: an object each, or the name of another sounds entry that is one part; 2 to 4 of them, each
// audible, and nothing else beside `parts`. A shaped part has one note. Every refusal is named here.
void partsReadAsSaid() {
    AccountSurface ok;
    CHECK(readSurfaceFrom(R"({"sounds": {"chick": {"noise": true, "duration_ms": 8, "gain": 0.1, "decay_ms": 5},
        "session_close": {"parts": ["chick", {"from_hz": 180, "to_hz": 60, "duration_ms": 120, "gain": 0.1,
        "attack_ms": 2, "decay_ms": 100, "sweep_ms": 40, "gap_ms": 15}]}}})", ok));
    CHECK(ok.sessionCloseChirp.noise && ok.sessionCloseChirp.then.size() == 1 && ok.sessionCloseChirp.then[0].sweepMs == 40 &&
          ok.sessionCloseChirp.then[0].gapMs == 15);
    const char* bad[] = {
        R"({"sounds": {"session_close": {"parts": [{"gain": 0.1}]}}})",                                  // one part
        R"({"sounds": {"session_close": {"parts": ["nothing", {"gain": 0.1}]}}})",                       // no such entry
        R"({"sounds": {"a": {"parts": [{"gain": 0.1}, {"gain": 0.1}]}, "session_close": {"parts": ["a", {"gain": 0.1}]}}})",
        R"({"sounds": {"session_close": {"parts": [{"gain": 0.1}, {"gain": 0}]}}})",                     // a silent part
        R"({"sounds": {"session_close": {"gain": 0.1, "parts": [{"gain": 0.1}, {"gain": 0.1}]}}})",      // beside parts
        R"({"sounds": {"session_close": {"gain": 0.1, "notes": 2, "attack_ms": 2}}})",                   // shaped notes
        R"({"sounds": {"session_close": {"gain": 0.1, "decay_ms": 5000}}})",                             // past 4000
        R"({"sounds": {"session_close": {"gain": 0.1, "noise": 1}}})",                                   // not a flag
    };
    for (const char* text : bad) {
        AccountSurface surface;
        check(!readSurfaceFrom(text, surface), std::string("refused: ") + text, __LINE__);
    }
}

// The generic selection sound, sounds.select (Glenn, 2026-12-05: "can you please make sure when I go \"enter\" in
// archive session, it just plays the same \"bloop\" as tab selection? This is our generic \"selection\" sound see."):
// shipped audible, and sounds.tab names it ("tab": "select"), so a tab selected and a yes whose accept_cue is "select"
// are the one sound. A whole cue may name another entry that is an object; one naming nothing, or a name, is refused. A
// table with no "select" takes the tab's.
void selectIsTheTabsBloop() {
    AccountSurface shipped;
    CHECK(readSurfaceFrom(read("policy/rules/config.json"), shipped));
    CHECK(shipped.selectChirp.gain > 0 && shipped.selectChirp.startHz == shipped.tabChirp.startHz &&
          shipped.selectChirp.endHz == shipped.tabChirp.endHz && shipped.selectChirp.durationMs == shipped.tabChirp.durationMs &&
          shipped.selectChirp.gain == shipped.tabChirp.gain);
    AccountSurface older;
    CHECK(readSurfaceFrom(R"({"sounds": {"tab": {"from_hz": 700, "to_hz": 500, "duration_ms": 40, "gain": 0.05}}})", older));
    CHECK(older.selectChirp.startHz == 700 && older.selectChirp.gain == 0.05f);
    for (const char* text : {R"({"sounds": {"tab": "nothing"}})",
                             R"({"sounds": {"a": "b", "b": {"gain": 0.1}, "tab": "a"}})"}) {
        AccountSurface surface;
        check(!readSurfaceFrom(text, surface), std::string("refused: ") + text, __LINE__);
    }
}

// The new-session cue (Glenn, 2026-12-04: "cmd-n should have a sound too", "rising in tone", "ah is up"; then "remove
// the high click from the cmd-n session. rest is ok"): the "ah" alone, one short open note that rises from 500 Hz up,
// 60 to 120 ms with a soft attack, no noise and no part before it; different from every other cue, and at least 3 of
// the 9 margins from `open`, `close`, `tab` and `session_close`; as loud as the family. Plants: make the ah fall (the rise check fails); put the `chick`
// back in front as a part (the no-click check fails); set it to open's numbers (the margin check fails).
void sessionNewIsTheAhAlone() {
    AccountSurface surface;
    const std::string config = read("policy/rules/config.json");
    CHECK(readSurfaceFrom(config, surface));
    const Chirp& cue = surface.sessionNewChirp;
    CHECK(cue.gain > 0 && !cue.noise && cue.then.empty());          // no click: one tone, no parts
    CHECK(cue.endHz > cue.startHz && cue.startHz >= 500 && cue.durationMs >= 60 && cue.durationMs <= 120);
    CHECK(cue.attackMs >= 3);
    for (const auto& [name, other] : namedCues(surface)) {
        if (other == &cue || other->gain <= 0) continue;
        const int d = differences(cue, *other, 2, 1.25);
        std::printf("session_new vs %s: %d of 9 margins differ\n", name.c_str(), d);
        // Without its click the note sits near `dialog` and `send` (one margin, its shape): the owner's choice, so it
        // need only differ from each; the overlay's and the tabs' cues stay three margins off.
        check(d >= (name == "open" || name == "close" || name == "tab" || name == "session_close" ? 3 : 1),
              "session_new too like " + name, __LINE__);
    }
    const double loud = cueDecibels(levelOf(cue).loudest);
    std::printf("session_new: loudest 50 ms %.2f dBFS, peak %.2f dBFS, %zu samples\n", loud,
                cueDecibels(levelOf(cue).peak), renderCue(cue, kRate).size());
    CHECK(loud >= -38.5 && loud <= -26.5);
}

// No two audible cues of the table are the same sound: every pair differs in contour, timbre, direction or length (by
// 25%), or in its first or last pitch by a semitone or more. Plant: copy one cue's numbers onto another's (this fails).
void noTwoCuesAreTheSame() {
    AccountSurface surface;
    CHECK(readSurfaceFrom(read("policy/rules/config.json"), surface));
    const auto cues = namedCues(surface);
    for (std::size_t i = 0; i < cues.size(); ++i)
        for (std::size_t j = i + 1; j < cues.size(); ++j) {
            if (cues[i].second->gain <= 0 || cues[j].second->gain <= 0) continue;
            check(differences(*cues[i].second, *cues[j].second, 1, 1.25) >= 1,
                  cues[i].first + " and " + cues[j].first + " are the same sound", __LINE__);
        }
}

// --wav DIR: every audible cue of the shipped table, DIR/<name>.wav, as renderCue makes it (the voice's synthesis), 48 kHz
// 16-bit mono PCM. Writes files only; plays nothing.
bool writeWav(const std::string& dir, const std::string& name, const std::vector<float>& samples) {
    std::ofstream out(dir + "/" + name + ".wav", std::ios::binary);
    auto u32 = [&](std::uint32_t v) { for (int b = 0; b < 4; ++b) out.put(char((v >> (8 * b)) & 255)); };
    auto u16 = [&](std::uint16_t v) { out.put(char(v & 255)); out.put(char(v >> 8)); };
    const std::uint32_t bytes = std::uint32_t(samples.size() * 2);
    out.write("RIFF", 4); u32(36 + bytes); out.write("WAVEfmt ", 8); u32(16); u16(1); u16(1); u32(kRate);
    u32(kRate * 2); u16(2); u16(16); out.write("data", 4); u32(bytes);
    for (const float s : samples)
        u16(std::uint16_t(std::int16_t(std::lround(std::clamp(double(s), -1.0, 1.0) * 32767))));
    if (!out) {
        std::fprintf(stderr, "ui_audio_cue_unit: could not write %s/%s.wav\n", dir.c_str(), name.c_str());
        return false;
    }
    std::printf("wrote %s/%s.wav (%zu samples)\n", dir.c_str(), name.c_str(), samples.size());
    return true;
}

bool writeWavs(const std::string& dir, int extra, char** specs) {
    AccountSurface surface;
    if (!readSurfaceFrom(read("policy/rules/config.json"), surface)) return false;
    for (const auto& [name, cue] : namedCues(surface))
        if (cue->gain > 0 && !writeWav(dir, name, renderCue(*cue, kRate))) return false;
    for (int i = 0; i < extra; ++i) {
        // NAME=PART[+PART...], each PART FROM_HZ,TO_HZ,DURATION_MS,GAIN[,NOTES[,SYNTH[,KEEP]]]: the parts rendered by
        // renderCue one after another, each cut to its first KEEP notes when KEEP is set (one struck note of a
        // two-note cue, say). An audition of what the table cannot say yet; the shipped cues are written above.
        const std::string spec = specs[i];
        const auto eq = spec.find('=');
        if (eq != std::string::npos && eq + 1 < spec.size() && spec[eq + 1] == '{') {
            // NAME={...}: a sounds entry as the config takes it (parts, shapes and all), beside the audition preset `chick`.
            AccountSurface one;
            const std::string chick = R"({"noise":true,"duration_ms":8,"attack_ms":0.2,"decay_ms":5,"gain":0.09})";
            if (!readSurfaceFrom("{\"sounds\": {\"chick\": " + chick + ", \"session_close\": " + spec.substr(eq + 1) + "}}",
                                 one) || one.sessionCloseChirp.gain <= 0) {
                std::fprintf(stderr, "ui_audio_cue_unit: %s is not a sounds entry the config takes\n", spec.c_str());
                return false;
            }
            if (!writeWav(dir, spec.substr(0, eq), renderCue(one.sessionCloseChirp, kRate))) return false;
            continue;
        }
        std::vector<float> samples;
        bool good = eq != std::string::npos && eq > 0;
        for (std::size_t at = eq + 1; good && at <= spec.size();) {
            const auto plus = std::min(spec.find('+', at), spec.size());
            Chirp cue;
            int synth = 0, keep = 0;
            good = std::sscanf(spec.substr(at, plus - at).c_str(), "%f,%f,%f,%f,%f,%d,%d", &cue.startHz, &cue.endHz,
                               &cue.durationMs, &cue.gain, &cue.notes, &synth, &keep) >= 4 &&
                cue.notes >= 1 && cue.notes <= kChirpMostNotes && keep >= 0 && keep <= int(cue.notes);
            cue.synth = synth != 0;
            if (good) {
                auto part = renderCue(cue, kRate);
                if (keep > 0) part.resize(part.size() * std::size_t(keep) / std::size_t(cue.notes));
                samples.insert(samples.end(), part.begin(), part.end());
            }
            at = plus + 1;
        }
        if (!good || samples.empty()) {
            std::fprintf(stderr, "ui_audio_cue_unit: %s is not NAME=FROM_HZ,TO_HZ,DURATION_MS,GAIN[,NOTES[,SYNTH[,KEEP]]]"
                         "[+...]\n", spec.c_str());
            return false;
        }
        if (!writeWav(dir, spec.substr(0, eq), samples)) return false;
    }
    return true;
}

// Change each name independently. A swapped field or a dropped override must change the samples.
void configuredCuesReachTheVoice() {
    const std::pair<const char*, Chirp AccountSurface::*> cues[] = {
        {"cancel", &AccountSurface::cancelChirp},
        {"close", &AccountSurface::closeChirp},
        {"modal_open", &AccountSurface::modalOpenChirp},
        {"session_menu_open", &AccountSurface::sessionMenuOpenChirp},
        {"session_close", &AccountSurface::sessionCloseChirp},
        {"confirm", &AccountSurface::confirmChirp},
        {"dialog", &AccountSurface::dialogChirp},
        {"discard", &AccountSurface::discardChirp},
        {"hold", &AccountSurface::holdChirp},
        {"nudge", &AccountSurface::nudgeChirp},
        {"open", &AccountSurface::openChirp},
        {"ready", &AccountSurface::readyChirp},
        {"send", &AccountSurface::sendChirp},
        {"session_new", &AccountSurface::sessionNewChirp},
        {"startup", &AccountSurface::startupChirp},
        {"step", &AccountSurface::stepChirp},
        {"select", &AccountSurface::selectChirp},
        {"tab", &AccountSurface::tabChirp},
    };
    const auto expected = renderCue(Chirp{390, 730, 172, 0.13f}, kRate);
    CHECK(!expected.empty());
    for (const auto& [name, member] : cues) {
        AccountSurface surface;
        const auto config = std::string(R"({"sounds":{")") + name +
            R"(":{"from_hz":390,"to_hz":730,"duration_ms":172,"gain":0.13}}})";
        CHECK(readSurfaceFrom(config, surface));
        check(renderCue(surface.*member, kRate) == expected, name, __LINE__);
    }
}

// The config refuses a notes count that is not a whole number from 1 to 4.
void notesAreAWholeNumberFromOneToFour() {
    for (const char* bad : {"0", "5", "1.5", "true"}) {
        AccountSurface surface;
        CHECK(!readSurfaceFrom(std::string(R"({"sounds": {"nudge": {"gain": 0.1, "notes": )") + bad + "}}}", surface));
    }
    AccountSurface surface;
    CHECK(readSurfaceFrom(R"({"sounds": {"nudge": {"gain": 0.1, "notes": 4}}})", surface) &&
          surface.nudgeChirp.notes == 4);
}
} // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--wav") == 0) return writeWavs(argv[2], argc - 3, argv + 3) ? 0 : 1;
    shippedNudgeIsSlightlyLouderThanTheBlip();
    shippedNudgeDarkIsTheNudgeSound();
    oneNoteRendersAsBefore();
    notesStepCleanly();
    configuredCuesReachTheVoice();
    notesAreAWholeNumberFromOneToFour();
    closeCueIsDistinct();
    cancelLetsGo();
    noTwoCuesAreTheSame();
    shapedPartsRenderAsSaid();
    partsReadAsSaid();
    selectIsTheTabsBloop();
    sessionNewIsTheAhAlone();
    if (failures != 0) {
        std::fprintf(stderr, "ui_audio_cue_unit: %d failed\n", failures);
        return 1;
    }
    std::printf("ui_audio_cue_unit: ok\n");
    return 0;
}
