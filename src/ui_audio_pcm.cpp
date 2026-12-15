#include "ui_audio_pcm.h"

#include <cstddef>
#include <limits>
#include <string>

namespace nexus {
namespace {

// PulseAudio's simple API, as libpulse-simple.so.0 exports it (pulse/simple.h, pulse/sample.h, pulse/def.h). Declared
// here, so that nothing of PulseAudio is needed to build.
struct PaSampleSpec {
    int format;     // pa_sample_format_t
    std::uint32_t rate;
    std::uint8_t channels;
};
struct PaBufferAttr {
    std::uint32_t maxlength, tlength, prebuf, minreq, fragsize;
};
constexpr int kPaSampleFloat32Le = 5;  // PA_SAMPLE_FLOAT32LE
constexpr int kPaStreamPlayback = 1;   // PA_STREAM_PLAYBACK
constexpr std::uint32_t kPaDefault = 0xffffffffu;  // (uint32_t) -1: the server's choice
using PaSimpleNew = void* (*)(const char* server, const char* name, int direction, const char* device,
                              const char* streamName, const PaSampleSpec* spec, const void* map,
                              const PaBufferAttr* attr, int* error);
using PaSimpleWrite = int (*)(void* stream, const void* data, std::size_t bytes, int* error);
using PaSimpleFree = void (*)(void* stream);

// ALSA, as libasound.so.2 exports it (alsa/pcm.h).
constexpr int kAlsaStreamPlayback = 0;      // SND_PCM_STREAM_PLAYBACK
constexpr int kAlsaFormatFloatLe = 14;      // SND_PCM_FORMAT_FLOAT_LE
constexpr int kAlsaAccessInterleaved = 3;   // SND_PCM_ACCESS_RW_INTERLEAVED
using AlsaOpen = int (*)(void** pcm, const char* name, int stream, int mode);
using AlsaSetParams = int (*)(void* pcm, int format, int access, unsigned channels, unsigned rate, int softResample,
                              unsigned latencyUs);
using AlsaWrite = long (*)(void* pcm, const void* buffer, unsigned long frames);
using AlsaRecover = int (*)(void* pcm, int error, int silent);
using AlsaClose = int (*)(void* pcm);
using AlsaErrorHandler = void (*)(const char* file, int line, const char* function, int error, const char* format, ...);
using AlsaSetErrorHandler = int (*)(AlsaErrorHandler handler);

// ALSA's own error lines, which libasound prints to stderr unasked: on a machine with no sound card (no PulseAudio
// server either) every open printed eight lines of "ALSA lib confmisc.c ... cannot find card '0'" into nexus.log, and the
// voice opens again at every cue (measured on hetzner2, 2026-12-03). The refusal is still said, once per streak, with
// ALSA's error code (openAlsa's `why`, src/ui_audio_linux.cpp, src/ui_audio.cpp).
void alsaQuiet(const char*, int, const char*, int, const char*, ...) {}

// A library held open for the life of its sink.
class Library {
public:
    Library(const PcmLibrary& seam, const char* file) : seam_(seam), handle_(seam.open(file)) {}
    ~Library() {
        if (handle_) seam_.close(handle_);
    }
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    explicit operator bool() const { return handle_ != nullptr; }
    template <typename F>
    bool get(const char* name, F& out) {
        out = reinterpret_cast<F>(seam_.symbol(handle_, name));
        return out != nullptr;
    }
private:
    PcmLibrary seam_;
    void* handle_;
};

class PulseSink final : public PcmSink {
public:
    PulseSink(std::unique_ptr<Library> library, PaSimpleWrite write, PaSimpleFree free, void* stream, UiAudioFormat format)
        : library_(std::move(library)), write_(write), free_(free), stream_(stream), format_(format) {}
    ~PulseSink() override { free_(stream_); }
    bool write(const float* samples, std::uint32_t frames) override {
        int error = 0;
        return write_(stream_, samples, std::size_t(frames) * format_.channels * sizeof(float), &error) >= 0;
    }
    const char* name() const override { return "pulse"; }
private:
    std::unique_ptr<Library> library_;
    PaSimpleWrite write_;
    PaSimpleFree free_;
    void* stream_;
    UiAudioFormat format_;
};

class AlsaSink final : public PcmSink {
public:
    AlsaSink(std::unique_ptr<Library> library, AlsaWrite write, AlsaRecover recover, AlsaClose close, void* pcm,
             UiAudioFormat format)
        : library_(std::move(library)), write_(write), recover_(recover), close_(close), pcm_(pcm), format_(format) {}
    ~AlsaSink() override { close_(pcm_); }
    bool write(const float* samples, std::uint32_t frames) override {
        // A short write is finished; an underrun (or a suspend) is recovered once per write, and a second error in a
        // row is the device gone.
        bool recovered = false;
        while (frames > 0) {
            const long wrote = write_(pcm_, samples, frames);
            if (wrote < 0) {
                if (recovered || recover_(pcm_, int(wrote), 1) < 0) return false;
                recovered = true;
                continue;
            }
            if (wrote == 0 || static_cast<unsigned long>(wrote) > frames) return false;
            const auto n = std::uint32_t(wrote);
            samples += std::size_t(n) * format_.channels;
            frames -= n;
        }
        return true;
    }
    const char* name() const override { return "alsa"; }
private:
    std::unique_ptr<Library> library_;
    AlsaWrite write_;
    AlsaRecover recover_;
    AlsaClose close_;
    void* pcm_;
    UiAudioFormat format_;
};

bool validAudioFormat(UiAudioFormat format, std::string& why) {
    if (format.sampleRate == 0 || format.channels == 0 || format.channels > 8) {
        why = "invalid audio format";
        return false;
    }
    return true;
}

std::unique_ptr<PcmSink> openPulse(const PcmLibrary& seam, UiAudioFormat format, std::string& why) {
    if (!validAudioFormat(format, why)) return nullptr;
    auto library = std::make_unique<Library>(seam, kPulseSimpleLibrary);
    if (!*library) {
        why = std::string(kPulseSimpleLibrary) + " is not installed";
        return nullptr;
    }
    PaSimpleNew open = nullptr;
    PaSimpleWrite write = nullptr;
    PaSimpleFree free = nullptr;
    if (!library->get("pa_simple_new", open) || !library->get("pa_simple_write", write) ||
        !library->get("pa_simple_free", free)) {
        why = std::string(kPulseSimpleLibrary) + " lacks pa_simple_new, pa_simple_write or pa_simple_free";
        return nullptr;
    }
    const PaSampleSpec spec{kPaSampleFloat32Le, format.sampleRate, std::uint8_t(format.channels)};
    const std::uint64_t targetBytes =
        std::uint64_t(format.sampleRate) * kPcmLatencyMs / 1000 * format.channels * sizeof(float);
    const auto target = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(targetBytes, std::numeric_limits<std::uint32_t>::max()));
    const PaBufferAttr attr{kPaDefault, target, kPaDefault, kPaDefault, kPaDefault};
    int error = 0;
    void* stream = open(nullptr, "nexus", kPaStreamPlayback, nullptr, "ui sounds", &spec, nullptr, &attr, &error);
    if (!stream) {
        why = "the PulseAudio server (or PipeWire's pipewire-pulse) refused a playback stream, error " +
            std::to_string(error);
        return nullptr;
    }
    return std::make_unique<PulseSink>(std::move(library), write, free, stream, format);
}

std::unique_ptr<PcmSink> openAlsa(const PcmLibrary& seam, UiAudioFormat format, std::string& why) {
    auto library = std::make_unique<Library>(seam, kAlsaLibrary);
    if (!*library) {
        why = std::string(kAlsaLibrary) + " is not installed";
        return nullptr;
    }
    AlsaOpen open = nullptr;
    AlsaSetParams setParams = nullptr;
    AlsaWrite write = nullptr;
    AlsaRecover recover = nullptr;
    AlsaClose close = nullptr;
    if (!library->get("snd_pcm_open", open) || !library->get("snd_pcm_set_params", setParams) ||
        !library->get("snd_pcm_writei", write) || !library->get("snd_pcm_recover", recover) ||
        !library->get("snd_pcm_close", close)) {
        why = std::string(kAlsaLibrary) + " lacks one of snd_pcm_open, snd_pcm_set_params, snd_pcm_writei, "
            "snd_pcm_recover, snd_pcm_close";
        return nullptr;
    }
    // Optional: a libasound without it still plays, its errors printed as before.
    if (AlsaSetErrorHandler quiet = nullptr; library->get("snd_lib_error_set_handler", quiet)) quiet(alsaQuiet);
    void* pcm = nullptr;
    if (!validAudioFormat(format, why)) return nullptr;
    if (const int error = open(&pcm, "default", kAlsaStreamPlayback, 0); error < 0 || !pcm) {
        why = "ALSA's default device did not open for playback, error " + std::to_string(error);
        return nullptr;
    }
    if (const int error = setParams(pcm, kAlsaFormatFloatLe, kAlsaAccessInterleaved, format.channels, format.sampleRate,
                                    1, kPcmLatencyMs * 1000); error < 0) {
        close(pcm);
        why = "ALSA's default device refused float stereo playback, error " + std::to_string(error);
        return nullptr;
    }
    return std::make_unique<AlsaSink>(std::move(library), write, recover, close, pcm, format);
}

} // namespace

