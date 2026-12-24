// The UI voice as it runs (ui_audio.h): its own worker thread, and an output that renders on a thread of its own, into
// nothing. A press is heard, and the next; quiet closes it and a press after quiet opens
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
        // A machine that stops the output's thread for 300 ms with a cue in hand is a lost output to the voice, which
        // opens another: so the counts here are "one more", not exact (voice_test has the exact ones).
        int cues = 0, opened = 0;
        const auto heard = [&] { return seen.cues > cues && !seen.sounding ? (cues = seen.cues, true) : false; };
        for (int press = 0; press < 2; ++press) {
            voice.play(cue);
            if (!wait(seen, heard)) return fail("a press was not heard");
        }
        voice.setQuiet(true);
        if (!wait(seen, [&] { opened = seen.opened; return seen.closed == seen.opened; }))
            return fail("quiet did not close the output");
        voice.play(cue);
        voice.setQuiet(false);
        voice.play(cue);
        if (!wait(seen, [&] { return seen.opened > opened && heard(); })) return fail("a press after quiet was not heard");
        voice.play(Chirp{440, 440, 1500, 0.1f});    // playing as the voice ends
    }
    if (seen.closed != seen.opened) return fail("the voice ended with an output open");
    std::puts("ui audio thread: all passed");
    return 0;
}
