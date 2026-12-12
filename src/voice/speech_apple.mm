// Apple's speech for the voice turn (speech.h): Speech's on-device recognizer and AVFoundation's microphone and speech
// synthesizer. Built with ARC. Each callback the OS makes, on whatever thread, only posts an event to the inbox.

#include "voice/speech.h"
#include "voice/audio_session.h"

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#import <Speech/Speech.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>

using nexus::voice::SpeechEvent;
using nexus::voice::SpeechInbox;

namespace nexus::voice::detail {

struct InboxSink {
    std::mutex mutex;
    std::weak_ptr<SpeechInbox::Queue> queue;
    bool active = true;

    explicit InboxSink(std::weak_ptr<SpeechInbox::Queue> q) : queue(std::move(q)) {}

    void post(SpeechEvent event) {
        std::lock_guard lock(mutex);
        if (active) SpeechInbox::postTo(queue, std::move(event));
    }

    void detach() {
        std::lock_guard lock(mutex);
        active = false;
    }
};

} // namespace nexus::voice::detail

@interface NexusSpeechVoice : NSObject <AVSpeechSynthesizerDelegate> {
@public
    std::shared_ptr<nexus::voice::detail::InboxSink> _sink;
}
@property(nonatomic, strong) AVSpeechSynthesizer* synthesizer;
@property(nonatomic, strong) AVSpeechUtterance* current;
@property(nonatomic, copy) void (^finished)(AVSpeechUtterance* utterance);   // on the delegate's thread
@end

@implementation NexusSpeechVoice
- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer didFinishSpeechUtterance:(AVSpeechUtterance*)utterance {
    (void)synthesizer;
    // Only the utterance last asked for: one stopped (stopSpeaking) is the turn's own doing, and one replaced since
    // must not end the next early.
    if (utterance == self.current && _sink) _sink->post({SpeechEvent::Kind::Spoken, true});
    if (self.finished) self.finished(utterance);
}
@end

namespace nexus::voice {
namespace {

NSString* text(std::string_view s) {
    NSString* out = [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding];
    return out != nil ? out : @"";
}

std::string utf8(NSString* s) {
    const char* bytes = s != nil ? s.UTF8String : nullptr;
    return bytes != nullptr ? std::string(bytes) : std::string();
}

SFSpeechRecognizer* recognizerFor(const std::string& locale) {
    if (locale.empty()) return [[SFSpeechRecognizer alloc] init];
    return [[SFSpeechRecognizer alloc] initWithLocale:[NSLocale localeWithLocaleIdentifier:text(locale)]];
}

// Why recognition cannot start on this device, or empty when it can. On-device only: what is said never leaves the
// device, so a recognizer that would need Apple's servers is refused, never used.
std::string unavailable(SFSpeechRecognizer* recognizer, const std::string& locale) {
    const std::string which = locale.empty() ? utf8(NSLocale.currentLocale.localeIdentifier) : locale;
    if (recognizer == nil)
        return "Speech recognition does not support the language " + which + ". Set the device's language to one it "
               "supports (Settings > General > Language & Region).";
    if (!recognizer.supportsOnDeviceRecognition)
        return "On-device speech recognition is not available for " + which + " on this device, and nexus never "
               "sends what you say to a server. Turn on Siri once (Settings > Siri) so the device downloads its speech "
               "model, or pick a language with on-device support.";
    if (!recognizer.isAvailable)
        return "Speech recognition is not available right now. Try again in a moment.";
    return {};
}

// A recognizer's error as one plain line. "No speech detected" is not a failure: it is an empty transcript.
bool silence(NSError* error) {
    return [error.domain isEqualToString:@"kAFAssistantErrorDomain"] && (error.code == 1110 || error.code == 1101);
}

std::string failure(NSError* error) {
    return "Speech recognition stopped: " + utf8(error.localizedDescription) + " (" + utf8(error.domain) + " " +
           std::to_string(long(error.code)) + "). Tap the microphone to try again.";
}

class AppleSpeech final : public Speech {
public:
    AppleSpeech(SpeechInbox& inbox, std::string locale)
        : sink_(std::make_shared<detail::InboxSink>(inbox.weak())), locale_(std::move(locale)) {
        queue_ = dispatch_queue_create("nexus.speech", DISPATCH_QUEUE_SERIAL);
        voice_ = [[NexusSpeechVoice alloc] init];
        voice_->_sink = sink_;
        voice_.synthesizer = [[AVSpeechSynthesizer alloc] init];
        voice_.synthesizer.delegate = voice_;
        engine_ = [[AVAudioEngine alloc] init];
        // The utterance last asked for finished: the voice no longer speaks, and the session goes back to mixing
        // (audio_session.h), on the speech's queue as every change of the session is.
        dispatch_queue_t queue = queue_;
        __weak NexusSpeechVoice* weakVoice = voice_;
        AppleSpeech* self_ = this;
        auto alive = alive_;
        voice_.finished = ^(AVSpeechUtterance* utterance) {
            dispatch_async(queue, ^{
                if (!*alive || weakVoice == nil || utterance != weakVoice.current) return;
                weakVoice.current = nil;
                self_->speaking_ = false;
                self_->settle();
            });
        };
    }

