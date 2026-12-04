// The Android UI output's stream (src/ui_audio_aaudio.h). Unit test: no device, no real time, no thread, no socket.
// AAudio is a fake whose functions record what the output asks of it: a playback stream of 32-bit float, shared, of the
// system's own sounds (so its volume and silent modes apply), opened at the asked rate and channels; the stream's own
// format is what the voice is told; a builder deleted on every path; a refusal said with AAudio's words; a stream of
// another sample format refused and closed; silence before start, the voice's frames after; a disconnect heard and
// never acted on in the callback; and the stream stopped and closed when the output goes.
#include <cstdio>
#include <string>
#include <vector>

#include "ui_audio_aaudio.h"

namespace {
int failures = 0;
void check(bool ok, const std::string& what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

using namespace nexus;

// What the fakes saw. One world per case.
struct World {
    std::int32_t createResult = aaudio::kOk, openResult = aaudio::kOk, startResult = aaudio::kOk;
    std::int32_t streamRate = 48000, streamChannels = 2, streamFormat = aaudio::kFormatPcmFloat;
    std::int32_t direction = -1, format = -1, channels = -1, rate = -1, performance = -1, sharing = -1, usage = -1,
                 content = -1;
    void* user = nullptr;
    int buildersMade = 0, buildersDeleted = 0, starts = 0, stops = 0, closes = 0;
    std::vector<std::string> order;   // stop and close, in the order asked
};
World* w = nullptr;
int builderToken = 0, streamToken = 0;

AAudioCalls fakeCalls() {
    AAudioCalls c;
    c.createBuilder = [](void** b) {
        if (w->createResult != aaudio::kOk) return w->createResult;
        ++w->buildersMade;
        *b = &builderToken;
        return aaudio::kOk;
    };
    c.setDirection = [](void* b, std::int32_t v) { CHECK(b == &builderToken); w->direction = v; };
    c.setFormat = [](void*, std::int32_t v) { w->format = v; };
    c.setChannelCount = [](void*, std::int32_t v) { w->channels = v; };
    c.setSampleRate = [](void*, std::int32_t v) { w->rate = v; };
    c.setPerformanceMode = [](void*, std::int32_t v) { w->performance = v; };
    c.setSharingMode = [](void*, std::int32_t v) { w->sharing = v; };
    c.setUsage = [](void*, std::int32_t v) { w->usage = v; };
    c.setContentType = [](void*, std::int32_t v) { w->content = v; };
    c.setCallbacks = [](void*, void* user) { w->user = user; };
    c.openStream = [](void* b, void** s) {
        CHECK(b == &builderToken);
        if (w->openResult != aaudio::kOk) return w->openResult;
        *s = &streamToken;
        return aaudio::kOk;
    };
    c.deleteBuilder = [](void* b) { CHECK(b == &builderToken); ++w->buildersDeleted; };
    c.sampleRate = [](void*) { return w->streamRate; };
    c.channelCount = [](void*) { return w->streamChannels; };
    c.format = [](void*) { return w->streamFormat; };
    c.requestStart = [](void* s) { CHECK(s == &streamToken); ++w->starts; return w->startResult; };
    c.requestStop = [](void*) { ++w->stops; w->order.push_back("stop"); return aaudio::kOk; };
    c.close = [](void*) { ++w->closes; w->order.push_back("close"); return aaudio::kOk; };
    c.text = [](std::int32_t) { return "AAUDIO_ERROR_FAKE"; };
    return c;
}

struct Heard {
    std::uint32_t frames = 0;
    int calls = 0;
};
void render(void* context, float* samples, std::uint32_t frames) {
    auto& heard = *static_cast<Heard*>(context);
    heard.frames += frames;
    ++heard.calls;
    for (std::uint32_t i = 0; i < frames * 2; ++i) samples[i] = 0.25f;
}

// A playback stream of the system's sounds, the voice's frames through it, and it stopped and closed at the end.
void opensAndPlays() {
    World world;
    w = &world;
    const auto calls = fakeCalls();
    std::string why;
    {
        auto output = openAAudioOutput(calls, {48000, 2}, &why);
        CHECK(output != nullptr);
        CHECK(why.empty());
        CHECK(world.direction == aaudio::kDirectionOutput);
        CHECK(world.format == aaudio::kFormatPcmFloat);
        CHECK(world.channels == 2 && world.rate == 48000);
        CHECK(world.performance == aaudio::kPerformanceModeLowLatency);
        CHECK(world.sharing == aaudio::kSharingModeShared);
        CHECK(world.usage == aaudio::kUsageAssistanceSonification);
        CHECK(world.content == aaudio::kContentTypeSonification);
        CHECK(world.user == output.get());
        CHECK(world.buildersMade == 1 && world.buildersDeleted == 1);
        CHECK(output->format().sampleRate == 48000 && output->format().channels == 2);

        // Before start, a callback gets silence and never reaches the voice.
        float samples[16];
        for (float& s : samples) s = 9;
        CHECK(aaudioUiData(world.user, samples, 8) == aaudio::kCallbackResultContinue);
        bool silent = true;
        for (float s : samples) silent = silent && s == 0;
        CHECK(silent);

        Heard heard;
        CHECK(output->start(render, &heard));
        CHECK(world.starts == 1);
        CHECK(aaudioUiData(world.user, samples, 8) == aaudio::kCallbackResultContinue);
        CHECK(heard.calls == 1 && heard.frames == 8 && samples[15] == 0.25f);
        CHECK(aaudioUiData(world.user, samples, 0) == aaudio::kCallbackResultContinue);
        CHECK(heard.calls == 1);

        // A disconnect is heard, and the callback closes nothing: the session reopens from its worker.
        aaudioUiError(world.user, -1);
        CHECK(!output->disconnected());
        aaudioUiError(world.user, aaudio::kErrorDisconnected);
        CHECK(output->disconnected());
        CHECK(world.stops == 0 && world.closes == 0);
    }
    CHECK(world.stops == 1 && world.closes == 1);
    CHECK((world.order == std::vector<std::string>{"stop", "close"}));
}

// The stream's own rate and channels are what the voice renders for (AAudio may give the device's).
void takesTheStreamsFormat() {
    World world;
    world.streamRate = 44100;
    world.streamChannels = 1;
    w = &world;
    const auto calls = fakeCalls();
    std::string why;
    auto output = openAAudioOutput(calls, {48000, 2}, &why);
    CHECK(output != nullptr);
    CHECK(output->format().sampleRate == 44100 && output->format().channels == 1);
    float samples[4] = {9, 9, 9, 9};
    CHECK(aaudioUiData(world.user, samples, 4) == aaudio::kCallbackResultContinue);
    CHECK(samples[0] == 0 && samples[3] == 0);
}

// Each refusal says AAudio's words, deletes its builder, and closes any stream it opened.
void refusals() {
    {
        World world;
        world.createResult = -898;
        w = &world;
        const auto calls = fakeCalls();
        std::string why;
        CHECK(openAAudioOutput(calls, {48000, 2}, &why) == nullptr);
        CHECK(why.find("AAudio_createStreamBuilder") != std::string::npos && why.find("-898") != std::string::npos);
        CHECK(world.buildersMade == 0 && world.buildersDeleted == 0);
    }
    {
        World world;
        world.openResult = -896;
        w = &world;
        const auto calls = fakeCalls();
        std::string why;
        CHECK(openAAudioOutput(calls, {48000, 2}, &why) == nullptr);
        CHECK(why.find("did not open") != std::string::npos && why.find("AAUDIO_ERROR_FAKE") != std::string::npos);
        CHECK(world.buildersDeleted == 1 && world.closes == 0);
    }
    {
        World world;
        world.streamFormat = 1;   // AAUDIO_FORMAT_PCM_I16
        w = &world;
        const auto calls = fakeCalls();
        std::string why;
        CHECK(openAAudioOutput(calls, {48000, 2}, &why) == nullptr);
        CHECK(why.find("float") != std::string::npos);
        CHECK(world.buildersDeleted == 1 && world.stops == 1 && world.closes == 1);
    }
    {
        World world;
        world.startResult = -899;
        w = &world;
        const auto calls = fakeCalls();
        std::string why;
        {
            auto output = openAAudioOutput(calls, {48000, 2}, &why);
            CHECK(output != nullptr);
            Heard heard;
            CHECK(!output->start(render, &heard));
        }
        CHECK(world.closes == 1);
    }
}
} // namespace

int main() {
    opensAndPlays();
    takesTheStreamsFormat();
    refusals();
    if (failures) return 1;
    std::puts("ui audio aaudio: a playback stream of the system's sounds");
}
