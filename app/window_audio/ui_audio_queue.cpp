// Carried from v1.0.80 src/ui_audio_queue.cpp.
// The macOS UI output: an AudioQueue, which plays and cannot capture (ui_audio_output.h says why not Core Audio's
// default-output unit, which asks macOS for the microphone). It makes no call on the input side of any device.
// AudioToolbox is loaded when the first output opens, not linked: the server role loads the same application module and
// must map no audio library.
#include "app/window_audio/ui_audio_output.h"

#include <AudioToolbox/AudioToolbox.h>

#include <cstdio>
#include <dlfcn.h>

namespace nexus::app::window_audio {
namespace {

constexpr UInt32 kBuffers = 3;
constexpr UInt32 kFramesPerBuffer = 512;

struct AudioQueueCalls {
    decltype(&AudioQueueNewOutput) new_output = nullptr;
    decltype(&AudioQueueAllocateBuffer) allocate = nullptr;
    decltype(&AudioQueueEnqueueBuffer) enqueue = nullptr;
    decltype(&AudioQueueStart) start = nullptr;
    decltype(&AudioQueueStop) stop = nullptr;
    decltype(&AudioQueueDispose) dispose = nullptr;
    bool ok = false;
};

template <typename F>
bool find(void* library, const char* name, F& out) {
    out = reinterpret_cast<F>(::dlsym(library, name));
    return out != nullptr;
}

// Loaded once and kept: the library stays mapped for the life of the window.
const AudioQueueCalls& calls() {
    static const AudioQueueCalls loaded = [] {
        AudioQueueCalls c;
        void* library = ::dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_NOW | RTLD_LOCAL);
        c.ok = library != nullptr && find(library, "AudioQueueNewOutput", c.new_output) &&
               find(library, "AudioQueueAllocateBuffer", c.allocate) &&
               find(library, "AudioQueueEnqueueBuffer", c.enqueue) && find(library, "AudioQueueStart", c.start) &&
               find(library, "AudioQueueStop", c.stop) && find(library, "AudioQueueDispose", c.dispose);
        if (!c.ok) std::fprintf(stderr, "nexus: ui audio: AudioToolbox did not load; the window has no sounds\n");
        return c;
    }();
    return loaded;
}

class QueueOutput final : public UiAudioOutput {
public:
    explicit QueueOutput(UiAudioFormat format) : format_(format) {}
    ~QueueOutput() override {
        if (!queue_) return;
        calls().stop(queue_, true);        // returns once no callback runs
        calls().dispose(queue_, true);
    }
    bool create() {
        if (!calls().ok) return false;
        AudioStreamBasicDescription stream{};
        stream.mSampleRate = format_.sampleRate;
        stream.mFormatID = kAudioFormatLinearPCM;
        stream.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        stream.mBitsPerChannel = 32;
        stream.mChannelsPerFrame = format_.channels;
        stream.mFramesPerPacket = 1;
        stream.mBytesPerFrame = format_.channels * static_cast<UInt32>(sizeof(float));
        stream.mBytesPerPacket = stream.mBytesPerFrame;
        if (calls().new_output(&stream, callback, this, nullptr, nullptr, 0, &queue_) != noErr) {
            queue_ = nullptr;
            return false;
        }
        for (auto& buffer : buffers_)
            if (calls().allocate(queue_, kFramesPerBuffer * stream.mBytesPerFrame, &buffer) != noErr) return false;
        return true;
    }
    UiAudioFormat format() const override { return format_; }
    bool start(UiAudioRender render, void* context) override {
        render_ = render;
        context_ = context;
        for (auto buffer : buffers_) fill(buffer);
        return calls().start(queue_, nullptr) == noErr;
    }

private:
    void fill(AudioQueueBufferRef buffer) {
        render_(context_, static_cast<float*>(buffer->mAudioData), kFramesPerBuffer);
        buffer->mAudioDataByteSize = kFramesPerBuffer * format_.channels * static_cast<UInt32>(sizeof(float));
        calls().enqueue(queue_, buffer, 0, nullptr);
    }
    static void callback(void* self, AudioQueueRef, AudioQueueBufferRef buffer) {
        static_cast<QueueOutput*>(self)->fill(buffer);
    }
    UiAudioFormat format_;
    AudioQueueRef queue_ = nullptr;
    AudioQueueBufferRef buffers_[kBuffers]{};
    UiAudioRender render_ = nullptr;
    void* context_ = nullptr;
};

}  // namespace

const char* uiAudioOutputBackend() {
    return "nexus ui audio output: apple audioqueue";
}

std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format) {
    auto output = std::make_unique<QueueOutput>(format);
    if (!output->create()) return nullptr;
    return output;
}

}  // namespace nexus::app::window_audio
