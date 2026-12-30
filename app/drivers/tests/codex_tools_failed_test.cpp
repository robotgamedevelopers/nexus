// Codex says it could not load nexus's tools (mcpServer/startupStatus/updated, "failed"): as v1's driver
// (drivers/rpc/nexus_rpc/driver.py Rpc.read), the turn fails with v1's words for it. The driver without tools is ended, what
// the person asked goes to a fresh one, and it is not started for ever. No process, socket or real time.
#include "rpc_rig.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
using Kind = SessionSnapshot::TranscriptItem::Kind;

#define CHECK(expr)                                                                    \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #expr);    \
            std::exit(1);                                                              \
        }                                                                              \
    } while (false)

constexpr std::string_view kUnfinished = "Continue the unfinished request below";
const std::string kTold = "Ada's tools are unavailable. Codex could not load the nexus toolbox: handshake failed [email]";

std::string status(const std::string& server, const std::string& thread, const std::string& state) {
    return R"({"method":"mcpServer/startupStatus/updated","params":{"threadId":")" + thread + R"(","name":")" + server +
           R"(","status":")" + state + R"(","failureReason":null,"error":"handshake failed\npat@example.org"}})";
}

struct Rig : rpc_rig::Rig {
    explicit Rig(const char* name) : rpc_rig::Rig(Harness::Codex, name) {
        CHECK(ok);
        mgr->set_failure_words([](const DriverSessionManager::FailureFacts& f) {     // driver_messages.star's
            return f.id == "toolbox_failed" ? "Ada's tools are unavailable. " + f.cause : std::string();
        });
    }
    std::size_t entries(Kind kind, const std::string& words) const {
        std::size_t n = 0;
        for (const auto& t : snap().transcript) n += t.kind == kind && t.text.rfind(words, 0) == 0;
        return n;
    }
    // Polls until so many prompts were written, or for the time all the waits of a failing start take.
    void until_starts(std::size_t n) {
        for (int i = 0; i < 400 && starts.size() < n; ++i) {
            now += 1000;
            CHECK(poll());
        }
    }
};

void test_the_turn_fails_and_the_prompt_goes_on() {
    Rig r("codex-tools-turn");
    CHECK(r.submit("water the roses", false) && r.starts.size() == 1);
    CHECK(r.say(status("nexus", "root", "failed")));
    CHECK(r.snap().open_turn == 0 && r.snap().last_turn_errored && r.entries(Kind::Notice, kTold) == 1);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].text == "water the roses" && r.snap().queue[0].unfinished);
    r.until_starts(2);
    CHECK(r.starts.size() == 2 && r.starts[1].text.find(kUnfinished) != std::string::npos);
    CHECK(r.starts[1].text.find("water the roses") != std::string::npos);
    CHECK(r.snap().open_turn != 0 && r.snap().queue.empty());
    CHECK(r.entries(Kind::UserPrompt, "water the roses") == 1);
    // This one has its tools.
    CHECK(r.say(r.start_answer(r.starts[1].id, "t2")) && r.say(r.started("t2")));
    CHECK(r.say(status("nexus", "root", "ready")) && r.say(r.says("t2", "Done")) && r.say(r.completed("t2")));
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && !r.snap().last_turn_errored && r.ai_text() == "Done|");
}

// Failing each time it is tried so many times in a row and no more; the prompt still waits, and the next one tries again.
void test_never_for_ever() {
    Rig r("codex-tools-always");
    CHECK(r.submit("water the roses", false));
    for (std::size_t n = 1; n <= 10; ++n) {
        r.until_starts(n);
        if (r.starts.size() < n) break;
        CHECK(r.say(status("nexus", "root", "failed")));
    }
    CHECK(r.starts.size() == 3 && r.snap().starts_held && r.entries(Kind::Notice, "nexus stopped starting ada's driver") == 1);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].text == "water the roses");
    CHECK(r.submit("and the tulips", false));
    r.until_starts(4);
    CHECK(r.starts.size() == 4 && r.starts[3].text.find("water the roses") != std::string::npos);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].text == "and the tulips");
}

// Another server's failure, a sub-agent's, and nexus's own coming up are no failure of the turn.
void test_what_is_no_failure() {
    Rig r("codex-tools-other");
    CHECK(r.submit("water the roses", false));
    for (const auto& line : {status("other", "root", "failed"), status("nexus", "child", "failed"),
                             status("nexus", "root", "starting"), status("nexus", "root", "ready")}) {
        CHECK(r.say(line) && r.snap().open_turn != 0 && r.snap().transcript.size() == 1);
    }
}

// Before any turn is open: told all the same, and the next prompt has a fresh driver.
void test_between_turns() {
    Rig r("codex-tools-idle");
    CHECK(r.say(status("nexus", "root", "failed")));
    CHECK(r.entries(Kind::Notice, kTold) == 1 && r.starts.empty());
    CHECK(r.submit("water the roses", false));
    r.until_starts(1);
    CHECK(r.starts.size() == 1 && r.starts[0].text.find("water the roses") != std::string::npos && r.snap().open_turn != 0);
}

// Said before the thread's open is answered, with a prompt that waits for it.
void test_while_the_thread_opens() {
    Rig r("codex-tools-boot");
    bool fails = true;
    std::vector<std::string> prompts;
    r.host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        JsonValue v;
        if (!parse_json(line, v).is_ok() || !v.get_str("method") || !v.get("id")) return {};
        const std::string id = v.get("id")->dump(), method = *v.get_str("method");
        if (method == "account/read")
            return {muse_answers::result(id, R"({"account":{"type":"chatgpt","planType":"plus"}})")};
        if (method == "thread/start" || method == "thread/resume") {
            if (fails) return {status("nexus", "root", "failed")};
            return {muse_answers::result(id, R"({"thread":{"id":"root"}})")};
        }
        if (method == "turn/start") {
            prompts.push_back(rpc_rig::Rig::text_of(v));
            return {};
        }
        return {muse_answers::result(id, "{}")};
    });
    CHECK(r.say(status("nexus", "root", "failed")));     // the first driver goes, and the next has no thread yet
    CHECK(r.submit("water the roses", false));
    for (int i = 0; i < 60 && r.entries(Kind::Notice, kTold) < 2; ++i) {
        r.now += 1000;
        CHECK(r.poll());
    }
    CHECK(r.entries(Kind::Notice, kTold) == 2 && prompts.empty());
    CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].text == "water the roses");
    fails = false;
    for (int i = 0; i < 400 && prompts.empty(); ++i) {
        r.now += 1000;
        CHECK(r.poll());
    }
    CHECK(prompts.size() == 1 && prompts[0].find("water the roses") != std::string::npos && r.snap().open_turn != 0);
}

}  // namespace

int main() {
    test_the_turn_fails_and_the_prompt_goes_on();
    test_never_for_ever();
    test_what_is_no_failure();
    test_between_turns();
    test_while_the_thread_opens();
    std::printf("codex_tools_failed_test: ok\n");
    return 0;
}
