#include "ui_audio_cue.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace nexus {

std::uint32_t CueOverlap::fadeFrames(std::uint32_t rate) const {
    return std::max(1u, rate * fadeMs / 1000);
}

float CueOverlap::nextGain(float previous) const {
    return std::max(floorPercent / 100.f, previous * (repeatPercent / 100.f));
}

// The packed word: start Hz in bits 0-15, end Hz in 16-31, the duration in ms in 32-44, the notes less one in 45-46,
// synth in 47, the gain (in 65535ths) in 48-63.
std::uint64_t packCue(const Chirp& cue) {
    if (cue.gain <= 0) return 0;
    auto field = [](float value, std::uint64_t most) {
        return std::min<std::uint64_t>(most, std::uint64_t(std::max(0L, std::lround(value))));
    };
    const std::uint64_t notes = field(cue.notes, kChirpMostNotes);
    return field(cue.startHz, 65535) | (field(cue.endHz, 65535) << 16) | (field(cue.durationMs, 8191) << 32) |
        ((std::max<std::uint64_t>(notes, 1) - 1) << 45) | (std::uint64_t(cue.synth) << 47) |
        (std::max<std::uint64_t>(field(cue.gain * 65535, 65535), 1) << 48);
}

// The shape word: noise in bit 0, the attack in tenths of a millisecond in 1-10, the decay in ms in 11-22, the sweep in
// ms in 23-32, the gap in ms in 33-42. 0 for a part with no shape.
std::uint64_t packShape(const Chirp& part) {
    auto field = [](float value, std::uint64_t most) {
        return std::min<std::uint64_t>(most, std::uint64_t(std::max(0L, std::lround(value))));
    };
    return std::uint64_t(part.noise) | (field(part.attackMs * 10, 1023) << 1) | (field(part.decayMs, 4095) << 11) |
        (field(part.sweepMs, 1023) << 23) | (field(part.gapMs, 1023) << 33);
}

CueWords cueWords(const Chirp& cue) {
    CueWords out;
    auto add = [&](const Chirp& part) {
        const auto tone = packCue(part);
        if (tone == 0 || out.count == kChirpMostParts) return false;
        out.words[2 * out.count] = tone;
        out.words[2 * out.count + 1] = packShape(part);
        ++out.count;
        return true;
    };
    if (!add(cue)) return out;
    for (const auto& part : cue.then)
        if (!add(part)) break;
    return out;
}

CueTone unpackCue(std::uint64_t cue, std::uint32_t rate, std::uint64_t shape) {
    CueTone tone;
    tone.startHz = static_cast<double>(cue & 65535);
    tone.deltaHz = double((cue >> 16) & 65535) - tone.startHz;
    tone.length = std::max(1u, std::uint32_t((cue >> 32) & 8191) * rate / 1000);
    tone.notes = std::uint32_t((cue >> 45) & 3) + 1;
    tone.synth = ((cue >> 47) & 1) != 0;
    tone.gain = double(cue >> 48) / 65535;
    tone.noise = (shape & 1) != 0;
    tone.attack = std::uint32_t(((shape >> 1) & 1023) * rate / 10000);
    tone.decay = std::uint32_t(((shape >> 11) & 4095) * rate / 1000);
    tone.sweep = std::uint32_t(((shape >> 23) & 1023) * rate / 1000);
    tone.gap = std::uint32_t(((shape >> 33) & 1023) * rate / 1000);
    tone.length += tone.gap;
    if (tone.shaped()) tone.notes = 1;
    return tone;
}

namespace {
// Seeded white noise from the sample's place alone: the same samples every time, no state, no clock.
double noiseAt(std::uint32_t position) {
    std::uint32_t x = position * 2654435761u + 0x9e3779b9u;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return double(x) / 2147483647.5 - 1;
}
} // namespace

float cueSample(const CueTone& tone, std::uint32_t position, double& phase, std::uint32_t rate) {
    if (position < tone.gap) return 0;
    if (tone.shaped()) {
        const double s = double(position - tone.gap), body = double(tone.length - tone.gap);
        double hz = tone.startHz + tone.deltaHz * s / body;
        if (tone.sweep) hz = tone.startHz + tone.deltaHz * (1 - std::exp(-4 * s / tone.sweep));
        double amplitude = tone.attack ? std::min(1.0, s / tone.attack) : 1.0;
        if (tone.decay) amplitude *= std::exp(-6.907755 * std::max(0.0, s - tone.attack) / tone.decay);
        const double fade = rate / 1000.0, left = body - s;
        if (left < fade) amplitude *= std::max(0.0, left / fade);
        double wave = std::sin(phase);
        if (tone.noise)
            wave = noiseAt(position);
        else if (tone.synth)
            wave = 0.55 * wave + 0.25 * std::sin(phase * 1.501) + 0.14 * std::sin(phase * 2.008) + 0.06 * std::sin(phase * 3);
        phase += 2 * std::numbers::pi * hz / rate;
        return float(wave * amplitude * tone.gain);
    }
    position -= tone.gap;
    const std::uint32_t length = tone.length - tone.gap;
    const double t = double(position) / length;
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
    const auto words = cueWords(cue);
    std::vector<float> samples;
    for (int part = 0; part < words.count; ++part) {
        const auto tone = unpackCue(words.words[2 * part], rate, words.words[2 * part + 1]);
        double phase = 0;
        for (std::uint32_t i = 0; i < tone.length; ++i) samples.push_back(cueSample(tone, i, phase, rate));
    }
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
