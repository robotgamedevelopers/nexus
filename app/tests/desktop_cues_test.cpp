#include "terminal_audio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "desktop cues: %s\n", message);
        std::exit(EXIT_FAILURE);
    }
}
void test_mixer() {
    using namespace nexus::app::window;
    CueMixer mixer;
    auto submit = [&](float value) {
        SynthesizedCue pcm;
        pcm.samples.assign(1000, value);
        pcm.peak_abs = std::abs(value);
        mixer.submit(pcm);
    };
    std::array<float, 600> stereo{};
    auto render = [&] {
        stereo.fill(2.0f);
        mixer.render(stereo.data(), stereo.size() / 2);
        for (std::size_t i = 0; i < stereo.size(); i += 2) {
            require(stereo[i] == stereo[i + 1] && std::abs(stereo[i]) <= 1.0f,
                    "expected bounded dual-mono output");
        }
    };
    submit(-0.5f);
    submit(0.5f);
    render();
    require(stereo.back() == 0.5f, "pending replacement triggered ducking or played stale cue");
    for (float gain : {0.7f, 0.49f, 0.35f, 0.35f}) {
        submit(0.5f);
        render();
        const float target = 0.5f * gain;
        require(stereo[0] > stereo[240] && stereo[240] > target,
                "interrupted voice did not fade over the new cue");
        require(std::abs(stereo[480] - target) < 0.0001f &&
                    std::abs(stereo.back() - target) < 0.0001f,
                "wrong burst gain after 240-frame fade");
    }
    require(mixer.busy(), "active cue reported idle");
    render();
    render();
    render();
    require(!mixer.busy() && stereo.back() == 0.0f, "mixer failed to drain");
    submit(-0.5f);
    render();
    require(stereo.back() == -0.5f, "burst gain persisted after idle");
    submit(0.5f);
    mixer.clear();
    render();
    require(!mixer.busy() && std::all_of(stereo.begin(), stereo.end(), [](float v) { return v == 0; }),
            "clear leaked active or pending audio");
    submit(2.0f);
    render();
    require(stereo.back() == 1.0f, "overdriven signal did not clamp");
    submit(-0.25f);
    mixer.discard_playing();
    render();
    require(stereo.front() == -0.25f && stereo.back() == -0.25f, "retry leaked the lost device's voice");
}
}  // namespace

int main() {
    using namespace nexus::app::window;
    bool quiet = false;
    std::vector<float> peaks;
    UiAudioEngine audio;
    audio.set_conversation_quiet([&] { return quiet; });
    audio.set_sink([&](CueSlot slot, const SynthesizedCue& pcm) {
        require(slot == CueSlot::Tab, "unexpected cue reached the sink");
        float peak = 0.0f;
        for (float sample : pcm.samples) {
            require(std::isfinite(sample), "nonfinite PCM");
            peak = std::max(peak, std::abs(sample));
        }
        require(peak > 0.0f, "silent PCM reached the sink");
        peaks.push_back(peak);
    });

    require(audio.play(CueSlot::Tab, true, 1.0), "initial tab cue failed");
    quiet = true;
    require(!audio.play(CueSlot::Tab, true, 2.0), "first cue on quiet tab leaked");
    audio.set_muted(true);
    quiet = false;
    require(!audio.play(CueSlot::Tab, true, 2.01), "tab change bypassed global mute");
    audio.set_muted(false);
    require(!audio.play(CueSlot::Tab, false, 2.02), "unmuting bypassed lock");
    require(audio.suppressed_count() == 3 && peaks.size() == 1, "blocked cues miscounted");

    auto silent = default_cue_for(CueSlot::Send);
    silent.gain = 0.0f;
    audio.set_slot(CueSlot::Send, silent);
    require(!audio.play(CueSlot::Send, true, 2.03), "zero gain played");
    silent = default_cue_for(CueSlot::Send);
    silent.duration_ms = 0.0f;
    audio.set_slot(CueSlot::Send, silent);
    require(!audio.play(CueSlot::Send, true, 2.04), "zero duration played");

    const auto invalid = static_cast<CueSlot>(255);
    audio.set_slot(invalid, default_cue_for(CueSlot::Send));
    const auto suppressed = audio.suppressed_count();
    require(!audio.play(invalid, true, 2.05), "invalid slot played");
    require(audio.suppressed_count() == suppressed + 1 && audio.played_count() == 1,
            "invalid slot should count as one suppressed attempt");

    require(audio.play(CueSlot::Tab, true, 2.055), "restored tab cue failed");
    require(audio.play(CueSlot::Tab, true, 2.065), "rapid cue dropped");
    require(audio.play(CueSlot::Tab, true, 2.2), "recovery cue dropped");
    require(peaks.size() == 4 && audio.played_count() == 4, "sink and playback counts disagree");
    require(peaks[1] == peaks[0], "blocked attempts ducked the next audible cue");
    require(peaks[2] == peaks[1] && peaks[3] == peaks[0], "engine applied ducking before mixing");
    test_mixer();
}
