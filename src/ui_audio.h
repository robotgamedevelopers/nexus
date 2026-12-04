#pragma once

#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <mutex>
#include <thread>
#include "ui_audio_cue.h"
#include "ui_audio_output.h"
#include "ui_audio_session.h"

namespace nexus {

// A single voice for short UI tones. Rapid navigation coalesces to the newest pending cue. Its worker runs the session
// (src/ui_audio_session.h): an output opened per burst, a refusal dropping only its cue, a lost output let go.
class UiAudio {
public:
    ~UiAudio();
    void play(const Chirp& cue);
    void setQuiet(bool quiet);
private:
    static void render(void* context, float* samples, uint32_t frames);
    void run();
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    bool quitting_ = false;
    UiAudioSession session_;    // under mutex_
    std::atomic<bool> idle_{true};
    std::atomic<uint64_t> pending_{0}, renders_{0};
    uint32_t rate_ = 48000, channels_ = 2, position_ = 0, length_ = 0;
    CueTone tone_;      // the tone playing, on the render thread (src/ui_audio_cue.h)
    double phase_ = 0;
    // A cue cut by a new one fades out over a few milliseconds under it (never a click), and a cue that cuts in on
    // one still sounding is ducked, more for each repeat, so spammed presses never stack into a clip (Glenn,
    // 2026-12-02: "If i keep spamming enter, i get stacking sounds, which clip" / "(crackjling)").
    CueTone fading_;
    uint32_t fadingPosition_ = 0, fadeLeft_ = 0, fadeLength_ = 1;
    double fadingPhase_ = 0;
    float duck_ = 1;
};
}