    // Every call runs on the speech's own serial queue, in order: starting the audio session and the engine takes the
    // OS hundreds of milliseconds, and no frame waits on audio (speech.h). The destructor waits for what is queued.
    ~AppleSpeech() override {
        voice_.finished = nil;
        voice_.synthesizer.delegate = nil;
        sink_->detach();
        dispatch_sync(queue_, ^{
            stopAudio();
            [task_ cancel];
            [voice_.synthesizer stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
            listening_ = speaking_ = false;
            settle();
            *alive_ = false;    // a block the OS queues after this finds the speech gone
            ++*generation_;     // and a recognizer's late result is a replaced listen's
        });
    }

    void askPermission() override { dispatch_async(queue_, ^{ askNow(); }); }
    void startListening() override { dispatch_async(queue_, ^{ listenNow(); }); }
    void stopListening() override { dispatch_async(queue_, ^{ stopNow(); }); }
    void speak(std::string_view say) override {
        std::string copy(say);
        dispatch_async(queue_, ^{ speakNow(copy); });
    }
    void stopSpeaking() override { dispatch_async(queue_, ^{ quietNow(); }); }

private:

    void askNow() {
        auto sink = sink_;
        [SFSpeechRecognizer requestAuthorization:^(SFSpeechRecognizerAuthorizationStatus status) {
            if (status != SFSpeechRecognizerAuthorizationStatusAuthorized) {
                sink->post({SpeechEvent::Kind::Permission, false,
                    status == SFSpeechRecognizerAuthorizationStatusRestricted
                        ? "Speech recognition is restricted on this device (Screen Time or a profile). Lift the "
                          "restriction in Settings > Screen Time, then tap the microphone again."
                        : "Speech recognition is not allowed for nexus. Allow it in Settings > Privacy & Security > "
                          "Speech Recognition, then tap the microphone again."});
                return;
            }
            auto microphone = ^(BOOL granted) {
                sink->post({SpeechEvent::Kind::Permission, bool(granted), granted ? std::string() :
                    "The microphone is not allowed for nexus. Allow it in Settings > Privacy & Security > Microphone, "
                    "then tap the microphone again."});
            };
            [AVAudioApplication requestRecordPermissionWithCompletionHandler:microphone]; // iOS 17, watchOS 10, macOS 14
        }];
    }

    void listenNow() {
        [task_ cancel];
        task_ = nil;
        stopAudio();
        const unsigned generation = ++*generation_;
        listening_ = false;
        SFSpeechRecognizer* recognizer = recognizerFor(locale_);
        if (auto why = unavailable(recognizer, locale_); !why.empty()) {
            settle();
            sink_->post({SpeechEvent::Kind::Failed, false, why});
            return;
        }
        listening_ = true;
        NSError* error = nil;
#if TARGET_OS_IOS || TARGET_OS_WATCH
        AVAudioSession* session = [AVAudioSession sharedInstance];
        if (![session setCategory:AVAudioSessionCategoryPlayAndRecord mode:AVAudioSessionModeDefault
                          options:AVAudioSessionCategoryOptionDefaultToSpeaker | AVAudioSessionCategoryOptionAllowBluetoothHFP
                            error:&error] ||
                ![session setActive:YES withOptions:0 error:&error]) {
            listening_ = false;
            settle();
            sink_->post({SpeechEvent::Kind::Failed, false, "The microphone could not start: " +
                utf8(error.localizedDescription) + ". Close any app recording audio, then tap the microphone again."});
            return;
        }
#endif
        request_ = [[SFSpeechAudioBufferRecognitionRequest alloc] init];
        request_.requiresOnDeviceRecognition = YES;
        request_.shouldReportPartialResults = YES;
        request_.addsPunctuation = YES;
        AVAudioInputNode* input = engine_.inputNode;
        AVAudioFormat* format = [input outputFormatForBus:0];
        if (format.sampleRate <= 0 || format.channelCount == 0) {
            listening_ = false;
            settle();
            sink_->post({SpeechEvent::Kind::Failed, false,
                "No microphone is available. Connect one (or allow it in Settings), then tap the microphone again."});
            return;
        }
        SFSpeechAudioBufferRecognitionRequest* request = request_;
        [input installTapOnBus:0 bufferSize:1024 format:format block:^(AVAudioPCMBuffer* buffer, AVAudioTime*) {
            [request appendAudioPCMBuffer:buffer];
        }];
        tapped_ = true;
        [engine_ prepare];
        if (![engine_ startAndReturnError:&error]) {
            stopAudio();
            listening_ = false;
            settle();
            sink_->post({SpeechEvent::Kind::Failed, false, "The microphone could not start: " +
                utf8(error.localizedDescription) + ". Tap the microphone to try again."});
            return;
        }
        auto sink = sink_;
        std::shared_ptr<std::atomic<unsigned>> current = generation_;   // shared: the handler may outlive this
        dispatch_queue_t queue = queue_;
        AppleSpeech* self_ = this;
        auto alive = alive_;
        // A listen that ends by itself (its final result, or a failure) lets the microphone go and the session mix
        // again, as a stop does.
        auto ended = ^{
            dispatch_async(queue, ^{
                if (!*alive || current->load() != generation || !self_->listening_) return;
                self_->stopAudio();
                self_->listening_ = false;
                self_->settle();
            });
        };
        task_ = [recognizer recognitionTaskWithRequest:request
                                         resultHandler:^(SFSpeechRecognitionResult* result, NSError* failed) {
            if (current->load() != generation) return; // a listen since replaced this one
            if (result != nil) {
                sink->post({SpeechEvent::Kind::Heard, bool(result.isFinal),
                    utf8(result.bestTranscription.formattedString)});
                if (result.isFinal) return ended();
            }
            if (failed != nil) {
                if (silence(failed)) sink->post({SpeechEvent::Kind::Heard, true, std::string()});
                else sink->post({SpeechEvent::Kind::Failed, false, failure(failed)});
                ended();
            }
        }];
    }

    void stopNow() {
        stopAudio();
        [request_ endAudio]; // the recognizer gives its final result through the task's handler
        listening_ = false;
        settle();
    }

    void speakNow(const std::string& say) {
        speaking_ = true;
#if TARGET_OS_IOS || TARGET_OS_WATCH
        NSError* error = nil;
        AVAudioSession* session = [AVAudioSession sharedInstance];
        [session setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeSpokenAudio options:0 error:&error];
        [session setActive:YES withOptions:0 error:&error];
#endif
        AVSpeechUtterance* utterance = [AVSpeechUtterance speechUtteranceWithString:text(say)];
        if (!locale_.empty()) utterance.voice = [AVSpeechSynthesisVoice voiceWithLanguage:text(locale_)];
        voice_.current = utterance;
        [voice_.synthesizer speakUtterance:utterance];
    }

    void quietNow() {
        voice_.current = nil;
        [voice_.synthesizer stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
        speaking_ = false;
        settle();
    }

    // With the voice neither listening nor speaking (audio_session.h), the session goes back to the window's: ambient,
    // let go with the other apps told, so their music resumes and the next cue mixes with it. A refusal is said once.
    void settle() {
#if TARGET_OS_IOS || TARGET_OS_WATCH
        if (voice::audioSessionFor(listening_, speaking_) != voice::AudioSessionMode::Ambient) return;
        NSError* error = nil;
        AVAudioSession* session = [AVAudioSession sharedInstance];
        const bool ambient = [session setCategory:AVAudioSessionCategoryAmbient error:&error];
        const bool released = ambient &&
            [session setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:&error];
        if (!released && !settleSaid_) {
            settleSaid_ = true;
            std::fprintf(stderr, "nexus: voice: the audio session did not go back to mixing with other apps (%s); "
                "a sound may pause what another app plays until nexus is opened again\n",
                utf8(error.localizedDescription).c_str());
        }
#endif
    }

    void stopAudio() {
        if (engine_.isRunning) [engine_ stop];
        if (tapped_) [engine_.inputNode removeTapOnBus:0];
        tapped_ = false;
    }

    std::shared_ptr<detail::InboxSink> sink_;
    std::string locale_;
    NexusSpeechVoice* voice_ = nil;
    AVAudioEngine* engine_ = nil;
    SFSpeechAudioBufferRecognitionRequest* request_ = nil;
    SFSpeechRecognitionTask* task_ = nil;
    std::shared_ptr<std::atomic<unsigned>> generation_ = std::make_shared<std::atomic<unsigned>>(0);
    bool tapped_ = false;
    bool listening_ = false, speaking_ = false;     // the voice's state, on queue_ (audio_session.h)
    bool settleSaid_ = false;
    // False once the destructor has run on queue_: a block queued after reaches nothing of this (only on queue_).
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    dispatch_queue_t queue_ = nil;
};

} // namespace

namespace {
void recognizeFileNow(std::weak_ptr<SpeechInbox::Queue> target, const std::string& path, const std::string& locale);
}

std::unique_ptr<Speech> makeAppleSpeech(SpeechInbox& inbox, std::string locale) {
    return std::make_unique<AppleSpeech>(inbox, std::move(locale));
}

void recognizeFile(SpeechInbox& inbox, const std::string& path, std::string locale) {
    // Off the caller's thread, as the microphone's listen is: making the recognizer can take the OS a while.
    std::weak_ptr<SpeechInbox::Queue> into = inbox.weak();
    std::string file = path;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ recognizeFileNow(into, file, locale); });
}

namespace {
void recognizeFileNow(std::weak_ptr<SpeechInbox::Queue> target, const std::string& path, const std::string& locale) {
    SFSpeechRecognizer* recognizer = recognizerFor(locale);
    if (auto why = unavailable(recognizer, locale); !why.empty()) {
        SpeechInbox::postTo(target, {SpeechEvent::Kind::Failed, false, why});
        return;
    }
    NSURL* url = [NSURL fileURLWithPath:text(path)];
    if (![[NSFileManager defaultManager] isReadableFileAtPath:url.path]) {
        SpeechInbox::postTo(target, {SpeechEvent::Kind::Failed, false, "No readable audio file at " + path + "."});
        return;
    }
    SFSpeechURLRecognitionRequest* request = [[SFSpeechURLRecognitionRequest alloc] initWithURL:url];
    request.requiresOnDeviceRecognition = YES;
    request.shouldReportPartialResults = YES;
    request.addsPunctuation = YES;
    [recognizer recognitionTaskWithRequest:request resultHandler:^(SFSpeechRecognitionResult* result, NSError* failed) {
        if (result != nil) {
            SpeechInbox::postTo(target, {SpeechEvent::Kind::Heard, bool(result.isFinal),
                utf8(result.bestTranscription.formattedString)});
            if (result.isFinal) return;
        }
        if (failed != nil) {
            if (silence(failed)) SpeechInbox::postTo(target, {SpeechEvent::Kind::Heard, true, std::string()});
            else SpeechInbox::postTo(target, {SpeechEvent::Kind::Failed, false, failure(failed)});
        }
    }];
}
} // namespace

} // namespace nexus::voice
