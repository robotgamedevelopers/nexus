// Reads tests/fixtures/window-sounds: every sound v1.0.80 ships, its numbers and the samples v1.0.80's own code rendered
// (record.py there says how it was made).
#pragma once

#include "app/window_audio/ui_audio_cue.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace nexus::app::window_audio::sound_fixture {

struct Cue {
    std::string name;
    Chirp chirp;
    std::vector<float> samples;     // 48 kHz, mono
};

// cues.tsv, a line a cue: its name, its count of samples, then a field a part: "from_hz to_hz duration_ms gain synth
// notes attack_ms decay_ms sweep_ms gap_ms noise". samples.f32: the cues' samples in that order, little-endian floats.
// Empty when anything does not read.
inline std::vector<Cue> load(const std::string& dir) {
    std::ifstream bytes_in(dir + "/samples.f32", std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(bytes_in), std::istreambuf_iterator<char>()};
    std::ifstream in(dir + "/cues.tsv");
    std::vector<Cue> cues;
    std::string line;
    std::size_t at = 0;
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        Cue cue;
        std::string count, part;
        std::getline(fields, cue.name, '\t');
        std::getline(fields, count, '\t');
        std::vector<Chirp> parts;
        while (std::getline(fields, part, '\t')) {
            std::istringstream n(part);
            Chirp c;
            if (!(n >> c.startHz >> c.endHz >> c.durationMs >> c.gain >> c.synth >> c.notes >> c.attackMs >> c.decayMs >>
                  c.sweepMs >> c.gapMs >> c.noise)) return {};
            parts.push_back(c);
        }
        if (parts.empty()) return {};
        cue.chirp = parts.front();
        cue.chirp.then.assign(parts.begin() + 1, parts.end());
        cue.samples.resize(static_cast<std::size_t>(std::stoul(count)));
        const std::size_t size = cue.samples.size() * sizeof(float);
        if (at + size > bytes.size()) return {};
        if (size != 0) std::memcpy(cue.samples.data(), bytes.data() + at, size);
        at += size;
        cues.push_back(std::move(cue));
    }
    if (at != bytes.size()) return {};
    return cues;
}

// Equal but for the last bits of the platform's own sine and exponential: 1e-7 of full scale (-140 dB).
inline bool same(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (!(std::fabs(a[i] - b[i]) <= 1e-7f)) return false;
    return true;
}

}  // namespace nexus::app::window_audio::sound_fixture
