// The person's /goal (app/drivers/goal_command.cpp): what each harness is written, in which place, what the conversation
// shows, what a stop leaves owed, and the text of a kept goal sent again. The codex answers are 0.167.2's shapes
// (drivers/rpc/fixtures). Mock processes only: no real time, sockets or network.
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
using Kind = SessionSnapshot::TranscriptItem::Kind;

int g_checks = 0;

#define CHECK(x)                                                                    \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(x)) {                                                                 \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x);    \
            std::abort();                                                           \
        }                                                                           \
    } while (0)

const char* const kResult = R"({"type":"result","subtype":"success","is_error":false,"result":"r"})";
constexpr std::uint64_t kEvery = 300'000;

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> lines;     // what the driver was written, but for its start's
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1000;

    explicit Rig(Harness harness) {
        host.set_reply_handler([this, harness](std::string_view line) -> std::vector<std::string> {
            lines.emplace_back(line);
            if (harness != Harness::Codex) return {};
            // Codex opens its thread.
            if (line.find("\"initialize\"") != std::string_view::npos && line.find("\"id\"") != std::string_view::npos)
                return {R"({"id":)" + id_of(line) + R"(,"result":{"userAgent":"codex"}})"};
            if (line.find("\"thread/start\"") != std::string_view::npos)
                return {R"({"id":)" + id_of(line) + R"(,"result":{"thread":{"id":"th"}}})"};
            return {};
        });
        CHECK(st::Store::open(mem, "goal", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return true; });
        SessionConfig cfg;
        cfg.session_id = "1";
        cfg.ai_name = "ada";
        cfg.harness = harness;
        cfg.binary = "/bin/driver";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    static std::string id_of(std::string_view line) {
        const auto at = line.find("\"id\":") + 5;
        return std::string(line.substr(at, line.find_first_of(",}", at) - at));
    }
    const SessionSnapshot& snap() const { return *mgr->session("1"); }
    void send(const std::string& text) { CHECK(mgr->submit_prompt("1", text, nullptr, false, ++now).is_ok()); }
    void goal(const std::string& text) { CHECK(mgr->set_goal("1", text, kEvery, ++now).is_ok()); }
    void say(const std::string& line) {
        host.enqueue_stdout_all(line);
        poll();
    }
    void poll() { CHECK(mgr->poll_session("1", 0, ++now).is_ok()); }
    void claude_says(const std::string& text) {
        say(R"({"type":"system","subtype":"local_command_output","content":")" + text + "\"}");
    }
    std::size_t count(std::string_view text) const {
        std::size_t n = 0;
        for (const auto& l : lines) {
            if (l.find("appendSystemPrompt") == std::string::npos && l.find(text) != std::string::npos) ++n;
        }
        return n;
    }
    std::string shown() const {
        std::string out;
        for (const auto& t : snap().transcript) {
            if (t.kind == Kind::UserPrompt) out += t.text + "|";
        }
        return out;
    }
};

// Claude: the command alone, in its place in the queue, never joined with a neighbour; shown once Claude holds it.
void test_claude_is_given_the_command() {
    Rig r(Harness::Claude);
    r.send("one");
    r.goal("win the match");
    r.send("two");
    CHECK(r.count("/goal") == 0 && r.snap().goal.empty());
    CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());     // an empty Enter joins prompts, not commands
    r.say(kResult);
    CHECK(r.count(R"("content":"/goal win the match")") == 1);
    CHECK(r.snap().goal.empty());
    r.claude_says("Goal set: win the match");
    CHECK(r.snap().goal == "win the match" && r.snap().goal_next_ms == 0);
    r.say(kResult);
    CHECK(r.count(R"("content":"two")") == 1);
    CHECK(r.shown() == "one|/goal win the match|two|");
    r.say(kResult);
    r.goal("");
    CHECK(r.count(R"("content":"/goal clear")") == 1 && r.snap().goal == "win the match");
    r.claude_says("Goal cleared: win the match");
    CHECK(r.snap().goal.empty());
    CHECK(r.shown() == "one|/goal win the match|two|");         // a clear is no bubble
    // Never repeated by nexus.
    CHECK(r.mgr->remind_goal("1", kEvery, r.now + 10 * kEvery).is_ok());
    CHECK(r.count("/goal win") == 1);
}

// What nexus owes the AI goes with its next prompt, not before a command, which would no longer be one.
void test_nothing_goes_before_a_command() {
    Rig r(Harness::Claude);
    r.send("one");
    r.host.exit_all(1);
    r.poll();
    CHECK(r.snap().return_owed == 1);
    r.goal("win");
    CHECK(r.count(R"("content":"/goal win")") == 1);
    r.say(kResult);
    CHECK(r.snap().return_owed == 1);
    r.send("two");
    CHECK(r.lines.back().find("RETURNED") != std::string::npos);
}

