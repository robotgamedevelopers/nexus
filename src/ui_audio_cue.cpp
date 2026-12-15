#include "ui_audio_cue.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace nexus {

// The packed word: start Hz in bits 0-15, end Hz in 16-31, the duration in ms in 32-44, the notes less one in 45-46,
// synth in 47, the gain (in 65535ths) in 48-63.
std::uint64_t packCue(const Chirp& cue) {
    if (std::isnan(cue.gain) || cue.gain <= 0) return 0;
    auto field = [](float value, std::uint64_t most) -> std::uint64_t {
        if (std::isnan(value) || value <= 0) return 0;
        if (value >= static_cast<float>(most)) return most;
        return std::min<std::uint64_t>(most, static_cast<std::uint64_t>(std::max(0L, std::lround(value))));
    };
    const std::uint64_t notes = field(cue.notes, kChirpMostNotes);
    return field(cue.startHz, 65535) | (field(cue.endHz, 65535) << 16) | (field(cue.durationMs, 8191) << 32) |
        ((std::max<std::uint64_t>(notes, 1) - 1) << 45) | (std::uint64_t(cue.synth) << 47) |
        (std::max<std::uint64_t>(field(cue.gain * 65535, 65535), 1) << 48);
}

CueTone unpackCue(std::uint64_t cue, std::uint32_t rate) {
    CueTone tone;
    tone.startHz = static_cast<double>(cue & 65535);
    tone.deltaHz = double((cue >> 16) & 65535) - tone.startHz;
    const std::uint64_t samples = std::uint64_t((cue >> 32) & 8191) * rate / 1000;
    tone.length = static_cast<std::uint32_t>(
        std::clamp<std::uint64_t>(samples, 1u, std::numeric_limits<std::uint32_t>::max()));
    tone.notes = std::uint32_t((cue >> 45) & 3) + 1;
    tone.synth = ((cue >> 47) & 1) != 0;
    tone.gain = double(cue >> 48) / 65535;
    return tone;
}

float cueSample(const CueTone& tone, std::uint32_t position, double& phase, std::uint32_t rate) {
    if (rate == 0 || tone.length == 0) return 0.0f;
    const double t = double(position) / tone.length;
    double hz = tone.startHz + t * tone.deltaHz;
    // A strike: a fast rise over the first tenth, then a fall to nothing by the end.
    auto strike = [](double at) { return std::min(1.0, at * 10) * (1 - at) * (1 - at); };
    double amplitude = strike(t);
    if (tone.notes > 1) {
        // Equal notes, each struck afresh at its own pitch: the envelope is 0 at every note's start and end, so the
        // steps between them never click.
        const double at = t * tone.notes;
        const double note = std::min<double>(tone.notes - 1, std::floor(at));
        hz = tone.startHz + tone.deltaHz * note / (tone.notes - 1);
        amplitude = strike(at - note);
    }
    double wave = std::sin(phase);
    if (tone.synth) {
        wave = 0.55 * wave + 0.25 * std::sin(phase * 1.501) + 0.14 * std::sin(phase * 2.008) + 0.06 * std::sin(phase * 3);
        if (tone.notes == 1) {
            const double shape = std::sin(std::numbers::pi * t);
            amplitude = shape * shape;
        }
    }
    phase += 2 * std::numbers::pi * hz / rate;
    return float(wave * amplitude * tone.gain);
}

std::vector<float> renderCue(const Chirp& cue, std::uint32_t rate) {
    const auto packed = packCue(cue);
    if (packed == 0) return {};
    const auto tone = unpackCue(packed, rate);
    std::vector<float> samples(tone.length);
    double phase = 0;
    for (std::uint32_t i = 0; i < tone.length; ++i) samples[i] = cueSample(tone, i, phase, rate);
    return samples;
}

CueLevel cueLevel(const std::vector<float>& samples, std::uint32_t window) {
    CueLevel level;
    if (samples.empty()) return level;
    window = std::clamp<std::uint32_t>(window, 1, std::uint32_t(samples.size()));
    double sum = 0, run = 0, loudest = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const double s = samples[i];
        level.peak = std::max(level.peak, std::fabs(s));
        sum += s * s;
        run += s * s;
        if (i >= window) run -= double(samples[i - window]) * samples[i - window];
        if (i + 1 >= window) loudest = std::max(loudest, run);
    }
    level.rms = std::sqrt(sum / double(samples.size()));
    level.loudest = std::sqrt(std::max(0.0, loudest) / window);
    return level;
}

double cueDecibels(double amplitude) {
    return amplitude > 0 ? 20 * std::log10(amplitude) : -INFINITY;
}

} // namespace nexus
