// The UI output where Prax's own is safe to use (Windows: WASAPI, which is playback only). macOS uses src/ui_audio_queue.cpp.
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
}

std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format) {
    auto* output = prAudioOutputCreate(PrAudioOutputBackend_Default, {format.sampleRate, format.channels});
    return output ? std::make_unique<PraxOutput>(output) : nullptr;
}
}
