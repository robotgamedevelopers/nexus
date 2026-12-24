// The window never touches audio input, and only its one gate reaches a device (ui_audio_output.h; v1.0.80
// tests/window/test_ui_audio_output.cpp). Unit test: it reads the application's own sources. No device, no thread, no time.
#include <cstdio>
#include <cstdlib>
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
    const fs::path app = NEXUS_APP_SOURCES;
    int layer = 0, others = 0;
    for (const auto& entry : fs::recursive_directory_iterator(app)) {
        const auto extension = entry.path().extension();
        if (extension != ".h" && extension != ".cpp" && extension != ".mm") continue;
        const auto name = entry.path().lexically_relative(app).generic_string();
        const auto text = code(entry.path());
        const bool test = name.find("tests/") != std::string::npos;
        if (name.rfind("window_audio/", 0) == 0 && !test) {
            ++layer;
            for (const auto& word : kInputSurface)
                check(text.find(word) == std::string::npos, name + " touches audio input: " + word);
            // The device's opener is named by the outputs that are it, and by the gate.
            const auto file = entry.path().filename().string();
            const bool output = file == "ui_audio_output.h" || file == "ui_audio_linux.cpp" || file == "ui_audio_queue.cpp" ||
                                file == "ui_audio_none.cpp";
            check(output || text.find("openUiAudioOutput") == std::string::npos, name + " opens a device past systemUiAudio");
        } else if (name != "window_audio/tests/output_test.cpp" && name != "window_audio/tests/voice_test.cpp") {
            ++others;
            check(text.find("openUiAudioOutput") == std::string::npos, name + " opens a device past systemUiAudio");
            check(name == "engine/engine_entry.cpp" || text.find("systemUiAudio") == std::string::npos,
                  name + " takes the system's output: only the window role's entry does");
        }
    }
    check(layer >= 12 && others > 100, "the sources were not found");
    const auto queue = code(app / "window_audio" / "ui_audio_queue.cpp");
    check(queue.find("\"AudioQueueNewOutput\"") != std::string::npos, "the macOS output is not an AudioQueue made for output");
    // Every test of the build runs silent, so a window one starts has no device (cmake/v2_silent_tests.cmake);
    // a test that starts one with an environment of its own puts it there.
    const char* silent = std::getenv("NEXUS_SILENT");
    check(silent != nullptr && std::string(silent) == "1", "this test does not run under NEXUS_SILENT=1");
    if (failures) return 1;
    std::puts("ui audio output: playback only, one gate, silent under test");
    return 0;
}
