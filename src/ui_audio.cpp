#include "ui_audio.h"
#include "window_app.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <numbers>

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

void UiAudio::play(const Chirp& cue) { request(cue, false); }

void UiAudio::playStartup(const Chirp& cue) { request(cue, true); }

void UiAudio::request(const Chirp& cue, bool startup) {
    std::lock_guard lock(mutex_);
    // The startup cue's one chance is spent by its first call, silent or quiet as that is.
    auto field = [](float value) { return uint64_t(std::lround(value)); };
    const uint64_t encoded = cue.gain <= 0 ? 0 : field(cue.startHz) | (field(cue.endHz) << 16) |
        (field(cue.durationMs) << 32) | (uint64_t(cue.synth) << 47) | (field(cue.gain * 65535) << 48);
    if (startup) {
        if (!session_.requestStartup(encoded)) return;
    } else {
        session_.request(encoded);
    }
    if (!session_.waiting()) return;   // nothing queued: a silent cue, quiet, or the startup cue's second ask
    if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
    wake_.notify_one();
}

// One line to nexus.log (stderr there) per change the session reports, never one per cue. Called on the worker's thread
// without the lock, so that a play() on the frame's thread never waits on the log's write.
static void report(UiAudioSession::Note note) {
    switch (note) {
    case UiAudioSession::Note::Refused:
        std::fprintf(stderr, "nexus: ui audio: the output did not start; cues are dropped until it does\n");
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
        auto output = openUiAudioOutput({48000, 2});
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
        session_.opened(started, renders_.load(), now());
        if (const auto note = session_.note(); note != UiAudioSession::Note::None) {
            lock.unlock();
            report(note);
            lock.lock();
        }
        auto why = UiAudioSession::Check::Drained;
        while (started && !quitting_) {
            if (const auto cue = session_.take()) pending_.store(cue);
            const bool woke = wake_.wait_for(lock, 150ms, [&] { return quitting_ || session_.quiet() || session_.waiting(); });
            if (quitting_) break;
            why = session_.check(renders_.load(), !idle_.load() || pending_.load(), !woke, now());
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
    for (uint32_t i = 0; i < frames; ++i) {
        if (voice.position_ == voice.length_) {
            const uint64_t next = voice.pending_.exchange(0);
            if (!next) {
                std::fill_n(samples, (frames - i) * voice.channels_, 0.f);
                voice.idle_.store(true);
                return;
            }
            voice.idle_.store(false);
            voice.start_ = static_cast<double>(next & 65535);
            voice.delta_ = double((next >> 16) & 65535) - voice.start_;
            voice.synth_ = ((next >> 47) & 1) != 0;
            voice.length_ = std::max(1u, uint32_t((next >> 32) & 32767) * voice.rate_ / 1000);
            voice.gain_ = double(next >> 48) / 65535;
            voice.position_ = 0;
            voice.phase_ = 0;
        }
        const double t = double(voice.position_++) / voice.length_;
        const double envelope = std::min(1.0, t * 10) * (1 - t) * (1 - t);
        double wave = std::sin(voice.phase_);
        double amplitude = envelope;
        if (voice.synth_) {
            const auto phase = voice.phase_;
            wave = 0.55 * wave + 0.25 * std::sin(phase * 1.501) + 0.14 * std::sin(phase * 2.008)
                + 0.06 * std::sin(phase * 3);
            const double shape = std::sin(std::numbers::pi * t);
            amplitude = shape * shape;
        }
        const float value = float(wave * amplitude * voice.gain_);
        voice.phase_ += 2 * std::numbers::pi * (voice.start_ + t * voice.delta_) / voice.rate_;
        std::fill_n(samples, voice.channels_, value);
        samples += voice.channels_;
    }
}
}
