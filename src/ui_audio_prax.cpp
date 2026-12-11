// The UI output where Prax's own is safe to use: Windows, WASAPI, which is playback only. macOS, iOS and iPadOS use
// src/ui_audio_queue.cpp, and Linux src/ui_audio_linux.cpp. Prax's WASAPI backend is asked for by name, never as its
// default: where Prax has no backend for the platform its default is its memory backend, which plays nothing and says it
// started (the Linux window's silence until 2026-12-03).
#include "ui_audio_output.h"
#include "pr/audio.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/audio_select.h"
#endif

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
}

const char* uiAudioOutputBackend() {
    return "nexus ui audio output: windows wasapi";
}

std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format) {
    auto* output = prAudioOutputCreate(PrAudioOutputBackend_Windows, {format.sampleRate, format.channels});
    return output ? std::make_unique<PraxOutput>(output) : nullptr;
}
}
