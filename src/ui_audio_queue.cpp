// The macOS, iOS and iPadOS UI output: an AudioQueue, which plays and cannot capture (src/ui_audio_output.h says why not Core Audio's
// default-output unit, which asks macOS for the microphone). It makes no call on the input side of any device.
#include "ui_audio_output.h"

#include <AudioToolbox/AudioToolbox.h>
#include <algorithm>

namespace nexus {
namespace {
constexpr UInt32 kBuffers = 3;
constexpr UInt32 kFramesPerBuffer = 512;

class QueueOutput final : public UiAudioOutput {
public:
    explicit QueueOutput(UiAudioFormat format) : format_(format) {}
    ~QueueOutput() override {
        if (!queue_) return;
        AudioQueueStop(queue_, true);        // returns once no callback runs
        AudioQueueDispose(queue_, true);
    }
    bool create() {
        AudioStreamBasicDescription stream{};
        stream.mSampleRate = format_.sampleRate;
        stream.mFormatID = kAudioFormatLinearPCM;
        stream.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        stream.mBitsPerChannel = 32;
        stream.mChannelsPerFrame = format_.channels;
        stream.mFramesPerPacket = 1;
        stream.mBytesPerFrame = format_.channels * sizeof(float);
        stream.mBytesPerPacket = stream.mBytesPerFrame;
        if (AudioQueueNewOutput(&stream, callback, this, nullptr, nullptr, 0, &queue_) != noErr) {
            queue_ = nullptr;
            return false;
        }
        for (auto& buffer : buffers_)
            if (AudioQueueAllocateBuffer(queue_, kFramesPerBuffer * stream.mBytesPerFrame, &buffer) != noErr) return false;
        return true;
    }
    UiAudioFormat format() const override { return format_; }
    bool start(UiAudioRender render, void* context) override {
        render_ = render;
        context_ = context;
        for (auto buffer : buffers_) fill(buffer);
        return AudioQueueStart(queue_, nullptr) == noErr;
    }
private:
    void fill(AudioQueueBufferRef buffer) {
        render_(context_, static_cast<float*>(buffer->mAudioData), kFramesPerBuffer);
        buffer->mAudioDataByteSize = kFramesPerBuffer * format_.channels * sizeof(float);
        AudioQueueEnqueueBuffer(queue_, buffer, 0, nullptr);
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
}

const char* uiAudioOutputBackend() {
    return "nexus ui audio output: apple audioqueue";
}

std::unique_ptr<UiAudioOutput> openUiAudioOutput(UiAudioFormat format) {
    auto output = std::make_unique<QueueOutput>(format);
    if (!output->create()) return nullptr;
    return output;
}
}
