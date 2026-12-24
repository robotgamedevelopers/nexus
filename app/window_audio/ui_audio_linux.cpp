// Carried from v1.0.80 src/ui_audio_linux.cpp.
// The Linux UI output (app/window_audio/ui_audio_pcm.h): PulseAudio's simple API, else ALSA, loaded at run time. Never Prax's
// default, which on Linux is its memory backend and plays nothing.
#include "app/window_audio/ui_audio_output.h"
#include "app/window_audio/ui_audio_pcm.h"

#include <cstdio>
#include <dlfcn.h>
#include <mutex>

namespace nexus::app::window_audio {

const char* uiAudioOutputBackend() {
    return "nexus ui audio output: linux pulse or alsa";
}

std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format) {
    static const PcmLibrary library{
        [](const char* file) { return ::dlopen(file, RTLD_NOW | RTLD_LOCAL); },
        [](void* handle, const char* symbol) { return ::dlsym(handle, symbol); },
        [](void* handle) { ::dlclose(handle); },
    };
    std::string why;
    auto sink = openPcmSink(library, format, &why);
    // Which stream plays, or why none does, once per run; the voice's session says each refusal streak too.
    static std::once_flag said;
    std::call_once(said, [&] {
        if (sink)
            std::fprintf(stderr, "nexus: ui audio: playing through %s\n", sink->name());
        else
            std::fprintf(stderr, "nexus: ui audio: no playback stream: %s. The window's sounds need PipeWire's "
                "pipewire-pulse, PulseAudio or ALSA\n", why.c_str());
    });
    if (!sink) return nullptr;
    return std::make_unique<PcmOutput>(std::move(sink), format);
}

}  // namespace nexus::app::window_audio
