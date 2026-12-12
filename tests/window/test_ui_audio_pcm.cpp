// The Linux UI output's stream (src/ui_audio_pcm.h). Unit test: no device, no real time, no thread, no socket. Each
// library is a fake, its functions recording what the stream asks of it, so the test hears exactly what the window
// would play: PulseAudio's simple API first, ALSA when PulseAudio is not there or refuses, a loud refusal when neither
// opens, and the pump writing what the voice renders until its stream fails.
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "ui_audio_pcm.h"

namespace {
int failures = 0;
void check(bool ok, const std::string& what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what.c_str());
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

// What the fakes saw. One world per case.
struct World {
    bool pulseThere = true, pulseRefuses = false, alsaThere = true, alsaRefuses = false;
    int pulseWritesBeforeFail = -1;     // -1: never fails
    int alsaShortWrite = 0;
    long alsaOverrideReturn = -1;             // frames the first ALSA write takes, 0 for all
    int alsaUnderruns = 0;              // ALSA writes that fail (and are recovered) before one goes through
    bool alsaRecoverFails = false;
    std::vector<std::string> opened, closed;
    int paFormat = -1, paChannels = 0, paDirection = -1;
    unsigned paRate = 0, paTarget = 0;
    std::vector<float> written;         // every sample any stream was given, in order
    int streamsFreed = 0, recovers = 0;
    unsigned alsaRate = 0, alsaChannels = 0, alsaLatency = 0;
    int alsaFormat = -1, alsaAccess = -1, alsaStream = -1;
    std::string alsaDevice;
    bool alsaHasErrorHandler = true;    // libasound exports snd_lib_error_set_handler
    void* alsaErrorHandler = nullptr;   // the handler set, when one was, before the device opened
    bool handlerBeforeOpen = false;
};
World* w = nullptr;

struct PaSpec { int format; std::uint32_t rate; std::uint8_t channels; };
struct PaAttr { std::uint32_t maxlength, tlength, prebuf, minreq, fragsize; };
int pulseStream = 0, alsaPcm = 0;

void* paNew(const char*, const char*, int direction, const char*, const char*, const PaSpec* spec, const void*,
            const PaAttr* attr, int* error) {
    w->paDirection = direction;
    w->paFormat = spec->format;
    w->paRate = spec->rate;
    w->paChannels = spec->channels;
    w->paTarget = attr ? attr->tlength : 0;
    if (w->pulseRefuses) {
        *error = 6;
        return nullptr;
    }
    return &pulseStream;
}
int paWrite(void* stream, const void* data, std::size_t bytes, int* error) {
    CHECK(stream == &pulseStream);
    if (w->pulseWritesBeforeFail == 0) {
        *error = 15;
        return -1;
    }
    if (w->pulseWritesBeforeFail > 0) --w->pulseWritesBeforeFail;
    const auto* samples = static_cast<const float*>(data);
    w->written.insert(w->written.end(), samples, samples + bytes / sizeof(float));
    return 0;
}
void paFree(void* stream) {
    CHECK(stream == &pulseStream);
    ++w->streamsFreed;
}

int alsaOpen(void** pcm, const char* name, int stream, int) {
    w->handlerBeforeOpen = w->alsaErrorHandler != nullptr;
    w->alsaDevice = name;
    w->alsaStream = stream;
    *pcm = &alsaPcm;
    return w->alsaRefuses ? -2 : 0;
}
int alsaSetParams(void*, int format, int access, unsigned channels, unsigned rate, int, unsigned latency) {
    w->alsaFormat = format;
    w->alsaAccess = access;
    w->alsaChannels = channels;
    w->alsaRate = rate;
    w->alsaLatency = latency;
    return 0;
}
long alsaWrite(void* pcm, const void* buffer, unsigned long frames) {
    CHECK(pcm == &alsaPcm);
    if (w->alsaUnderruns > 0) {
        --w->alsaUnderruns;
        return -32;     // -EPIPE, an underrun
    }
    if (w->alsaOverrideReturn >= 0) {
        const long ret = w->alsaOverrideReturn;
        w->alsaOverrideReturn = -1;
        return ret;
    }
    unsigned long take = frames;
    if (w->alsaShortWrite > 0) {
        take = static_cast<unsigned long>(w->alsaShortWrite);
        w->alsaShortWrite = 0;
    }
    const auto* samples = static_cast<const float*>(buffer);
    w->written.insert(w->written.end(), samples, samples + take * w->alsaChannels);
    return static_cast<long>(take);
}
int alsaRecover(void*, int, int) {
    ++w->recovers;
    return w->alsaRecoverFails ? -1 : 0;
}
using AlsaErrorHandler = void (*)(const char*, int, const char*, int, const char*, ...);
int alsaSetErrorHandler(AlsaErrorHandler handler) {
    w->alsaErrorHandler = reinterpret_cast<void*>(handler);
    if (handler) handler("confmisc.c", 855, "parse_card", -2, "cannot find card '%s'", "0");   // says nothing
    return 0;
}
int alsaClose(void*) {
    ++w->streamsFreed;
    return 0;
}

int pulseLibrary = 0, alsaLibrary = 0;
const std::map<std::string, void*> kPulse = {{"pa_simple_new", reinterpret_cast<void*>(&paNew)},
    {"pa_simple_write", reinterpret_cast<void*>(&paWrite)}, {"pa_simple_free", reinterpret_cast<void*>(&paFree)}};
const std::map<std::string, void*> kAlsa = {{"snd_pcm_open", reinterpret_cast<void*>(&alsaOpen)},
    {"snd_pcm_set_params", reinterpret_cast<void*>(&alsaSetParams)},
    {"snd_pcm_writei", reinterpret_cast<void*>(&alsaWrite)}, {"snd_pcm_recover", reinterpret_cast<void*>(&alsaRecover)},
    {"snd_pcm_close", reinterpret_cast<void*>(&alsaClose)},
    {"snd_lib_error_set_handler", reinterpret_cast<void*>(&alsaSetErrorHandler)}};

nexus::PcmLibrary fakes() {
    return {
        [](const char* file) -> void* {
            const std::string name = file;
            if (name == nexus::kPulseSimpleLibrary && w->pulseThere) return w->opened.push_back(name), &pulseLibrary;
            if (name == nexus::kAlsaLibrary && w->alsaThere) return w->opened.push_back(name), &alsaLibrary;
            return nullptr;
        },
        [](void* library, const char* symbol) -> void* {
            const auto& table = library == &pulseLibrary ? kPulse : kAlsa;
            if (library == &alsaLibrary && !w->alsaHasErrorHandler && std::string(symbol) == "snd_lib_error_set_handler")
                return nullptr;
            const auto it = table.find(symbol);
            return it == table.end() ? nullptr : it->second;
        },
        [](void* library) { w->closed.push_back(library == &pulseLibrary ? "pulse" : "alsa"); },
    };
}

// The voice's stand-in: frame i of each render is the value base + i, in both channels.
struct Voice {
    float base = 0;
    int renders = 0;
};
void render(void* context, float* samples, std::uint32_t frames) {
    auto& v = *static_cast<Voice*>(context);
    ++v.renders;
    for (std::uint32_t i = 0; i < frames; ++i) samples[2 * i] = samples[2 * i + 1] = v.base + float(i);
    v.base += float(frames);
}

// The samples written are the voice's, frame after frame, with none lost and none repeated.
bool continuous(const std::vector<float>& samples) {
    for (std::size_t i = 0; i < samples.size(); ++i)
        if (samples[i] != float(i / 2)) return false;
    return !samples.empty();
}

constexpr nexus::UiAudioFormat kFormat{48000, 2};
}

