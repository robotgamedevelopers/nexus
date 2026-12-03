// The UI output where Prax's own is safe to use, both playback only: Windows, WASAPI, and Android, AAudio. macOS, iOS
// and iPadOS use src/ui_audio_queue.cpp, and Linux src/ui_audio_linux.cpp. Prax's backend is asked for by name, never as
// its default: where Prax has no backend for the platform its default is its memory backend, which plays nothing and
// says it started (the Linux window's silence until 2026-12-03).
//
// On Android the stream is a sonification's (Prax's lib/audio/backends/aaudio: AAUDIO_USAGE_ASSISTANCE_SONIFICATION),
// shared at low latency, so the window's cues mix with what other apps play and follow the ringer's volume and silent
// mode, as a keyboard's clicks do; a stream that loses its device (headphones in or out) is opened again by Prax.
#include "ui_audio_output.h"
#include "pr/audio.h"

namespace nexus {
namespace {
class PraxOutput final : public UiAudioOutput {
public:
    explicit PraxOutput(PrAudioOutput* output) : output_(output) {}
    ~PraxOutput() override { prAudioOutputDestroy(output_); }
    UiAudioFormat format() const override {
        const auto f = prAudioOutputFormat(output_);
        return {f.sampleRate, f.channels};
    }
    bool start(UiAudioRender render, void* context) override { return prAudioOutputStart(output_, render, context); }
private:
    PrAudioOutput* output_;
};

#if defined(__ANDROID__)
constexpr PrAudioOutputBackend kBackend = PrAudioOutputBackend_AAudio;
#else
constexpr PrAudioOutputBackend kBackend = PrAudioOutputBackend_Windows;
#endif
}

const char* uiAudioOutputBackend() {
#if defined(__ANDROID__)
    return "nexus ui audio output: android aaudio";
#else
    return "nexus ui audio output: windows wasapi";
#endif
}

std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format) {
    auto* output = prAudioOutputCreate(kBackend, {format.sampleRate, format.channels});
    return output ? std::make_unique<PraxOutput>(output) : nullptr;
}
}
