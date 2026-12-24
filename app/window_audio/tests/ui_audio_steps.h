// The UI voice's turns, one at a time, for a voice made with `threaded` false: the worker's (UiAudio::run, in its order)
// with the test's own time, and a silent output whose renders the test asks for. No thread, no device, no clock.
#pragma once

#include "app/window_audio/ui_audio.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace nexus::app::window_audio {

// An output that plays into a vector: nothing reaches a device. It outlives the voice that opened it only as `Tape`.
struct Tape {
    UiAudioRender render = nullptr;
    void* context = nullptr;
    int opens = 0;
    bool refuses = false;   // the next output does not start
    bool open = false;      // an output is open now
    std::vector<float> frames(std::uint32_t count) {    // the left channel of `count` frames
        std::vector<float> stereo(2 * static_cast<std::size_t>(count));
        if (render == nullptr) return {};
        render(context, stereo.data(), count);
        std::vector<float> left(count);
        for (std::size_t i = 0; i < count; ++i) left[i] = stereo[2 * i];
        return left;
    }
};

class SilentOutput final : public UiAudioOutput {
public:
    explicit SilentOutput(std::shared_ptr<Tape> tape) : tape_(std::move(tape)) { ++tape_->opens; }
    ~SilentOutput() override {
        tape_->open = false;
        tape_->render = nullptr;
    }
    UiAudioFormat format() const override { return {48000, 2}; }
    bool start(UiAudioRender render, void* context) override {
        if (tape_->refuses) return false;
        tape_->render = render;
        tape_->context = context;
        tape_->open = true;
        return true;
    }

private:
    std::shared_ptr<Tape> tape_;
};

inline UiAudioOpen silentOutput(std::shared_ptr<Tape> tape) {
    return [tape](UiAudioFormat) -> std::unique_ptr<UiAudioOutput> { return std::make_unique<SilentOutput>(tape); };
}

struct UiAudioSteps {
    UiAudio& voice;
    using Check = UiAudioSession::Check;

    bool wantsOpen() const { return voice.session_.wantsOpen(); }
    void create() { voice.createOutput(); }
    bool opened(double nowMs) {
        const bool open = voice.opened(nowMs);
        if (!open) voice.output_.reset();
        return open;
    }
    void handOver() { voice.handOver(); }
    bool look(bool timedOut, double nowMs) { return voice.look(timedOut, nowMs); }
    void takeBack() { voice.takeBack(); }
    void destroy() { voice.output_.reset(); }
    void closed() { voice.closed(); }

    const UiAudioSession& session() const { return voice.session_; }
    Check why() const { return voice.why_; }
    bool sounding() const { return !voice.idle_.load(); }
    std::uint64_t pending() const { return voice.pending_.load(); }
    std::uint64_t untaken() const { return voice.untaken_; }
    std::uint64_t renders() const { return voice.renders_.load(); }
    std::uint64_t tickets() const { return voice.tickets_; }
    static constexpr std::uint64_t slots() { return UiAudio::kSlots; }
    std::uint64_t slotTicket(std::uint64_t i) const { return voice.slots_[i].ticket.load(); }
    const CueTone& started() const { return voice.parts_[0]; }     // the last cue a render started
    void halfWay(void (*step)(void* context, bool writing), void* context) {
        voice.half_way_ = step;
        voice.half_way_context_ = context;
    }
    // The faults of the walk that must be refused.
    void forgetUntaken() { voice.untaken_ = 0; }
    void claimSlot(std::uint64_t i, std::uint64_t ticket) { voice.slots_[i].ticket.store(ticket); }

    // What the worker does for a press, up to the cue being in the output's hands: opens if none is open, hands it over.
    void press(double nowMs) {
        if (wantsOpen()) {
            create();
            if (!opened(nowMs)) return;
        }
        handOver();
    }
};

}  // namespace nexus::app::window_audio
