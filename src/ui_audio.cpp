#include "ui_audio.h"
#include "window_app.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace nexus {
static_assert(std::atomic<uint64_t>::is_always_lock_free);

UiAudio::~UiAudio() {
    {
        std::lock_guard lock(mutex_);
        quitting_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void UiAudio::setQuiet(bool quiet) {
    std::lock_guard lock(mutex_);
    session_.setQuiet(quiet);
    wake_.notify_one();
}

// NEXUS_SILENT=1 (ui_audio_output.h uiAudioSilenced): a test, screenshot, mock or bench run, which plays nothing and
// never starts the worker. The output's open is gated by the same switch (run), so no cue reaches a device either way.
static const char* silentValue() {
    return std::getenv(kUiAudioSilentVariable);
}

void UiAudio::play(const Chirp& cue, CueOverlap overlap) {
    if (cue.gain <= 0 || uiAudioSilenced(silentValue())) return;
    std::lock_guard lock(mutex_);
    if (session_.quiet()) return;
    const auto words = cueWords(cue);
    if (words.count == 0) return;
    const uint64_t ticket = ++tickets_;
    Slot& slot = slots_[ticket % kSlots];
    for (int i = 0; i < 2 * words.count; ++i) slot.words[i].store(words.words[i]);
    slot.count.store(words.count);
    slot.overlap.store(overlap.pack());
    session_.request(ticket);
    if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
    wake_.notify_one();
}

// One line to nexus.log (stderr there) per change the session reports, never one per cue. Called on the worker's thread
// without the lock, so that a play() on the frame's thread never waits on the log's write.
static void report(UiAudioSession::Note note) {
    switch (note) {
    case UiAudioSession::Note::Refused:
        std::fprintf(stderr, "nexus: ui audio: the output (%s) did not start; cues are dropped until it does\n",
                     uiAudioOutputBackend());
        break;
    case UiAudioSession::Note::Recovered:
        std::fprintf(stderr, "nexus: ui audio: the output starts again\n");
        break;
    case UiAudioSession::Note::Lost:
        std::fprintf(stderr, "nexus: ui audio: the output stopped rendering mid-burst; opening it again\n");
        break;
    case UiAudioSession::Note::None:
        break;
    }
}

void UiAudio::run() {
    using namespace std::chrono_literals;
    const auto now = [] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    std::unique_lock lock(mutex_);
    while (!quitting_) {
        wake_.wait(lock, [&] { return quitting_ || session_.wantsOpen(); });
        if (quitting_) break;
        lock.unlock();
        // A fresh output for each burst, on whatever device is the default now. Playback only (src/ui_audio_output.h).
        auto output = openGatedUiAudioOutput({48000, 2}, silentValue(), openUiAudioOutput);
        bool started = false;
        if (output) {
            const auto format = output->format();
            rate_ = format.sampleRate;
            channels_ = format.channels;
            position_ = length_ = 0;
            idle_.store(true);
            pending_.store(0);
            renders_.store(0);
            started = output->start(render, this);
        }
        lock.lock();
        session_.opened(started, now());
        if (const auto note = session_.note(); note != UiAudioSession::Note::None) {
            lock.unlock();
            report(note);
            lock.lock();
        }
        auto why = UiAudioSession::Check::Drained;
        // The output stays open, so every press sounds at once: opening a device takes longer than a press can wait
        // (Glenn, 2026-12-02: "keep the stuff open." / "don't close it every time you play a sound. dumb."). It closes
        // only when it goes quiet or is lost (a device change), and opens again on the next cue.
        while (started && !quitting_) {
            if (const auto cue = session_.take()) pending_.store(cue);
            const bool woke = wake_.wait_for(lock, 150ms, [&] { return quitting_ || session_.quiet() || session_.waiting(); });
            if (quitting_) break;
            why = session_.check(renders_.load(), !idle_.load() || pending_.load(), !woke, now());
            if (why == UiAudioSession::Check::Drained) continue;   // kept open (Glenn: "keep the stuff open.")
            if (why != UiAudioSession::Check::Keep) break;
        }
        const uint64_t untaken = pending_.exchange(0);
        lock.unlock();
        output.reset();
        lock.lock();
        if (started) session_.closed(why, untaken);
        if (const auto note = session_.note(); note != UiAudioSession::Note::None) {
            lock.unlock();
            report(note);
            lock.lock();
        }
    }
}

void UiAudio::render(void* context, float* samples, uint32_t frames) {
    auto& voice = *static_cast<UiAudio*>(context);
    voice.renders_.fetch_add(1, std::memory_order_relaxed);  // the session's sign that the output is alive
    const auto start = [&](uint64_t next) {
        const Slot& slot = voice.slots_[next % kSlots];
        const auto overlap = CueOverlap::unpack(slot.overlap.load());
        const bool sounding = voice.position_ < voice.length_;
        if (sounding) {
            // The one playing fades out under the new one, from where it is.
            voice.fading_ = voice.tone_;
            voice.fadingPosition_ = voice.position_;
            voice.fadingPhase_ = voice.phase_;
            voice.fadeLength_ = voice.fadeLeft_ = overlap.fadeFrames(voice.rate_);
        }
        voice.duck_ = sounding ? overlap.nextGain(voice.duck_) : 1.0f;
        voice.idle_.store(false);
        voice.partCount_ = std::clamp(slot.count.load(), 1, kChirpMostParts);
        for (int p = 0; p < voice.partCount_; ++p)
            voice.parts_[p] = unpackCue(slot.words[2 * p].load(), voice.rate_, slot.words[2 * p + 1].load());
        voice.part_ = 0;
        voice.tone_ = voice.parts_[0];
        voice.length_ = voice.tone_.length;
        voice.position_ = 0;
        voice.phase_ = 0;
    };
    // A new cue starts now, never waiting for the last press's sound to end.
    if (const uint64_t next = voice.pending_.exchange(0)) start(next);
    for (uint32_t i = 0; i < frames; ++i) {
        // The cue's next part follows the last at once, its own gap first (CueTone::gap).
        if (voice.position_ == voice.length_ && voice.part_ + 1 < voice.partCount_) {
            voice.tone_ = voice.parts_[++voice.part_];
            voice.length_ = voice.tone_.length;
            voice.position_ = 0;
            voice.phase_ = 0;
        }
        if (voice.position_ == voice.length_ && voice.fadeLeft_ == 0) {
            const uint64_t next = voice.pending_.exchange(0);
            if (!next) {
                std::fill_n(samples, (frames - i) * voice.channels_, 0.f);
                voice.idle_.store(true);
                return;
            }
            start(next);
        }
        float value = 0;
        if (voice.position_ < voice.length_)
            value = voice.duck_ * cueSample(voice.tone_, voice.position_++, voice.phase_, voice.rate_);
        if (voice.fadeLeft_ > 0) {
            const float gain = float(voice.fadeLeft_--) / float(voice.fadeLength_);
            if (voice.fadingPosition_ < voice.fading_.length)
                value += gain * cueSample(voice.fading_, voice.fadingPosition_++, voice.fadingPhase_, voice.rate_);
        }
        value = std::clamp(value, -1.0f, 1.0f);
        std::fill_n(samples, voice.channels_, value);
        samples += voice.channels_;
    }
}
}
