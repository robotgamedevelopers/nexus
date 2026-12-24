// The UI voice as it runs (ui_audio.h): its own worker thread, and an output that renders on a thread of its own, into
// nothing. A press is heard; the next press is heard from the same output; quiet closes it and a press after quiet opens
// another; and the voice ends with a cue playing. Functional: real threads, so each wait is on a condition with a bound,
// never a sleep. No device.
#include "app/window_audio/ui_audio.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using namespace nexus::app::window_audio;

struct Seen {
    std::mutex mutex;
    std::condition_variable changed;
    int opened = 0, closed = 0;
    int cues = 0;           // times sound began after silence
    bool sounding = false;
};

class Output final : public UiAudioOutput {
public:
    explicit Output(Seen& seen) : seen_(seen) {}
    ~Output() override {
        stopping_.store(true);
        if (thread_.joinable()) thread_.join();
        std::lock_guard<std::mutex> lock(seen_.mutex);
        ++seen_.closed;
        seen_.sounding = false;
        seen_.changed.notify_all();
    }
    UiAudioFormat format() const override { return {48000, 2}; }
    bool start(UiAudioRender render, void* context) override {
        {
            std::lock_guard<std::mutex> lock(seen_.mutex);
            ++seen_.opened;
        }
        thread_ = std::thread([this, render, context] {
            std::vector<float> samples(2 * 480);
            while (!stopping_.load()) {
                render(context, samples.data(), 480);
                bool sound = false;
                for (float s : samples) sound = sound || s != 0;
                {
                    std::lock_guard<std::mutex> lock(seen_.mutex);
                    if (sound && !seen_.sounding) ++seen_.cues;
                    seen_.sounding = sound;
                }
                seen_.changed.notify_all();
                std::this_thread::yield();
            }
        });
        return true;
    }

private:
    Seen& seen_;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

template <typename Ready>
bool wait(Seen& seen, Ready ready) {
    std::unique_lock<std::mutex> lock(seen.mutex);
    return seen.changed.wait_for(lock, std::chrono::seconds(20), ready);
}

int fail(const char* why) {
    std::printf("ui audio thread: %s\n", why);
    return 1;
}

}  // namespace

int main() {
    Seen seen;
    {
        UiAudio voice{[&seen](UiAudioFormat) -> std::unique_ptr<UiAudioOutput> { return std::make_unique<Output>(seen); }};
        const Chirp cue{440, 440, 50, 0.1f};
        for (int press = 1; press <= 2; ++press) {
            voice.play(cue);
            if (!wait(seen, [&] { return seen.cues == press && !seen.sounding; })) return fail("a press was not heard, once");
            if (!wait(seen, [&] { return seen.opened == 1 && seen.closed == 0; })) return fail("the output did not stay open");
        }
        voice.setQuiet(true);
        if (!wait(seen, [&] { return seen.closed == 1; })) return fail("quiet did not close the output");
        voice.play(cue);
        voice.setQuiet(false);
        voice.play(cue);
        if (!wait(seen, [&] { return seen.opened == 2 && seen.cues == 3; })) return fail("a press after quiet was not heard");
        voice.play(Chirp{440, 440, 1500, 0.1f});    // playing as the voice ends
    }
    if (seen.closed != seen.opened) return fail("the voice ended with an output open");
    std::puts("ui audio thread: all passed");
    return 0;
}
