// Which audio session the voice holds, and that it goes back to the window's mixing session when it stops
// (src/voice/audio_session.h). Unit test: no OS, no audio, no time. The mapping is checked directly; the Apple speech
// (src/voice/speech_apple.mm), which only the iOS simulator runs, is read as text, so that a stop that forgets to give the
// session back fails here on every platform.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "voice/audio_session.h"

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

// The text from `start` to the end of its braces' block (the first `{` after it and its match).
std::string block(const std::string& text, const std::string& start) {
    const auto at = text.find(start);
    if (at == std::string::npos) return {};
    auto open = text.find('{', at);
    int depth = 0;
    for (auto i = open; i < text.size(); ++i) {
        if (text[i] == '{') ++depth;
        if (text[i] == '}' && --depth == 0) return text.substr(at, i - at + 1);
    }
    return {};
}
}

int main() {
    using nexus::voice::AudioSessionMode;
    using nexus::voice::audioSessionFor;
    CHECK(audioSessionFor(false, false) == AudioSessionMode::Ambient);  // the voice stopped: the cues' session
    CHECK(audioSessionFor(true, false) == AudioSessionMode::Record);
    CHECK(audioSessionFor(false, true) == AudioSessionMode::Speak);
    CHECK(audioSessionFor(true, true) == AudioSessionMode::Record);

    const auto speech = read("src/voice/speech_apple.mm");
    CHECK(!speech.empty());
    // settle() gives the session back: ambient, released with the other apps told, only when the voice has stopped.
    const auto settle = block(speech, "void settle() {");
    CHECK(settle.find("audioSessionFor(listening_, speaking_)") != std::string::npos);
    CHECK(settle.find("AVAudioSessionCategoryAmbient") != std::string::npos);
    CHECK(settle.find("AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation") != std::string::npos);
    // Every way the voice stops settles: a stop of the listen, a stop of the speech, an utterance that finished, a
    // listen that ended by itself, and the speech going away.
    struct End { const char* start; const char* state; };
    for (const End& end : {End{"void stopNow() {", "listening_ = false"}, End{"void quietNow() {", "speaking_ = false"},
                           End{"voice_.finished = ^", "speaking_ = false"}, End{"auto ended = ^", "listening_ = false"},
                           End{"~AppleSpeech() override {", "listening_ = speaking_ = false"}}) {
        const auto body = block(speech, end.start);
        check(!body.empty(), std::string("speech_apple.mm has no ") + end.start, __LINE__);
        check(body.find(end.state) != std::string::npos && body.find("settle()") != std::string::npos,
              std::string(end.start) + " does not end the voice's state and settle the session", __LINE__);
    }
    // A listen that fails to start gives the session back on each of its four failures, and the listen that ends by
    // itself (its `ended` block, inside listenNow) once more: five.
    const auto listen = block(speech, "void listenNow() {");
    std::size_t settles = 0;
    for (auto at = listen.find("settle();"); at != std::string::npos; at = listen.find("settle();", at + 1)) ++settles;
    CHECK(settles == 5);

    if (failures) return 1;
    std::puts("audio session: the voice gives the cues' mixing session back whenever it stops");
}
