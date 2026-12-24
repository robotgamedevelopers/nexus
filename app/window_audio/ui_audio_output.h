// Carried from v1.0.80 src/ui_audio_output.h.
// The output the UI voice plays through (UiAudio, app/window_audio/ui_audio.h): playback and nothing else.
//
// This surface has no input: no capture stream, no microphone, no device query on the input side, so macOS is never
// asked for microphone access on its account (Core Audio's default-output unit, an AUHAL, reaches the input side of the
// device and did ask). On macOS the output is an AudioQueue (ui_audio_queue.cpp), which plays and cannot capture; on
// Linux a PulseAudio or ALSA playback stream (ui_audio_pcm.h). Both reach the system's library at run time, when the
// first cue opens the device: only the window role has a voice with an output, so the server, which loads the same
// application module, never maps an audio library. v1 played on Windows through Prax's WASAPI backend, which only the
// window's own module may link: until a Windows window has that module, a Windows build has no output
// (ui_audio_none.cpp) and plays nothing.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

namespace nexus::app::window_audio {

struct UiAudioFormat {
    std::uint32_t sampleRate, channels;    // interleaved 32-bit float frames
};

// Writes `frames` frames to `samples`; called on the output's thread.
using UiAudioRender = void (*)(void* context, float* samples, std::uint32_t frames);

class UiAudioOutput {
public:
    virtual ~UiAudioOutput() = default;
    virtual UiAudioFormat format() const = 0;
    // Starts calling `render`. False if the device does not start (a refusal the session handles).
    virtual bool start(UiAudioRender render, void* context) = 0;
};

// What opens an output for the voice: systemUiAudio in the window role, a test's silent one, or empty for none (the
// server, and every engine that was given nothing): a voice with none plays nothing and starts no thread.
using UiAudioOpen = std::function<std::unique_ptr<UiAudioOutput>(UiAudioFormat)>;

// The platform's playback output of `format`, or null if none can open. Playback only. Reached through systemUiAudio.
std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format);

// The one switch that makes a window silent: NEXUS_SILENT=1. Every test, screenshot, mock and bench run of the window
// sets it, so no cue reaches an audio device on the machine it runs on: tests and benches make no sound. `value` is the
// variable's value, or null when it is unset.
inline constexpr const char* kUiAudioSilentVariable = "NEXUS_SILENT";
inline bool uiAudioSilenced(const char* value) {
    return value != nullptr && value[0] == '1' && value[1] == '\0';
}
// The system's output, for the window role: the only way to a device, and none at all when silenced (`silentValue` is
// NEXUS_SILENT's value).
inline UiAudioOpen systemUiAudio(const char* silentValue) {
    if (uiAudioSilenced(silentValue)) return {};
    return openUiAudioOutput;
}

// Which output this build plays through, in words that start "nexus ui audio output: ", for the voice's log.
const char* uiAudioOutputBackend();

}  // namespace nexus::app::window_audio
