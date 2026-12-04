// The Android UI output (src/ui_audio_aaudio.h): the NDK's AAudio, a playback stream of the system's own sounds. Never
// Prax's audio, whose default where it has no backend is its memory one, which plays nothing.
#include "ui_audio_aaudio.h"
#include "ui_audio_output.h"

#include <aaudio/AAudio.h>
#include <cstdio>
#include <mutex>

namespace nexus {

// The seam's values are AAudio's own.
static_assert(aaudio::kOk == AAUDIO_OK);
static_assert(aaudio::kDirectionOutput == AAUDIO_DIRECTION_OUTPUT);
static_assert(aaudio::kFormatPcmFloat == AAUDIO_FORMAT_PCM_FLOAT);
static_assert(aaudio::kSharingModeShared == AAUDIO_SHARING_MODE_SHARED);
static_assert(aaudio::kPerformanceModeLowLatency == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
static_assert(aaudio::kUsageAssistanceSonification == AAUDIO_USAGE_ASSISTANCE_SONIFICATION);
static_assert(aaudio::kContentTypeSonification == AAUDIO_CONTENT_TYPE_SONIFICATION);
static_assert(aaudio::kCallbackResultContinue == AAUDIO_CALLBACK_RESULT_CONTINUE);
static_assert(aaudio::kErrorDisconnected == AAUDIO_ERROR_DISCONNECTED);

namespace {
AAudioStreamBuilder* builderOf(void* b) { return static_cast<AAudioStreamBuilder*>(b); }
AAudioStream* streamOf(void* s) { return static_cast<AAudioStream*>(s); }

aaudio_data_callback_result_t onData(AAudioStream*, void* user, void* audio, int32_t frames) {
    return aaudioUiData(user, audio, frames);
}
void onError(AAudioStream*, void* user, aaudio_result_t error) { aaudioUiError(user, error); }

const AAudioCalls& calls() {
    static const AAudioCalls real{
        .createBuilder = [](void** b) {
            AAudioStreamBuilder* builder = nullptr;
            const auto result = AAudio_createStreamBuilder(&builder);
            *b = builder;
            return result;
        },
        .setDirection = [](void* b, int32_t v) { AAudioStreamBuilder_setDirection(builderOf(b), v); },
        .setFormat = [](void* b, int32_t v) { AAudioStreamBuilder_setFormat(builderOf(b), v); },
        .setChannelCount = [](void* b, int32_t v) { AAudioStreamBuilder_setChannelCount(builderOf(b), v); },
        .setSampleRate = [](void* b, int32_t v) { AAudioStreamBuilder_setSampleRate(builderOf(b), v); },
        .setPerformanceMode = [](void* b, int32_t v) { AAudioStreamBuilder_setPerformanceMode(builderOf(b), v); },
        .setSharingMode = [](void* b, int32_t v) { AAudioStreamBuilder_setSharingMode(builderOf(b), v); },
        .setUsage = [](void* b, int32_t v) { AAudioStreamBuilder_setUsage(builderOf(b), v); },
        .setContentType = [](void* b, int32_t v) { AAudioStreamBuilder_setContentType(builderOf(b), v); },
        .setCallbacks = [](void* b, void* user) {
            AAudioStreamBuilder_setDataCallback(builderOf(b), onData, user);
            AAudioStreamBuilder_setErrorCallback(builderOf(b), onError, user);
        },
        .openStream = [](void* b, void** s) {
            AAudioStream* stream = nullptr;
            const auto result = AAudioStreamBuilder_openStream(builderOf(b), &stream);
            *s = stream;
            return result;
        },
        .deleteBuilder = [](void* b) { AAudioStreamBuilder_delete(builderOf(b)); },
        .sampleRate = [](void* s) { return AAudioStream_getSampleRate(streamOf(s)); },
        .channelCount = [](void* s) { return AAudioStream_getChannelCount(streamOf(s)); },
        .format = [](void* s) { return int32_t(AAudioStream_getFormat(streamOf(s))); },
        .requestStart = [](void* s) { return AAudioStream_requestStart(streamOf(s)); },
        .requestStop = [](void* s) { return AAudioStream_requestStop(streamOf(s)); },
        .close = [](void* s) { return AAudioStream_close(streamOf(s)); },
        .text = [](int32_t result) { return AAudio_convertResultToText(result); },
    };
    return real;
}
} // namespace

const char* uiAudioOutputBackend() {
    return "nexus ui audio output: android aaudio";
}

std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format) {
    std::string why;
    auto output = openAAudioOutput(calls(), format, &why);
    // What plays, or why nothing does, once per run (`adb logcat -s nexus`); the voice's session says each refusal
    // streak.
    static std::once_flag said;
    std::call_once(said, [&] {
        if (output)
            std::fprintf(stderr, "nexus: ui audio: playing through aaudio, %u Hz, %u channels, the system's sounds\n",
                         output->format().sampleRate, output->format().channels);
        else
            std::fprintf(stderr, "nexus: ui audio: no aaudio stream: %s\n", why.c_str());
    });
    return output;
}

} // namespace nexus
