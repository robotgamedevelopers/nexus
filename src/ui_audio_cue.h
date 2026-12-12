// A UI sound cue (the window's `sounds` entries, docs/policy.md) and how the UI voice (src/ui_audio.h) synthesises it.
// Pure: no device, no thread, no clock, no Prax, so that the unit tests (tests/window/test_ui_audio_cue.cpp) render a
// cue exactly as the voice plays it and measure it.
//
// A cue is a tone that glides from `startHz` to `endHz` over `durationMs`, at `gain` (0 to 1; 0 is silent). With
// `notes` of 2 to 4 it is that many equal notes instead of one glide, the pitch stepping evenly from `startHz` to
// `endHz` and each note struck afresh: a two-note chime, or a double tap when the two pitches are one (`sounds.nudge`,
// the empty Enter that interrupts a working AI). `synth` gives the tone a layered, bell-like timbre; a single-note synth
// cue also swells and fades rather than strikes (`sounds.startup`).
//
// A shaped part (any of `attackMs`, `decayMs`, `sweepMs` or `noise` set; one note) has its own envelope: a linear rise
// over `attackMs`, then an exponential fall that reaches -60 dB `decayMs` after it, and a 1 ms fade at its end so it never
// clicks off; with `sweepMs` its pitch falls or rises from `startHz` towards `endHz` exponentially, nearly there by
// `sweepMs` (a drum's kick), and holds; with `noise` it is a seeded white noise, the same samples every time (a tick).
// `gapMs` is silence before a part. `then` holds the parts that follow the first, played in order as one cue (Glenn,
// 2026-12-04: "chick-oom", "oom is like a light low drum kick"; "chick-ah", "ah is up").
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace nexus {

// One atomic word per ticket, so a live edit never mixes two profiles within a transition.
struct CueOverlap {
    std::uint32_t fadeMs, repeatPercent, floorPercent;
    std::uint32_t pack() const { return fadeMs | (repeatPercent << 8) | (floorPercent << 16); }
    static CueOverlap unpack(std::uint32_t word) { return {word & 255, (word >> 8) & 255, (word >> 16) & 255}; }
    std::uint32_t fadeFrames(std::uint32_t rate) const;
    float nextGain(float previous) const;
};

struct Chirp {
    float startHz = 440, endHz = 440, durationMs = 50, gain = 0;
    bool synth = false;
    float notes = 1;    // 1 to 4, a whole number
    float attackMs = 0, decayMs = 0, sweepMs = 0, gapMs = 0;
    bool noise = false;
    std::vector<Chirp> then{};  // at most kChirpMostParts - 1, none of them with a `then` of its own
};

inline constexpr int kChirpMostNotes = 4;
inline constexpr int kChirpMostParts = 4;

// A cue as the voice's worker hands it to the render callback: one 64-bit word, so that it crosses threads in an
// atomic. 0 is none (a silent cue packs to 0). It packs the first part's tone alone; packShape packs a part's shape (its
// attack, decay, sweep, gap and noise: 0 for a part with none, as every cue before shapes), and cueWords every part.
std::uint64_t packCue(const Chirp& cue);
std::uint64_t packShape(const Chirp& part);
// Every part of a cue, each as its two words (packCue, packShape), in order; `count` parts. A cue whose first part is
// silent has none.
struct CueWords {
    std::array<std::uint64_t, 2 * kChirpMostParts> words{};
    int count = 0;
};
CueWords cueWords(const Chirp& cue);

// A packed cue made ready to render at `rate` samples a second.
struct CueTone {
    double startHz = 0, deltaHz = 0, gain = 0;
    std::uint32_t length = 1;   // samples, at least 1, the gap included
    std::uint32_t notes = 1;
    bool synth = false;
    // Its shape (packShape), in samples: silence first, the rise, the fall to -60 dB, the sweep; and noise.
    std::uint32_t gap = 0, attack = 0, decay = 0, sweep = 0;
    bool noise = false;
    bool shaped() const { return attack || decay || sweep || noise; }
};
CueTone unpackCue(std::uint64_t cue, std::uint32_t rate, std::uint64_t shape = 0);

// The tone's sample at `position` (0 to length - 1), advancing the oscillator's `phase` (0 at the tone's start).
float cueSample(const CueTone& tone, std::uint32_t position, double& phase, std::uint32_t rate);

// A whole cue, mono, as the voice plays it, every part in order (through cueWords, so with the voice's rounding).
std::vector<float> renderCue(const Chirp& cue, std::uint32_t rate);

// The level of rendered samples: the peak; the root mean square over all of them; and the loudest root mean square
// over any window of samples in a row (all of them when there are fewer), which stands for how loud a short cue sounds
// whatever its length (kCueLoudnessMs). In decibels relative to full scale by cueDecibels.
struct CueLevel {
    double peak = 0, rms = 0, loudest = 0;
};
inline constexpr std::uint32_t kCueLoudnessMs = 50;
CueLevel cueLevel(const std::vector<float>& samples, std::uint32_t window);
double cueDecibels(double amplitude);

} // namespace nexus
