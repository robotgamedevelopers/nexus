// The UI voice's output on Linux (src/ui_audio_output.h): a blocking playback stream, pumped on a thread of its own.
//
// Prax's lib/audio has no Linux backend (Apple and WASAPI only), and its default there is its memory backend, which
// renders into nothing and says it started: the window was silent on Linux with no line in its log. Prax is pinned and
// never patched (AGENTS.md "Code"), so nexus opens the stream itself, through the libraries every Linux desktop has,
// loaded at run time so that nothing is a build dependency (as src/dbus_linux.cpp loads sd-bus):
//
//   1. PulseAudio's simple API (libpulse-simple.so.0), which PipeWire's pipewire-pulse serves on the desktops nexus
//      runs on (KDE Plasma, Sway, Hyprland, GNOME), and PulseAudio itself where it still runs;
//   2. ALSA (libasound.so.2), its "default" device, for a desktop with neither.
//
// Playback only, as every UI output: a stream opened for playing and nothing on the input side.
//
// The libraries are reached through PcmLibrary, the seam of dlopen and dlsym, so that the unit test
// (tests/window/test_ui_audio_pcm.cpp) hands each sink fake functions and hears exactly what it writes, with no device,
// no real time and no thread. No Prax here.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ui_audio_output.h"

namespace nexus {

// A playback stream that takes interleaved 32-bit float frames and blocks until the device has room: that wait paces
// the pump.
class PcmSink {
public:
    virtual ~PcmSink() = default;
    // False when the stream fails for good (its device went away and could not be recovered).
    virtual bool write(const float* samples, std::uint32_t frames) = 0;
    virtual const char* name() const = 0;   // "pulse" or "alsa", for the log
};

// PulseAudio's simple API structs, as libpulse-simple.so.0 takes them (pulse/sample.h, pulse/def.h). Declared here, so
// that nothing of PulseAudio is needed to build, and so that the unit test's fake pa_simple_new has exactly the
// parameter types the stream calls through (a call through a different function type is undefined behaviour).
struct PaSampleSpec {
    int format;     // pa_sample_format_t
    std::uint32_t rate;
    std::uint8_t channels;
};
struct PaBufferAttr {
    std::uint32_t maxlength, tlength, prebuf, minreq, fragsize;
};

// dlopen, dlsym and dlclose, or a test's fakes. `open` returns null for a library that is not there.
struct PcmLibrary {
    std::function<void*(const char* file)> open;
    std::function<void*(void* library, const char* symbol)> symbol;
    std::function<void(void* library)> close;
};

inline constexpr const char* kPulseSimpleLibrary = "libpulse-simple.so.0";
inline constexpr const char* kAlsaLibrary = "libasound.so.2";
// The stream's target latency: short enough that a press sounds at once, long enough that a busy machine never starves
// it. 30 ms, as the AudioQueue's three 512-frame buffers on macOS.
inline constexpr std::uint32_t kPcmLatencyMs = 30;

// The first stream that opens, PulseAudio's then ALSA's, of `format`; null when neither does, with `why` saying what
// each said (a library missing, a server refusing).
std::unique_ptr<PcmSink> openPcmSink(const PcmLibrary& library, UiAudioFormat format, std::string* why);

// The frames of one pump: 10 ms at 48 kHz.
inline constexpr std::uint32_t kPcmFrames = 480;

// A UiAudioOutput over a sink. start() starts a thread that pumps until the output is destroyed or the sink fails; a
// failed sink stops the render calls, which the voice's session hears as a lost output (src/ui_audio_session.h) and
// answers by opening a fresh one.
class PcmOutput final : public UiAudioOutput {
public:
    // `threaded` false: no thread, the caller pumps (the unit test).
    PcmOutput(std::unique_ptr<PcmSink> sink, UiAudioFormat format, bool threaded = true);
    ~PcmOutput() override;
    UiAudioFormat format() const override { return format_; }
    bool start(UiAudioRender render, void* context) override;
    // Renders kPcmFrames frames and writes them; false once the sink has failed (and on every call after).
    bool pump();
    const PcmSink& sink() const { return *sink_; }

private:
    std::unique_ptr<PcmSink> sink_;
    UiAudioFormat format_;
    bool threaded_;
    UiAudioRender render_ = nullptr;
    void* context_ = nullptr;
    std::vector<float> buffer_;
    std::atomic<bool> stopping_{false};
    bool failed_ = false;
    std::thread pump_;
};

} // namespace nexus
