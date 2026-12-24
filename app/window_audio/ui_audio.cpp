// Carried from v1.0.80 src/ui_audio.cpp.
#include "app/window_audio/ui_audio.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace nexus::app::window_audio {
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

UiAudio::~UiAudio() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quitting_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
    output_.reset();    // before the state its render reads
}

void UiAudio::setQuiet(bool quiet) {
    std::lock_guard<std::mutex> lock(mutex_);
    session_.setQuiet(quiet);
    wake_.notify_one();
}

void UiAudio::play(const Chirp& cue) {
    if (cue.gain <= 0 || !open_) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (session_.quiet()) return;
    const auto words = cueWords(cue);
    if (words.count == 0) return;
    const std::uint64_t ticket = ++tickets_;
    Slot& slot = slots_[ticket % kSlots];
    slot.ticket.store(0);
    for (std::size_t i = 0; i < 2 * static_cast<std::size_t>(words.count); ++i) {
        slot.words[i].store(words.words[i]);
        if (i == 0 && half_way_ != nullptr) half_way_(half_way_context_, true);
    }
    slot.count.store(words.count);
    slot.ticket.store(ticket);
    session_.request(ticket);
    if (threaded_ && !worker_.joinable()) worker_ = std::thread([this] { run(); });
    wake_.notify_one();
}

// One line to the window's log per change the session reports, never one per cue. Written on the worker's thread
// without the lock, so that a play() on the frame's thread never waits on the log's write.
void UiAudio::tell(std::unique_lock<std::mutex>& lock) {
    const auto note = session_.note();
    if (note == UiAudioSession::Note::None) return;
    lock.unlock();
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
    lock.lock();
}

// A fresh output, on whatever device is the default now. Playback only (ui_audio_output.h).
void UiAudio::createOutput() {
    started_ = false;
    output_ = open_({48000, 2});
    if (!output_) return;
    const auto format = output_->format();
    rate_ = format.sampleRate;
    channels_ = format.channels;
    position_ = length_ = fadeLeft_ = 0;
    part_ = partCount_ = 0;
    idle_.store(true);
    pending_.store(0);
    renders_.store(0);
    started_ = output_->start(render, this);
}

bool UiAudio::opened(double nowMs) {
    why_ = UiAudioSession::Check::Drained;
    untaken_ = 0;
    session_.opened(started_, nowMs);
    return started_;
}

void UiAudio::handOver() {
    if (const auto cue = session_.take()) pending_.store(cue);
}

// The output stays open once a cue has drained, so every press sounds at once: opening a device takes longer than a
// press can wait. It is let go only when the voice goes quiet or the output is lost (a device change), and opens again
// on the next cue.
bool UiAudio::look(bool timedOut, double nowMs) {
    why_ = session_.check(renders_.load(), !idle_.load() || pending_.load() != 0, timedOut, nowMs);
    return why_ == UiAudioSession::Check::Keep || why_ == UiAudioSession::Check::Drained;
}

void UiAudio::takeBack() { untaken_ = pending_.exchange(0); }

void UiAudio::closed() {
    if (started_) session_.closed(why_, untaken_);
    started_ = false;
    untaken_ = 0;
}

void UiAudio::run() {
    using namespace std::chrono_literals;
    const auto now = [] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    std::unique_lock<std::mutex> lock(mutex_);
    while (!quitting_) {
        wake_.wait(lock, [&] { return quitting_ || session_.wantsOpen(); });
        if (quitting_) break;
        lock.unlock();
        createOutput();
        lock.lock();
        const bool open = opened(now());
        tell(lock);
        while (open && !quitting_) {
            handOver();
            const bool woke = wake_.wait_for(lock, 150ms, [&] {
                return quitting_ || session_.quiet() || session_.waiting();
            });
            if (quitting_ || !look(!woke, now())) break;
        }
        takeBack();
        lock.unlock();
        output_.reset();
        lock.lock();
        closed();
        tell(lock);
    }
}

bool UiAudio::start(std::uint64_t next) {
    const Slot& slot = slots_[next % kSlots];
    if (slot.ticket.load() != next) return false;
    const auto count = static_cast<std::size_t>(std::clamp(slot.count.load(), 1, kChirpMostParts));
    std::array<std::uint64_t, 2 * kChirpMostParts> words{};
    for (std::size_t i = 0; i < 2 * count; ++i) {
        words[i] = slot.words[i].load();
        if (i == 0 && half_way_ != nullptr) half_way_(half_way_context_, false);
    }
    if (slot.ticket.load() != next) return false;
    const bool sounding = position_ < length_;
    if (sounding) {
        // The one playing fades out under the new one, 5 ms, from where it is.
        fading_ = tone_;
        fadingPosition_ = position_;
        fadingPhase_ = phase_;
        fadeLength_ = fadeLeft_ = std::max<std::uint32_t>(1, rate_ / 200);
    }
    duck_ = sounding ? std::max(0.35f, duck_ * 0.7f) : 1.0f;
    idle_.store(false);
    partCount_ = static_cast<int>(count);
    for (std::size_t p = 0; p < count; ++p) parts_[p] = unpackCue(words[2 * p], rate_, words[2 * p + 1]);
    part_ = 0;
    tone_ = parts_[0];
    length_ = tone_.length;
    position_ = 0;
    phase_ = 0;
    return true;
}

void UiAudio::render(void* context, float* samples, std::uint32_t frames) {
    auto& voice = *static_cast<UiAudio*>(context);
    voice.renders_.fetch_add(1, std::memory_order_relaxed);  // the session's sign that the output is alive
    // A new cue starts now, never waiting for the last press's sound to end.
    if (const std::uint64_t next = voice.pending_.exchange(0)) (void)voice.start(next);
    for (std::uint32_t i = 0; i < frames; ++i) {
        // The cue's next part follows the last at once, its own gap first (CueTone::gap).
        if (voice.position_ == voice.length_ && voice.part_ + 1 < voice.partCount_) {
            voice.tone_ = voice.parts_[static_cast<std::size_t>(++voice.part_)];
            voice.length_ = voice.tone_.length;
            voice.position_ = 0;
            voice.phase_ = 0;
        }
        if (voice.position_ == voice.length_ && voice.fadeLeft_ == 0) {
            const std::uint64_t next = voice.pending_.exchange(0);
            if (!next || !voice.start(next)) {
                std::fill_n(samples, static_cast<std::size_t>(frames - i) * voice.channels_, 0.f);
                voice.idle_.store(true);
                return;
            }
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

}  // namespace nexus::app::window_audio
