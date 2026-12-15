// The UI voice's cues (src/ui_audio_cue.h), rendered as the window plays them and measured: no device, no real time, no
// socket. The shipped nudge (policy/rules/config.json sounds.nudge, the empty Enter that interrupts a working AI; Glenn,
// 2026-12-01: "a new sound, slightly louder") is its own sound, a few decibels above the send blip it replaces there;
// a one-note cue renders exactly as the voice rendered every cue before notes; and the notes step cleanly.
#include <cmath>
#include <limits>
#include <cstdlib>
#include <cstdio>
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
void invalidInputsStayBounded() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CHECK(packCue(Chirp{440, 440, 50, nan, false, 1}) == 0);
    CHECK(packCue(Chirp{440, 440, 50, -0.5f, false, 1}) == 0);
    const std::uint64_t big = packCue(Chirp{1e30f, inf, 1e30f, 2.0f, false, 99.0f});
    CHECK(big != 0);
    const CueTone maxTone = unpackCue(big, 48000);
    CHECK(maxTone.startHz == 65535 && maxTone.deltaHz == 0 && maxTone.notes == 4 && maxTone.gain == 1.0);
    const CueTone highRate = unpackCue(packCue(Chirp{440, 440, 8000, 0.5f, false, 1}), 1000000u);
    CHECK(highRate.length == 8000000u);
    double phase = 0;
    CHECK(cueSample(maxTone, 0, phase, 0) == 0.0f && std::isfinite(phase));
}
} // namespace

int main() {
    shippedNudgeIsSlightlyLouderThanTheBlip();
    shippedNudgeDarkIsTheNudgeSound();
    oneNoteRendersAsBefore();
    notesStepCleanly();
    notesAreAWholeNumberFromOneToFour();
    invalidInputsStayBounded();
    if (failures != 0) {
        std::fprintf(stderr, "ui_audio_cue_unit: %d failed\n", failures);
        return 1;
    }
    std::printf("ui_audio_cue_unit: ok\n");
    return 0;
}