int main() {
    // PulseAudio (PipeWire's pipewire-pulse) is the first choice: a playback stream of float stereo at the voice's rate,
    // with a short target latency, and the pump writes exactly what the voice renders.
    World first;
    {
        w = &first;
        World& world = first;
        std::string why;
        auto sink = nexus::openPcmSink(fakes(), kFormat, &why);
        CHECK(sink && std::strcmp(sink->name(), "pulse") == 0);
        if (!sink) return 1;    // the rest needs a stream
        CHECK(world.paDirection == 1 && world.paFormat == 5 && world.paRate == 48000 && world.paChannels == 2);
        CHECK(world.paTarget == 48000 * nexus::kPcmLatencyMs / 1000 * 2 * sizeof(float));
        CHECK(world.opened == std::vector<std::string>{nexus::kPulseSimpleLibrary});
        nexus::PcmOutput output(std::move(sink), kFormat, false);
        Voice voice;
        CHECK(output.format().sampleRate == 48000 && output.format().channels == 2);
        CHECK(output.start(render, &voice));
        for (int i = 0; i < 3; ++i) CHECK(output.pump());
        CHECK(voice.renders == 3);
        CHECK(world.written.size() == 3 * nexus::kPcmFrames * 2);
        CHECK(continuous(world.written));
    }
    CHECK(first.streamsFreed == 1 && first.closed == std::vector<std::string>{"pulse"});

    // A PulseAudio stream that fails mid-burst (its server restarted) stops the pump: no render after it, so the voice's
    // session hears the output lost and opens a fresh one (src/ui_audio_session.h).
    {
        World world;
        world.pulseWritesBeforeFail = 2;
        w = &world;
        auto sink = nexus::openPcmSink(fakes(), kFormat, nullptr);
        CHECK(sink != nullptr);
        if (!sink) return 1;
        nexus::PcmOutput output(std::move(sink), kFormat, false);
        Voice voice;
        output.start(render, &voice);
        CHECK(output.pump() && output.pump());
        CHECK(!output.pump());
        CHECK(!output.pump() && voice.renders == 3);
    }

    // No PulseAudio library: ALSA's default device, float stereo, interleaved, at the voice's rate and latency.
    {
        World world;
        world.pulseThere = false;
        w = &world;
        auto sink = nexus::openPcmSink(fakes(), kFormat, nullptr);
        CHECK(sink && std::strcmp(sink->name(), "alsa") == 0);
        if (!sink) return 1;    // the rest needs a stream
        CHECK(world.alsaDevice == "default" && world.alsaStream == 0 && world.alsaFormat == 14 && world.alsaAccess == 3);
        CHECK(world.alsaRate == 48000 && world.alsaChannels == 2 && world.alsaLatency == nexus::kPcmLatencyMs * 1000);
        // A short write is finished, and an underrun recovered, with every frame played once.
        world.alsaShortWrite = 100;
        world.alsaUnderruns = 1;
        nexus::PcmOutput output(std::move(sink), kFormat, false);
        Voice voice;
        output.start(render, &voice);
        CHECK(output.pump() && output.pump());
        CHECK(world.recovers == 1);
        CHECK(world.written.size() == 2 * nexus::kPcmFrames * 2 && continuous(world.written));
        // A device gone for good (recovery refused) fails the stream.
        world.alsaUnderruns = 1;
        world.alsaRecoverFails = true;
        CHECK(!output.pump());
    }

    // A PulseAudio server that refuses the stream falls back to ALSA too, and its library is let go.
    {
        World world;
        world.pulseRefuses = true;
        w = &world;
        auto sink = nexus::openPcmSink(fakes(), kFormat, nullptr);
        CHECK(sink && std::strcmp(sink->name(), "alsa") == 0);
        if (!sink) return 1;    // the rest needs a stream
        CHECK(world.closed == std::vector<std::string>{"pulse"});
    }

    // Neither: no stream, and the reason names both, so the log says what to install (never a silent "started").
    {
        World world;
        world.pulseThere = false;
        world.alsaRefuses = true;
        w = &world;
        std::string why;
        CHECK(!nexus::openPcmSink(fakes(), kFormat, &why));
        CHECK(why.find("libpulse-simple.so.0 is not installed") != std::string::npos);
        CHECK(why.find("ALSA's default device did not open") != std::string::npos);
        world.alsaThere = false;
        CHECK(!nexus::openPcmSink(fakes(), kFormat, &why));
        CHECK(why.find("libasound.so.2 is not installed") != std::string::npos);
    }

    // ALSA's own error lines are silenced before its device opens: with no sound card libasound printed eight lines to
    // stderr (nexus.log) at every open, and the voice opens at every cue. The refusal is still said, with ALSA's code.
    {
        World world;
        world.pulseThere = false;
        world.alsaRefuses = true;
        w = &world;
        std::string why;
        CHECK(!nexus::openPcmSink(fakes(), kFormat, &why));
        CHECK(world.alsaErrorHandler != nullptr && world.handlerBeforeOpen);
        CHECK(why.find("did not open for playback, error -2") != std::string::npos);
        // A libasound without the call still opens and plays.
        World old;
        old.pulseThere = false;
        old.alsaHasErrorHandler = false;
        w = &old;
        auto sink = nexus::openPcmSink(fakes(), kFormat, nullptr);
        CHECK(sink && std::strcmp(sink->name(), "alsa") == 0 && old.alsaErrorHandler == nullptr);
    }

    // Over-long / zero ALSA return and invalid audio format / double-start guards (never OOB read, hang, or abort).
    {
        World world;
        world.pulseThere = false;
        w = &world;
        std::string why;
        CHECK(!nexus::openPcmSink(fakes(), {48000, 0}, &why));
        CHECK(!nexus::openPcmSink(fakes(), {48000, 256}, &why));
        CHECK(!nexus::openPcmSink(fakes(), {0, 2}, &why));
        auto sink = nexus::openPcmSink(fakes(), kFormat, nullptr);
        CHECK(sink && std::strcmp(sink->name(), "alsa") == 0);
        if (sink) {
            nexus::PcmOutput output(std::move(sink), kFormat, false);
            Voice voice;
            CHECK(output.start(render, &voice));
            world.alsaOverrideReturn = static_cast<long>(nexus::kPcmFrames) + 32;
            CHECK(!output.pump());
            // Recreate sink to verify zero return does not loop infinitely either (guarded cleanly).
            auto sink2 = nexus::openPcmSink(fakes(), kFormat, nullptr);
            CHECK(sink2 != nullptr);
            if (sink2) {
                nexus::PcmOutput out2(std::move(sink2), kFormat, false);
                CHECK(out2.start(render, &voice));
                world.alsaOverrideReturn = 0;
                CHECK(!out2.pump());
            }
        }
        // Null sink must not crash pump(), and double start on threaded PcmOutput must return false cleanly.
        nexus::PcmOutput nullOut(nullptr, kFormat, false);
        Voice voice2;
        CHECK(!nullOut.pump());
        auto sink3 = nexus::openPcmSink(fakes(), kFormat, nullptr);
        if (sink3) {
            nexus::PcmOutput threaded(std::move(sink3), kFormat, true);
            CHECK(threaded.start(render, &voice2));
            CHECK(!threaded.start(render, &voice2));
        }
    }

    if (failures) return 1;
    std::puts("ui audio pcm: pulse, then alsa, writes what the voice renders");
}
