// The desktop client never touches audio input (src/ui_audio_output.h). Unit test, no device, no real time, no socket:
// it reads the sources that open the UI voice's output and refuses any way to reach the input side of a device, and
// drives the playback-only interface with a fake output that records everything the voice asks of it.
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "ui_audio_output.h"

namespace {
int failures = 0;
void check(bool ok, const std::string& what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

std::string read(const std::string& path) {
    std::ifstream in(std::string(NEXUS_SRC_ROOT) + "/" + path);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// What would open or query audio input, or ask for the microphone, in any Apple or Windows audio API.
const std::vector<std::string> kInputSurface = {
    "AudioUnit", "kAudioUnitSubType", "kAudioOutputUnitProperty_EnableIO", "AVCaptureDevice", "AVAudioEngine", "inputNode",
    "AVAudioSession", "AVAudioApplication", "requestRecordPermission", "AudioQueueNewInput", "kAudioObjectPropertyScopeInput",
    "kAudioDevicePropertyScopeInput", "kAudioHardwarePropertyDefaultInputDevice", "kTCCServiceMicrophone",
    "NSMicrophoneUsageDescription", "eCapture", "AUDCLNT_STREAMFLAGS_LOOPBACK", "waveInOpen", "PrAudioInput", "capture",
    "Capture", "microphone", "Microphone"};

// A fake output: the interface is all the voice sees of a backend, and it carries only playback.
struct FakeOutput final : nexus::UiAudioOutput {
    int starts = 0;
    nexus::UiAudioFormat format() const override { return {48000, 2}; }
    bool start(nexus::UiAudioRender render, void* context) override {
        ++starts;
        float samples[8]{};
        render(context, samples, 4);
        return true;
    }
};
void render(void* context, float*, uint32_t frames) { *static_cast<uint32_t*>(context) += frames; }
}

int main() {
    for (const char* file : {"src/ui_audio_output.h", "src/ui_audio_queue.cpp", "src/ui_audio_prax.cpp", "src/ui_audio.cpp",
                             "src/ui_audio.h", "src/ui_audio_pcm.h", "src/ui_audio_pcm.cpp", "src/ui_audio_linux.cpp",
                             "src/ui_audio_aaudio.h", "src/ui_audio_aaudio.cpp", "src/ui_audio_android.cpp"}) {
        const auto text = read(file);
        CHECK(!text.empty());
        for (const auto& word : kInputSurface) {
            // The headers' prose names what is refused; only code lines count, so a comment line is skipped.
            std::istringstream lines(text);
            std::string line;
            while (std::getline(lines, line)) {
                const auto first = line.find_first_not_of(" \t");
                if (first == std::string::npos || line.compare(first, 2, "//") == 0) continue;
                check(line.find(word) == std::string::npos, std::string(file) + " touches audio input: " + word, __LINE__);
            }
        }
    }
    // The macOS output is an AudioQueue made for output, and the default path never uses Prax's unit there.
    CHECK(read("src/ui_audio_queue.cpp").find("AudioQueueNewOutput") != std::string::npos);
    const auto cmake = read("CMakeLists.txt");
    CHECK(cmake.find("src/ui_audio_queue.cpp") != std::string::npos);
    // Windows asks Prax for WASAPI by name, never Prax's default, which where Prax has no backend is its memory one and
    // plays nothing; Linux plays through nexus's own stream, and never through Prax's audio at all.
    const auto prax = read("src/ui_audio_prax.cpp");
    CHECK(prax.find("PrAudioOutputBackend_Windows") != std::string::npos);
    CHECK(prax.find("PrAudioOutputBackend_Default") == std::string::npos);
    CHECK(cmake.find("src/ui_audio_linux.cpp") != std::string::npos);
    CHECK(read("src/ui_audio_linux.cpp").find("pr/audio.h") == std::string::npos);
    // Android plays through nexus's own AAudio stream, made for output, and never through Prax's audio.
    CHECK(read("src/ui_audio_aaudio.cpp").find("aaudio::kDirectionOutput") != std::string::npos);
    CHECK(read("src/ui_audio_android.cpp").find("pr/audio.h") == std::string::npos);
    CHECK(read("cmake/android.cmake").find("src/ui_audio_android.cpp") != std::string::npos);

    // Every client's window plays its sounds through the one shared path (src/ui_sounds.h): the desktop's, the iOS and
    // iPadOS app's and the Android app's mains attach their View to it, which sets View::playChirp. A main that does not
    // plays nothing (iOS and Android until 2026-12-03); cmake/ui_audio_packaged.cmake checks that each app's binary holds
    // the voice.
    for (const char* main : {"src/main.cpp", "src/main_ios.cpp", "src/main_android.cpp"})
        check(read(main).find("a.sounds.attach(a.view") != std::string::npos,
              std::string(main) + " does not attach its View to UiSounds: its window plays no sound", __LINE__);

    uint32_t frames = 0;
    FakeOutput output;
    CHECK(output.format().channels == 2);
    CHECK(output.start(render, &frames) && frames == 4 && output.starts == 1);

    // Silent runs (NEXUS_SILENT=1, ui_audio_output.h): tests, screenshots, the mock and benches. Only "1" silences, and
    // a silenced voice never reaches the platform's open at all; any other value, or none, opens as before.
    CHECK(!nexus::uiAudioSilenced(nullptr));
    CHECK(nexus::uiAudioSilenced("1"));
    for (const char* other : {"", "0", "11", "yes", "true"})
        check(!nexus::uiAudioSilenced(other), std::string("NEXUS_SILENT='") + other + "' silences", __LINE__);
    int opens = 0;
    const auto open = [&opens](nexus::UiAudioFormat format) -> std::unique_ptr<nexus::UiAudioOutput> {
        ++opens;
        (void)format;
        return std::make_unique<FakeOutput>();
    };
    check(nexus::openGatedUiAudioOutput({48000, 2}, "1", open) == nullptr && opens == 0,
          "a silent window (NEXUS_SILENT=1) opened an audio output", __LINE__);
    CHECK(nexus::openGatedUiAudioOutput({48000, 2}, nullptr, open) != nullptr && opens == 1);
    CHECK(nexus::openGatedUiAudioOutput({48000, 2}, "0", open) != nullptr && opens == 2);
    // The voice reaches the output through the gate alone, and its play() starts nothing when silenced; the desktop's
    // system notifications (a banner and their sound) are not started in a silent run; and ctest sets the switch on
    // every test (cmake/test_env.cmake).
    const auto voice = read("src/ui_audio.cpp");
    CHECK(voice.find("openGatedUiAudioOutput({48000, 2}, silentValue(), openUiAudioOutput)") != std::string::npos);
    check(voice.find("openUiAudioOutput(") == std::string::npos, "src/ui_audio.cpp opens its output past the gate",
          __LINE__);
    CHECK(voice.find("if (cue.gain <= 0 || uiAudioSilenced(silentValue())) return;") != std::string::npos);
    CHECK(read("src/main.cpp").find("if (!uiAudioSilenced(std::getenv(kUiAudioSilentVariable))) {\n"
          "            notificationsStart(") != std::string::npos);
    const auto ios = read("src/main_ios.cpp");
    CHECK(ios.find("if (!uiAudioSilenced(std::getenv(kUiAudioSilentVariable))) {\n"
          "        notificationsStart(") != std::string::npos);
    CHECK(ios.find("postNotification(n.session, n.title, {}, n.sound, n.whenActive)") != std::string::npos);
    CHECK(read("cmake/test_env.cmake").find("\"NEXUS_SILENT=1\"") != std::string::npos);

    if (failures) return 1;
    std::puts("ui audio output: playback only, and silent under NEXUS_SILENT=1");
}
