// The UI voice's output on Android (src/ui_audio_output.h): an AAudio stream (the NDK's, API 26 and newer; nexus's
// Android floor is 33), made for playback and nothing else.
//
// Its shape is virtualgo's Android output (render/src/platform/android/audio_out_android.cpp), proven on the device:
// a stream built for output, 32-bit float, low latency, its data callback handing AAudio the frames. Unlike the game's
// synthesiser, the voice's render is a few short tones (src/ui_audio_cue.h) cheap enough to run in the callback, as the
// AudioQueue's does on Apple's systems, so there is no ring and no render thread of its own here.
//
// The system's settings are kept the platform's way: the stream's usage is AAudio's ASSISTANCE_SONIFICATION and its
// content SONIFICATION, the system's own sounds (a key's click, a touch), so the system's volume for them sets the
// level, and the ringer's silent and vibrate modes and Do Not Disturb mute them, as they mute every app's UI sounds. The
// stream is shared, never exclusive (a UI cue must never take the device from another app), and it asks for no audio
// focus, so a cue plays over the person's music without stopping it.
//
// A device the system takes away (headphones out: AAudio's error callback says DISCONNECTED) stops the callbacks; the
// voice's session hears no render with a tone in hand and opens a fresh output (src/ui_audio_session.h), from its own
// worker, never from AAudio's callback (AAudio's rule).
//
// AAudio is reached through AAudioCalls, a seam of its functions, so the unit test (tests/window/test_ui_audio_aaudio.cpp)
// hands the output fakes and checks what it asks of AAudio, with no device, no real time and no thread. No NDK header
// here: the values the seam passes are AAudio's own (src/ui_audio_android.cpp checks each against aaudio/AAudio.h).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "ui_audio_output.h"

namespace nexus {

// AAudio's values that this output uses (aaudio/AAudio.h).
namespace aaudio {
inline constexpr std::int32_t kOk = 0;
inline constexpr std::int32_t kDirectionOutput = 0;
inline constexpr std::int32_t kFormatPcmFloat = 2;
inline constexpr std::int32_t kSharingModeShared = 1;
inline constexpr std::int32_t kPerformanceModeLowLatency = 12;
inline constexpr std::int32_t kUsageAssistanceSonification = 13;
inline constexpr std::int32_t kContentTypeSonification = 4;
inline constexpr std::int32_t kCallbackResultContinue = 0;
inline constexpr std::int32_t kErrorDisconnected = -899;
} // namespace aaudio

// AAudio's functions, or a test's fakes. A builder and a stream are AAudio's opaque pointers. setCallbacks installs the
// output's data and error callbacks with `user` as their user data: they call aaudioUiData and aaudioUiError.
struct AAudioCalls {
    std::function<std::int32_t(void** builder)> createBuilder;
    std::function<void(void* builder, std::int32_t)> setDirection, setFormat, setChannelCount, setSampleRate,
        setPerformanceMode, setSharingMode, setUsage, setContentType;
    std::function<void(void* builder, void* user)> setCallbacks;
    std::function<std::int32_t(void* builder, void** stream)> openStream;
    std::function<void(void* builder)> deleteBuilder;
    std::function<std::int32_t(void* stream)> sampleRate, channelCount, format;
    std::function<std::int32_t(void* stream)> requestStart, requestStop, close;
    std::function<const char*(std::int32_t result)> text;   // AAudio_convertResultToText
};

// The output's callbacks, which AAudio calls with the `user` setCallbacks was given: write `frames` frames to `audio`
// (silence before start), and hear an error.
std::int32_t aaudioUiData(void* user, void* audio, std::int32_t frames);
void aaudioUiError(void* user, std::int32_t error);

class AAudioOutput final : public UiAudioOutput {
public:
    explicit AAudioOutput(const AAudioCalls& calls) : calls_(calls) {}
    ~AAudioOutput() override;   // stops and closes the stream: AAudio's close returns once no callback runs
    UiAudioFormat format() const override { return format_; }
    bool start(UiAudioRender render, void* context) override;
    bool disconnected() const { return disconnected_.load(); }

private:
    friend std::int32_t aaudioUiData(void*, void*, std::int32_t);
    friend void aaudioUiError(void*, std::int32_t);
    friend std::unique_ptr<AAudioOutput> openAAudioOutput(const AAudioCalls&, UiAudioFormat, std::string*);
    const AAudioCalls& calls_;
    void* stream_ = nullptr;
    UiAudioFormat format_{};
    UiAudioRender render_ = nullptr;
    void* context_ = nullptr;
    std::atomic<bool> disconnected_{false};
};

// A playback stream of `format` (the rate and channels asked; the stream's own are what format() returns), or null with
// `why` saying what AAudio said. `calls` must outlive the output.
std::unique_ptr<AAudioOutput> openAAudioOutput(const AAudioCalls& calls, UiAudioFormat format, std::string* why);

} // namespace nexus
