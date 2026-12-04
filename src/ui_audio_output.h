// The output the UI voice plays through (UiAudio, src/ui_audio.h): playback and nothing else.
//
// This surface has no input: no capture stream, no microphone, no device query on the input side. The desktop client
// never touches audio input unless a feature that needs it is running, and none is, so macOS must never be asked for
// microphone access on its account (the 72 requests with no dialog, measured 2026-11-29: each came with the output
// opened for a burst of cues, by Core Audio's default-output unit, an AUHAL that reaches the input side of the device).
// On macOS, iOS and iPadOS the output is an AudioQueue (src/ui_audio_queue.cpp), which plays and cannot capture; on
// Windows Prax's WASAPI backend (src/ui_audio_prax.cpp); on Linux a PulseAudio or ALSA playback stream
// (src/ui_audio_pcm.h); on Android an AAudio playback stream of the system's own sounds (src/ui_audio_aaudio.h).
// No OS and no Prax in this header, so the unit test (tests/window/test_ui_audio_output.cpp) can read it.
#pragma once

#include <cstdint>
#include <memory>

namespace nexus {
struct UiAudioFormat {
    uint32_t sampleRate, channels;    // interleaved 32-bit float frames
};

// Writes `frames` frames to `samples`; called on the output's thread.
using UiAudioRender = void (*)(void* context, float* samples, uint32_t frames);

class UiAudioOutput {
public:
    virtual ~UiAudioOutput() = default;
    virtual UiAudioFormat format() const = 0;
    // Starts calling `render`. False if the device does not start (a refusal the session handles).
    virtual bool start(UiAudioRender render, void* context) = 0;
};

// The platform's playback output of `format`, or null if none can open. Playback only.
std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format);

// Which output this build plays through, in words that start "nexus ui audio output: " (an AudioQueue on Apple's
// systems, WASAPI on Windows, PulseAudio or ALSA on Linux, AAudio on Android). The voice names it in its log, so a shipped app that holds a
// voice holds these words: cmake/ui_audio_packaged.cmake checks every app's binary for them, and a platform whose app
// has no voice, or a voice over Prax's silent memory backend, fails it.
const char* uiAudioOutputBackend();
inline constexpr const char* kUiAudioBackendMarker = "nexus ui audio output: ";
}
