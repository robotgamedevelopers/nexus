// Carried from v1.0.80 src/ui_audio.h.
// A single voice for short UI tones. Rapid navigation coalesces to the newest pending cue. Its worker runs the session
// (ui_audio_session.h): the output is opened on the first cue and kept open, a refusal drops only its cue, a lost
// output is let go.
//
// Two differences from v1's. What opens the output is given (UiAudioOpen), so that only the window role has a device
// and a test has a silent one; and the worker's turns are functions of their own, so that a voice made with `threaded`
// false starts no thread and a test (tests/ui_audio_steps.h) takes each turn itself, with its own time.
#pragma once

#include "app/window_audio/ui_audio_cue.h"
#include "app/window_audio/ui_audio_output.h"
#include "app/window_audio/ui_audio_session.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace nexus::app::window_audio {

class UiAudio {
public:
    explicit UiAudio(UiAudioOpen open, bool threaded = true) : open_(std::move(open)), threaded_(threaded) {}
    ~UiAudio();
    UiAudio(const UiAudio&) = delete;
    UiAudio& operator=(const UiAudio&) = delete;
    void play(const Chirp& cue);
    void setQuiet(bool quiet);

private:
    friend struct UiAudioSteps;     // tests/ui_audio_steps.h
    static void render(void* context, float* samples, std::uint32_t frames);
    // Where a test may step in, half way through the two places that share a slot: play writing one, a render reading one
    // (tests/ui_audio_walk.cpp). Null otherwise.
    void (*half_way_)(void* context, bool writing) = nullptr;
    void* half_way_context_ = nullptr;
    // Starts the cue of ticket `next`; false, and nothing changes, if its slot has been taken by a newer cue.
    bool start(std::uint64_t next);
    void run();
    // The worker's turns, in run's order. createOutput and output_.reset() are called without the lock, the rest with it.
    void createOutput();
    bool opened(double nowMs);              // whether an output is open now
    void handOver();
    bool look(bool timedOut, double nowMs); // false: let the output go
    void takeBack();
    void closed();
    void tell(std::unique_lock<std::mutex>& lock);

    UiAudioOpen open_;
    bool threaded_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    bool quitting_ = false;
    UiAudioSession session_;    // under mutex_
    // The worker's own: the output, whether it started, why it is let go, and the cue it never took.
    std::unique_ptr<UiAudioOutput> output_;
    bool started_ = false;
    UiAudioSession::Check why_ = UiAudioSession::Check::Drained;
    std::uint64_t untaken_ = 0;
    std::atomic<bool> idle_{true};
    // The session hands over a ticket, not a cue: a cue of several parts does not fit one word. Each ticket names one of
    // kSlots slots, written by play() (under mutex_) before the ticket is asked for, and read by the render callback when
    // it starts the cue. A slot is written again kSlots cues later: it holds its ticket (0 while it is being written),
    // and a render that finds another ticket there, before or after it reads the words, starts nothing, for a newer cue
    // is on its way (models/UiAudioSlots.tla).
    static constexpr std::uint64_t kSlots = 8;
    struct Slot {
        std::atomic<std::uint64_t> ticket{0};
        std::array<std::atomic<std::uint64_t>, 2 * kChirpMostParts> words{};
        std::atomic<int> count{0};
    };
    std::array<Slot, kSlots> slots_;
    std::uint64_t tickets_ = 0;      // under mutex_
    std::atomic<std::uint64_t> pending_{0}, renders_{0};
    std::uint32_t rate_ = 48000, channels_ = 2, position_ = 0, length_ = 0;
    CueTone tone_;      // the tone playing, on the render thread
    std::array<CueTone, kChirpMostParts> parts_;    // the cue's parts; tone_ is parts_[part_]
    int part_ = 0, partCount_ = 0;
    double phase_ = 0;
    // A cue cut by a new one fades out over a few milliseconds under it (never a click), and a cue that cuts in on
    // one still sounding is ducked, more for each repeat, so spammed presses never stack into a clip.
    CueTone fading_;
    std::uint32_t fadingPosition_ = 0, fadeLeft_ = 0, fadeLength_ = 1;
    double fadingPhase_ = 0;
    float duck_ = 1;
};

}  // namespace nexus::app::window_audio