std::unique_ptr<PcmSink> openPcmSink(const PcmLibrary& library, UiAudioFormat format, std::string* why) {
    std::string pulse, alsa;
    if (auto sink = openPulse(library, format, pulse)) return sink;
    if (auto sink = openAlsa(library, format, alsa)) return sink;
    if (why) *why = pulse + "; " + alsa;
    return nullptr;
}

PcmOutput::PcmOutput(std::unique_ptr<PcmSink> sink, UiAudioFormat format, bool threaded)
    : sink_(std::move(sink)), format_(format), threaded_(threaded),
      buffer_(std::size_t(kPcmFrames) * format.channels) {}

PcmOutput::~PcmOutput() {
    stopping_.store(true);
    if (pump_.joinable()) pump_.join();   // a blocked write returns within the stream's latency
}

bool PcmOutput::start(UiAudioRender render, void* context) {
    if (!sink_ || (threaded_ && pump_.joinable())) return false;
    render_ = render;
    context_ = context;
    if (threaded_) pump_ = std::thread([this] {
        while (!stopping_.load() && pump()) {}
    });
    return true;
}

bool PcmOutput::pump() {
    if (!sink_ || failed_ || !render_) return false;
    render_(context_, buffer_.data(), kPcmFrames);
    if (!sink_->write(buffer_.data(), kPcmFrames)) failed_ = true;
    return !failed_;
}

} // namespace nexus
