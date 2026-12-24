// The window never touches audio input, and only its one gate reaches a device (ui_audio_output.h; v1.0.80
// tests/window/test_ui_audio_output.cpp). Unit test: it reads the layer's own sources. No device, no thread, no time.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

// The code lines of a file: a comment may name what is refused.
std::string code(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::string line, out;
    while (std::getline(in, line)) {
        const auto first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line.compare(first, 2, "//") != 0) out += line + "\n";
    }
    return out;
}

// What would open or query audio input, or ask for the microphone.
const std::vector<std::string> kInputSurface = {
    "AudioUnit", "kAudioUnitSubType", "kAudioOutputUnitProperty_EnableIO", "AVCaptureDevice", "AVAudioEngine", "inputNode",
    "AVAudioSession", "AVAudioApplication", "requestRecordPermission", "AudioQueueNewInput", "kAudioObjectPropertyScopeInput",
    "kAudioDevicePropertyScopeInput", "kAudioHardwarePropertyDefaultInputDevice", "kTCCServiceMicrophone",
    "NSMicrophoneUsageDescription", "eCapture", "AUDCLNT_STREAMFLAGS_LOOPBACK", "waveInOpen", "PrAudioInput", "capture",
    "Capture", "microphone", "Microphone"};

}  // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path root = NEXUS_WINDOW_AUDIO_SOURCES;
    int files = 0;
    for (const auto& entry : fs::directory_iterator(root)) {
        const auto name = entry.path().filename().string();
        if (entry.path().extension() != ".h" && entry.path().extension() != ".cpp") continue;
        ++files;
        const auto text = code(entry.path());
        check(!text.empty(), name + " is empty");
        for (const auto& word : kInputSurface)
            check(text.find(word) == std::string::npos, name + " touches audio input: " + word);
        // The device's own opener is named by the outputs that are it and by the gate, never by the voice.
        if (name.rfind("ui_audio_", 0) != 0 || name.rfind("ui_audio_cue", 0) == 0 || name.rfind("ui_audio_session", 0) == 0)
            check(text.find("openUiAudioOutput") == std::string::npos, name + " opens a device past systemUiAudio");
    }
    check(files >= 12, "the layer's sources were not found");
    const auto queue = code(root / "ui_audio_queue.cpp");
    check(queue.find("\"AudioQueueNewOutput\"") != std::string::npos, "the macOS output is not an AudioQueue made for output");
    if (failures) return 1;
    std::puts("ui audio output: playback only, one gate");
    return 0;
}
