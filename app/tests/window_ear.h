// What a window's silent output played, held against the sounds v1.0.80's own code rendered (tests/fixtures/window-sounds).
#pragma once

#include "app/engine/engine.h"
#include "app/engine/window_sounds.h"
#include "app/window_audio/tests/sound_fixture.h"
#include "app/window_audio/tests/ui_audio_steps.h"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::test {

namespace wa = nexus::app::window_audio;

inline void need(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

// What the window's output played since the last ask.
class Ear {
public:
    Ear(engine::UnifiedWindowEngine& window, std::shared_ptr<wa::Tape> tape, const std::vector<wa::sound_fixture::Cue>& v1)
        : steps_{window.sounds().voice()}, tape_(std::move(tape)), v1_(v1), asked_(steps_.tickets()) {}

    // One cue, v1's `name`; "" for silence: no cue was asked for at all.
    void hears(const std::string& name, const std::string& why) {
        need(steps_.tickets() == asked_ + (name.empty() ? 0u : 1u),
             why + ": " + std::to_string(steps_.tickets() - asked_) + " cues, not " + (name.empty() ? "none" : "one"));
        asked_ = steps_.tickets();
        if (name.empty()) return;
        const auto cue = std::find_if(v1_.begin(), v1_.end(), [&](const auto& c) { return c.name == name; });
        need(cue != v1_.end(), "the fixture has " + name);
        need(plays() == cue->samples, why + ": it is not v1's " + name);
    }
    // The samples of the one cue asked for, without the silence after it.
    std::vector<float> plays() {
        steps_.press(0);
        auto heard = tape_->frames(48000);
        need(!steps_.sounding(), "a cue is over in a second");
        while (!heard.empty() && heard.back() == 0) heard.pop_back();
        // A cue ends in silence of its own: as many samples as v1's cue of that length has.
        for (const auto& cue : v1_) {
            if (cue.samples.size() < heard.size()) continue;
            auto padded = heard;
            padded.resize(cue.samples.size());
            if (wa::sound_fixture::same(padded, cue.samples)) return cue.samples;
        }
        return heard;
    }
    // What one press plays: nothing asked for, and a cue with no gain, are both silence.
    std::vector<float> since() {
        if (steps_.tickets() == asked_) return {};
        from_here();
        auto heard = plays();
        if (std::all_of(heard.begin(), heard.end(), [](float s) { return s == 0; })) heard.clear();
        return heard;
    }
    void from_here() { asked_ = steps_.tickets(); }
    void skip() {
        from_here();
        (void)plays();
    }

private:
    wa::UiAudioSteps steps_;
    std::shared_ptr<wa::Tape> tape_;
    const std::vector<wa::sound_fixture::Cue>& v1_;
    std::uint64_t asked_;
};

}  // namespace nexus::app::test
