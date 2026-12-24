// The UI voice with its worker thread (ui_audio.h) over a silent output: a press reaches the output, quiet closes it, and
// the voice ends with a cue in hand. Functional: a real thread, so the waits are on a condition with a bound, never a
// sleep. No device.
#include "app/window_audio/ui_audio.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>

namespace {

using namespace nexus::app::window_audio;

struct Seen {
    std::mutex mutex;
    std::condition_variable changed;
    int opened = 0, closed = 0;
};

class Output final : public UiAudioOutput {
public:
    explicit Output(Seen& seen) : seen_(seen) {}
    ~Output() override {
        std::lock_guard<std::mutex> lock(seen_.mutex);
        ++seen_.closed;
        seen_.changed.notify_all();
    }
    UiAudioFormat format() const override { return {48000, 2}; }
    bool start(UiAudioRender, void*) override {
        std::lock_guard<std::mutex> lock(seen_.mutex);
        ++seen_.opened;
        seen_.changed.notify_all();
        return true;
    }

private:
    Seen& seen_;
};

template <typename Ready>
bool wait(Seen& seen, Ready ready) {
    std::unique_lock<std::mutex> lock(seen.mutex);
    return seen.changed.wait_for(lock, std::chrono::seconds(20), ready);
}

}  // namespace

int main() {
    Seen seen;
    {
        UiAudio voice{[&seen](UiAudioFormat) -> std::unique_ptr<UiAudioOutput> { return std::make_unique<Output>(seen); }};
        const Chirp cue{440, 440, 50, 0.1f};
        voice.play(cue);
        if (!wait(seen, [&] { return seen.opened > 0; })) return std::puts("a press opened no output"), 1;
        // This output never renders, so the voice may also have lost it and opened another: quiet ends that too.
        voice.setQuiet(true);
        int before = 0;
        if (!wait(seen, [&] { before = seen.opened; return seen.closed == seen.opened; }))
            return std::puts("quiet did not close the output"), 1;
        voice.setQuiet(false);
        voice.play(cue);
        if (!wait(seen, [&] { return seen.opened > before; }))
            return std::puts("a press after quiet opened no output"), 1;
    }
    if (seen.closed != seen.opened) return std::puts("the voice ended with an output open"), 1;
    std::puts("ui audio thread: all passed");
    return 0;
}
