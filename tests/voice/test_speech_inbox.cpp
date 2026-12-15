// Lifetime safety for SpeechInbox across async OS callbacks (src/voice/speech.h) plus mobile bridge source-parity
// checks so Apple/Android UAF and error-deref hardening never silently regress on non-Apple CI hosts.
#include <atomic>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "voice/speech.h"

namespace {
int failures = 0;
void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

std::string readFile(const std::string& path) {
    std::ifstream in(std::string(NEXUS_SRC_ROOT) + "/" + path);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}
} // namespace

int main() {
    using nexus::voice::SpeechEvent;
    using nexus::voice::SpeechInbox;
    static_assert(!std::is_copy_constructible_v<SpeechInbox>);
    static_assert(!std::is_copy_assignable_v<SpeechInbox>);

    // 1. Live inbox receives post() and weak postTo() in order; drain() empties the queue.
    std::weak_ptr<SpeechInbox::Queue> weakRef;
    {
        SpeechInbox inbox;
        weakRef = inbox.weak();
        inbox.post({SpeechEvent::Kind::Heard, false, "hi"});
        SpeechInbox::postTo(weakRef, {SpeechEvent::Kind::Heard, true, "hi there"});

        const auto first = inbox.drain();
        CHECK(first.size() == 2);
        if (first.size() == 2) {
            CHECK(first[0].kind == SpeechEvent::Kind::Heard && !first[0].ok && first[0].text == "hi");
            CHECK(first[1].kind == SpeechEvent::Kind::Heard && first[1].ok && first[1].text == "hi there");
        }
        CHECK(inbox.drain().empty());
        CHECK(!weakRef.expired());
    }

    // 2. Late OS callback holding weak_ptr after ~SpeechInbox() drops cleanly without UAF or crash.
    CHECK(weakRef.expired());
    SpeechInbox::postTo(weakRef, {SpeechEvent::Kind::Failed, false, "late callback"});
    SpeechInbox::postTo(weakRef, {SpeechEvent::Kind::Spoken, true, ""});

    // 3. Concurrent workers calling postTo() while host drains and destroys SpeechInbox mid-stream.
    for (int round = 0; round < 8; ++round) {
        auto inbox = std::make_unique<SpeechInbox>();
        const auto weak = inbox->weak();
        std::atomic<bool> go{false};
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([weak, &go, t] {
                while (!go.load(std::memory_order_acquire)) {}
                for (int i = 0; i < 200; ++i) {
                    SpeechInbox::postTo(weak, {SpeechEvent::Kind::Heard, false, std::to_string(t * 200 + i)});
                }
            });
        }
        go.store(true, std::memory_order_release);
        for (int d = 0; d < 20; ++d) (void)inbox->drain();
        inbox.reset();
        for (auto& w : workers) w.join();
        CHECK(weak.expired());
    }

    // 4. Apple/iOS/Android mobile source-parity invariants (fail on pre-hardening origin/v2).
    const auto apple = readFile("src/voice/speech_apple.mm");
    CHECK(!apple.empty());
    CHECK(apple.find("SpeechInbox*") == std::string::npos);
    CHECK(apple.find("&inbox_") == std::string::npos);
    CHECK(apple.find("SpeechInbox::postTo") != std::string::npos);
    CHECK(apple.find("voice_.synthesizer.delegate = nil;") != std::string::npos);
    CHECK(apple.find("sink_->detach();") != std::string::npos);

    const auto platform = readFile("src/platform_ios.mm");
    CHECK(!platform.empty());
    CHECK(platform.find("const char* errorUtf8(NSError* error, const char* fallback)") != std::string::npos);
    CHECK(platform.find("if (clearing) return;") != std::string::npos);

    const auto lockIos = readFile("src/lock_ios.mm");
    CHECK(!lockIos.empty());
    CHECK(lockIos.find("why != nil ? long(why.code) : kLocalAuthErrorNotInteractive") != std::string::npos);
    CHECK(lockIos.find("error != nil ? long(error.code) : kLocalAuthErrorAuthenticationFailed") != std::string::npos);

    const auto activity = readFile("src/android/com/robotgamedevelopers/nexus/NexusActivity.java");
    CHECK(!activity.empty());
    CHECK(activity.find("catch (BadParcelableException | IllegalArgumentException") != std::string::npos);

    return failures == 0 ? 0 : 1;
}