// The person's stop ends it: none is shown, whatever Claude still says, and it is cleared there right before their next
// prompt, over a restart of the server too. A goal they set instead takes its place.
void test_a_stop_ends_it() {
    for (const bool another : {false, true}) {
        Rig r(Harness::Claude);
        r.goal("win");
        r.claude_says("Goal set: win");
        r.say(kResult);
        CHECK(r.mgr->blank_slate("1").is_ok());
        CHECK(r.snap().goal.empty() && r.snap().goal_clear_owed);
        r.goal("");                                             // nothing more to clear, and nothing is started
        CHECK(r.count("/goal clear") == 0 && r.snap().stopped_by_person);
        r.claude_says("Goal set: win");
        CHECK(r.snap().goal.empty());
        r.mgr->shutdown();
        CHECK(DriverSessionManager::open(*r.store, r.host, "srv1", "/srv", r.mgr).is_ok());
        r.mgr->set_admin_authority([](const std::string&) { return true; });
        CHECK(r.snap().goal_clear_owed);
        if (another) {
            r.goal("draw");
            CHECK(r.count("/goal clear") == 0 && r.count(R"("content":"/goal draw")") == 1);
            continue;
        }
        r.send("next");
        CHECK(r.count(R"("content":"/goal clear")") == 1 && r.count(R"("content":"next")") == 0);
        r.claude_says("Goal cleared: win");
        r.say(kResult);
        CHECK(r.count(R"("content":"next")") == 1);
        CHECK(r.shown() == "/goal win|next|");
    }
}

// Taken by the harness, and stopped before it said so: the goal may stand there, and is cleared all the same.
void test_a_stop_while_it_is_set() {
    Rig r(Harness::Claude);
    r.goal("win");
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.snap().goal_clear_owed);
}

// Codex: a request on the thread, in its place, outside any turn; the answer is read by its id.
void test_codex_is_asked_on_its_thread() {
    Rig r(Harness::Codex);
    r.goal("win");
    for (int i = 0; i < 4 && r.count("thread/goal/set") == 0; ++i) r.poll();
    CHECK(r.count("thread/goal/set") == 1 && r.count("turn/start") == 0);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && r.snap().goal.empty());
    CHECK(r.lines.back().find(R"("objective":"win")") != std::string::npos);
    r.say(R"({"id":)" + Rig::id_of(r.lines.back()) +
          R"(,"result":{"goal":{"threadId":"th","objective":"win","status":"active","createdAt":1,"updatedAt":1,"timeUsedSeconds":0,"tokensUsed":0}}})");
    CHECK(r.snap().goal == "win");
    r.send("one");
    r.goal("");
    CHECK(r.count("thread/goal/clear") == 0);       // behind the open turn
    r.say(R"({"method":"turn/completed","params":{"threadId":"th","turn":{"id":"t1","status":"completed"}}})");
    CHECK(r.count("thread/goal/clear") == 1);
    r.say(R"({"id":)" + Rig::id_of(r.lines.back()) + R"(,"result":{"cleared":true}})");
    CHECK(r.snap().goal.empty());
    // Refused: nothing is shown and nothing said.
    r.goal("lose");
    r.say(R"({"id":)" + Rig::id_of(r.lines.back()) + R"(,"error":{"code":-32600,"message":"goals are off"}})");
    CHECK(r.snap().goal.empty());
    CHECK(r.shown() == "/goal win|one|/goal lose|");
}

// A harness with no goals of its own: the text goes now, and again when due, once however late, never while it waits,
// while the person has stopped the AI, or after it is cleared.
void test_a_kept_goal_is_sent_again() {
    Rig r(Harness::Mock);
    const auto done = [&] {
        proto::Done d;
        d.turn = r.snap().open_turn;
        d.outcome = proto::Outcome::Ok;
        r.say(proto::encode_driver_message(d));
    };
    const auto due = [&](std::uint64_t later) {
        r.now += later;
        CHECK(r.mgr->remind_goal("1", kEvery, r.now).is_ok());
    };
    r.goal("win");
    CHECK(r.snap().goal == "win" && r.snap().open_turn == 1 && r.count("win") == 1);
    CHECK(r.shown() == "win|");
    due(kEvery / 2);
    CHECK(r.count("win") == 1 && r.snap().queue.empty());
    due(3 * kEvery);
    CHECK(r.snap().queue.size() == 1);
    due(2 * kEvery);
    CHECK(r.snap().queue.size() == 1);              // it waits already
    done();
    CHECK(r.count("win") == 2 && r.shown() == "win|");
    done();
    CHECK(r.mgr->clear_session_context("1").is_ok());
    CHECK(r.snap().goal == "win");                  // /clear leaves nexus's own standing
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.snap().goal.empty() && !r.snap().goal_clear_owed);
    due(2 * kEvery);
    CHECK(r.count("win") == 2);
    r.goal("draw");
    due(2 * kEvery);
    CHECK(r.snap().queue.size() == 1);
    r.goal("");
    CHECK(r.snap().goal.empty() && r.snap().queue.empty());
}

} // namespace

int main() {
    test_claude_is_given_the_command();
    test_nothing_goes_before_a_command();
    test_a_stop_ends_it();
    test_a_stop_while_it_is_set();
    test_codex_is_asked_on_its_thread();
    test_a_kept_goal_is_sent_again();
    std::printf("goal command: %d checks passed\n", g_checks);
}
