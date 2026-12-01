// A UI sound cue (the window's `sounds` entries, docs/policy.md) and how the UI voice (src/ui_audio.h) synthesises it.
// Pure: no device, no thread, no clock, no Prax, so that the unit tests (tests/window/test_ui_audio_cue.cpp) render a
// cue exactly as the voice plays it and measure it.
//
// A cue is a tone that glides from `startHz` to `endHz` over `durationMs`, at `gain` (0 to 1; 0 is silent). With
// `notes` of 2 to 4 it is that many equal notes instead of one glide, the pitch stepping evenly from `startHz` to
// `endHz` and each note struck afresh: a two-note chime, or a double tap when the two pitches are one (`sounds.nudge`,
// the empty Enter that interrupts a working AI). `synth` gives the tone a layered, bell-like timbre; a single-note synth
// cue also swells and fades rather than strikes (`sounds.startup`).
#pragma once

#include <cstdint>
#include <vector>

namespace nexus {

struct Chirp {
    float startHz = 440, endHz = 440, durationMs = 50, gain = 0;
    bool synth = false;
    float notes = 1;    // 1 to 4, a whole number
};

inline constexpr int kChirpMostNotes = 4;

// A cue as the voice's worker hands it to the render callback: one 64-bit word, so that it crosses threads in an
// atomic. 0 is none (a silent cue packs to 0).
std::uint64_t packCue(const Chirp& cue);

// A packed cue made ready to render at `rate` samples a second.
struct CueTone {
    double startHz = 0, deltaHz = 0, gain = 0;
    std::uint32_t length = 1;   // samples, at least 1
    std::uint32_t notes = 1;
    bool synth = false;
};
CueTone unpackCue(std::uint64_t cue, std::uint32_t rate);

// The tone's sample at `position` (0 to length - 1), advancing the oscillator's `phase` (0 at the tone's start).
float cueSample(const CueTone& tone, std::uint32_t position, double& phase, std::uint32_t rate);

// A whole cue, mono, as the voice plays it (through packCue, so with the voice's rounding).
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
