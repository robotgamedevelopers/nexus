#include "ui_audio_aaudio.h"

#include <cstring>

namespace nexus {

std::int32_t aaudioUiData(void* user, void* audio, std::int32_t frames) {
    auto& output = *static_cast<AAudioOutput*>(user);
    auto* samples = static_cast<float*>(audio);
    if (frames <= 0) return aaudio::kCallbackResultContinue;
    if (output.render_)
        output.render_(output.context_, samples, static_cast<std::uint32_t>(frames));
    else
        std::memset(samples, 0, sizeof(float) * static_cast<std::size_t>(frames) * output.format_.channels);
    return aaudio::kCallbackResultContinue;
}

void aaudioUiError(void* user, std::int32_t error) {
    // Never close or reopen here (AAudio's rule): the callbacks stop, and the voice's session opens a fresh output from
    // its worker once it hears no render (src/ui_audio_session.h).
    if (error == aaudio::kErrorDisconnected) static_cast<AAudioOutput*>(user)->disconnected_.store(true);
}

AAudioOutput::~AAudioOutput() {
    if (!stream_) return;
    calls_.requestStop(stream_);
    calls_.close(stream_);
}

bool AAudioOutput::start(UiAudioRender render, void* context) {
    render_ = render;
    context_ = context;
    return calls_.requestStart(stream_) == aaudio::kOk;
}

std::unique_ptr<AAudioOutput> openAAudioOutput(const AAudioCalls& calls, UiAudioFormat format, std::string* why) {
    const auto said = [&](const char* what, std::int32_t result) {
        if (why)
            *why = std::string(what) + ": " + (calls.text ? calls.text(result) : "") + " (" + std::to_string(result) + ")";
    };
    void* builder = nullptr;
    if (const auto result = calls.createBuilder(&builder); result != aaudio::kOk || !builder) {
        said("AAudio_createStreamBuilder", result);
        return nullptr;
    }
    auto output = std::make_unique<AAudioOutput>(calls);
    // Playback only: a stream of the output direction, and no call that reaches a device's input side.
    calls.setDirection(builder, aaudio::kDirectionOutput);
    calls.setFormat(builder, aaudio::kFormatPcmFloat);
    calls.setChannelCount(builder, static_cast<std::int32_t>(format.channels));
    calls.setSampleRate(builder, static_cast<std::int32_t>(format.sampleRate));
    calls.setPerformanceMode(builder, aaudio::kPerformanceModeLowLatency);
    calls.setSharingMode(builder, aaudio::kSharingModeShared);
    // The system's own sounds: its volume for them, and its silent modes, decide what is heard (the header says why).
    calls.setUsage(builder, aaudio::kUsageAssistanceSonification);
    calls.setContentType(builder, aaudio::kContentTypeSonification);
    calls.setCallbacks(builder, output.get());
    void* stream = nullptr;
    const auto opened = calls.openStream(builder, &stream);
    calls.deleteBuilder(builder);
    if (opened != aaudio::kOk || !stream) {
        said("the stream did not open", opened);
        return nullptr;
    }
    output->stream_ = stream;   // from here the output closes it
    const auto rate = calls.sampleRate(stream), channels = calls.channelCount(stream);
    const auto sampleFormat = calls.format(stream);
    if (sampleFormat != aaudio::kFormatPcmFloat || rate <= 0 || channels <= 0) {
        if (why)
            *why = "the stream is " + std::to_string(rate) + " Hz, " + std::to_string(channels) + " channels, format " +
                std::to_string(sampleFormat) + ": the voice renders float frames";
        return nullptr;
    }
    output->format_ = {static_cast<std::uint32_t>(rate), static_cast<std::uint32_t>(channels)};
    return output;
}

} // namespace nexus
