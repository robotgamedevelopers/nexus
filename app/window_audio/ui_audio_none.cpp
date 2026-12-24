// A platform with no UI output yet (ui_audio_output.h says why): no output opens, so every cue is dropped.
#include "app/window_audio/ui_audio_output.h"

namespace nexus::app::window_audio {

const char* uiAudioOutputBackend() {
    return "nexus ui audio output: none on this platform";
}

std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat) {
    return nullptr;
}

}  // namespace nexus::app::window_audio
