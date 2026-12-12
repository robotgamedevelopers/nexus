#pragma once

#include <array>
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
    void play(const Chirp& cue, CueOverlap overlap);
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
    // The session hands over a ticket, not a cue: a cue of several parts does not fit one word. Each ticket names one of
    // kSlots slots, written by play() (under mutex_) before the ticket is asked for, and read by the render callback when
    // it starts the cue: a slot is written again only after kSlots newer cues, long after its cue was taken.
    static constexpr int kSlots = 8;
    struct Slot {
        std::array<std::atomic<uint64_t>, 2 * kChirpMostParts> words{};
        std::atomic<int> count{0};
        std::atomic<uint32_t> overlap{0};
    };
    std::array<Slot, kSlots> slots_;
    uint64_t tickets_ = 0;      // under mutex_
    std::atomic<uint64_t> pending_{0}, renders_{0};
    uint32_t rate_ = 48000, channels_ = 2, position_ = 0, length_ = 0;
    CueTone tone_;      // the tone playing, on the render thread (src/ui_audio_cue.h)
    std::array<CueTone, kChirpMostParts> parts_;    // the cue's parts; tone_ is parts_[part_]
    int part_ = 0, partCount_ = 0;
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
