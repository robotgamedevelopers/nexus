// The person's /goal (app/drivers/goal_command.cpp): what each harness is written, in which place, what the conversation
// shows, what a stop leaves owed, and the text of a kept goal sent again. The codex answers are 0.167.2's shapes
// (drivers/rpc/fixtures). Mock processes only: no real time, sockets or network.
#include "sessions.h"
#include "muse_answers.h"
#include "sync/session_called.h"

#include "bus_given.h"

#include <functional>
#include <algorithm>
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

std::string called_name(const st::Store& store) {
    nexus::app::sync::CalledNames names;
    CHECK(nexus::app::sync::load_called_names(store, "1", names));
    return nexus::app::sync::called_label(names);
}

const char* const kResult = R"({"type":"result","subtype":"success","is_error":false,"result":"r"})";
constexpr std::uint64_t kEvery = 300'000;

// The mock host with a pipe that says, as the real one does, that a process that is gone was written nothing.
class SaysUnwritten final : public ProcessHost {
public:
    explicit SaysUnwritten(MockProcessHost& inner) : inner_(inner) {}
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& fds, std::unique_ptr<ProcessHandle>& out) override {
        std::unique_ptr<ProcessHandle> h;
        const Status s = inner_.spawn(spec, fds, h);
        if (s.is_ok()) out = std::make_unique<Handle>(std::move(h));
        return s;
    }

private:
    class Handle final : public ProcessHandle {
    public:
        explicit Handle(std::unique_ptr<ProcessHandle> h) : h_(std::move(h)) {}
        Status write_line(std::string_view line) override { return h_->write_line(line); }
        ProcessWriteResult write_line_with_evidence(std::string_view line) override {
            const bool gone = h_->poll_exit().exited;
            return {h_->write_line(line), gone};
        }
        Status close_stdin() override { return h_->close_stdin(); }
        Status read_lines(int t, std::vector<std::string>& l, bool& eof) override { return h_->read_lines(t, l, eof); }
        ProcessExit poll_exit() override { return h_->poll_exit(); }
        Status terminate(bool force) override { return h_->terminate(force); }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        std::unique_ptr<ProcessHandle> h_;
    };
    MockProcessHost& inner_;
};

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> lines;     // what the driver was written, but for its start's
    MockProcessHost host;
    SaysUnwritten pipe{host};
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1000;
    std::function<void(std::string_view)> on_line;      // as the driver is given it

    explicit Rig(Harness harness, const char* home = nullptr, bool says_unwritten = false) {
        host.ends_on_eof = true;
        host.set_reply_handler([this, harness](std::string_view line) -> std::vector<std::string> {
            lines.emplace_back(line);
            if (on_line) on_line(line);
            // Grok opens its session.
            if (harness == Harness::Grok && (line.find("\"session/new\"") != std::string_view::npos ||
                                             line.find("\"session/load\"") != std::string_view::npos))
                return {R"({"jsonrpc":"2.0","id":)" + id_of(line) + R"(,"result":{"sessionId":"s1"}})"};
            if (harness != Harness::Codex) return {};
            // Codex opens its thread.
            if (line.find("\"initialize\"") != std::string_view::npos && line.find("\"id\"") != std::string_view::npos)
                return {R"({"id":)" + id_of(line) + R"(,"result":{"userAgent":"codex"}})"};
            if (line.find("\"account/read\"") != std::string_view::npos)
                return {R"({"id":)" + id_of(std::string(line)) + R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})"};
            if (line.find("\"thread/start\"") != std::string_view::npos || line.find("\"thread/resume\"") != std::string_view::npos)
                return {R"({"id":)" + id_of(line) + R"(,"result":{"thread":{"id":"th"}}})"};
            return {};
        });
        CHECK(st::Store::open(mem, "goal", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, says_unwritten ? static_cast<ProcessHost&>(pipe) : host, "srv1", "/srv", mgr).is_ok());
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
        if (home != nullptr) {      // Grok writes its room at each start: a home of the test's own
            const auto dir = std::filesystem::current_path() / home;
            std::filesystem::remove_all(dir);
            std::filesystem::create_directory(dir);
            std::filesystem::permissions(dir, std::filesystem::perms::owner_all);
            cfg.account_home = dir.string();
        }
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    static std::string id_of(std::string_view line) {
        const auto at = line.find("\"id\":") + 5;
        return std::string(line.substr(at, line.find_first_of(",}", at) - at));
    }
    // The id of the last session/prompt written.
    std::string prompt_id() const {
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            if (it->find("\"session/prompt\"") != std::string::npos) return id_of(*it);
        }
        return "0";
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
    // The turn ends with every message written into it taken in, and the next opens with `next`.
    void done(std::string_view next) {
        for (const auto& l : lines) {
            const auto at = l.find("\"uuid\":\"");
            if (at == std::string::npos) continue;
            const auto from = at + 8;
            host.enqueue_stdout_all(R"({"type":"command_lifecycle","state":"completed","command_uuid":")" +
                                    l.substr(from, l.find('"', from) - from) + R"("})");
        }
        say(kResult);
        CHECK(lines.back().find(next) != std::string::npos);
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

// Claude: the command alone, into the turn that runs or as the next one, never joined with a prompt; shown once Claude
// holds it. A goal is one long turn there, so its clear has to reach it.
void test_claude_is_given_the_command() {
    Rig r(Harness::Claude);
    r.goal("win the match");
    CHECK(r.count(R"("content":"/goal win the match")") == 1 && r.snap().open_turn == 1);
    CHECK(r.snap().goal.empty());
    r.claude_says("Goal set: win the match");
    CHECK(r.snap().goal == "win the match" && r.snap().goal_next_ms == 0);
    r.send("two");
    r.goal("");
    CHECK(r.count(kGoalClear) == 1 && r.snap().open_turn == 1);         // now, not behind the goal's own turn
    r.claude_says("Goal cleared: win the match");
    CHECK(r.snap().goal.empty());
    r.done(R"("content":"two")");
    r.goal("draw");
    CHECK(r.count("/goal draw") == 1 && r.snap().open_turn == 2);
    // Not taken into that turn: it is the next one, a command still, and its entry is not shown twice.
    r.say(kResult);
    r.say(kResult);
    CHECK(r.snap().open_turn == 3 && r.count("/goal draw") == 2);
    CHECK(r.shown() == "/goal win the match|two|/goal draw|");          // a clear is no bubble
    // Never repeated by nexus.
    CHECK(r.mgr->remind_goal("1", kEvery, r.now + 10 * kEvery).is_ok());
    CHECK(r.count("/goal draw") == 2);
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
// prompt or goal, over a restart of the server too.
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
            CHECK(r.count(kGoalClear) == 1 && r.count("/goal draw") == 0);
            r.claude_says("Goal cleared: win");
            r.say(kResult);
            CHECK(r.count(R"("content":"/goal draw")") == 1);
            r.claude_says("Goal set: draw");
            CHECK(r.snap().goal == "draw" && !r.snap().goal_clear_owed);
            continue;
        }
        r.send("next");
        CHECK(r.count(R"("content":"/goal clear")") == 1 && r.count("next\"") == 0);
        r.claude_says("Goal cleared: win");
        r.say(kResult);
        CHECK(r.count("next\"") == 1);
        CHECK(r.shown() == "/goal win|next|");
    }
}

// The clear is owed until it is carried out: the driver that had it is gone, or could not start; and while another AI's
// message, which ended the stop's hold, has the turn, the person's prompt waits for it all the same.
void test_the_clear_is_owed_until_done() {
    Rig r(Harness::Claude);
    r.goal("win");
    r.claude_says("Goal set: win");
    r.say(kResult);
    CHECK(r.mgr->blank_slate("1").is_ok());
    r.send("next");
    CHECK(r.count(kGoalClear) == 1 && r.snap().goal_clear_owed);
    r.host.exit_all(1);
    r.poll();
    r.send("again");
    CHECK(r.count(kGoalClear) == 2 && r.count("next\"") == 0 && r.count("again\"") == 0);
    r.claude_says("Goal cleared: win");
    CHECK(!r.snap().goal_clear_owed);
    r.done("next");
    CHECK(r.count(kGoalClear) == 2);

    Rig m(Harness::Claude);
    m.goal("win");
    m.claude_says("Goal set: win");
    m.say(kResult);
    CHECK(m.mgr->blank_slate("1").is_ok());
    CHECK(m.mgr->submit_prompt("1", "mail", nullptr, true, ++m.now).is_ok());
    CHECK(m.mgr->end_stop_by_person("1", ++m.now).is_ok());       // prompted in another of the AI's sessions
    CHECK(m.count("mail\"") == 1 && m.count(kGoalClear) == 0);
    m.send("next");
    m.done(kGoalClear);
    CHECK(m.count("next\"") == 0);
    // Said nothing of: a clear whose turn ended is carried out.
    m.done("next");
    CHECK(!m.snap().goal_clear_owed);
}

// Refused, or never answered: nothing is shown, and the AI is told before its next prompt, which shows it to nobody.
void test_a_refusal_is_told_to_the_ai() {
    Rig r(Harness::Claude);
    r.send("one");
    r.goal("win");
    r.claude_says("Goals are off");
    r.claude_says("Compacted");                 // no answer to a goal command
    CHECK(r.snap().goal.empty());
    r.send("two");
    r.done("two");                              // the turn it was refused in had not told the AI
    CHECK(r.lines.back().find("did not take the goal command: Goals are off. No goal is set.") != std::string::npos);
    CHECK(r.count("Compacted") == 0 && r.shown().find("Goals are off") == std::string::npos);
    r.done("two");
    r.send("three");
    CHECK(r.lines.back().find("Goals are off") == std::string::npos);      // told once
    r.done("three");
    r.goal("draw");
    r.say(kResult);
    r.send("four");
    CHECK(r.lines.back().find("without running its /goal command") != std::string::npos);
    r.done("four");
    r.claude_says("Compacted");                 // idle, and long after it: no answer to that goal
    CHECK(r.snap().note_owed.empty());
    // A long reason is cut between characters.
    r.goal("lose");
    r.claude_says(std::string(399, 'x') + "\u00e9\u00e9");
    CHECK(r.snap().note_owed.find(std::string(399, 'x') + ". No goal") != std::string::npos);
}

// Written into a turn that hits a limit, it waits for the next one, a command still; into one whose driver goes, the person
// is told that it may not have arrived.
void test_a_goal_in_a_turn_that_fails() {
    Rig r(Harness::Claude);
    r.send("one");
    r.goal("win");
    r.say(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":1900000000}})");
    r.say(R"({"type":"result","subtype":"error_during_execution","is_error":true})");
    CHECK(r.snap().open_turn == 0 && r.snap().credits.out());      // its one failed result ends it, and says the limit
    CHECK(r.snap().queue.size() == 2 && r.snap().queue.front().unfinished);     // what the limit cut goes first
    CHECK(r.snap().queue.back().command && r.snap().queue.back().text == "/goal win");
    CHECK(r.shown() == "one|/goal win|");
    Rig g(Harness::Claude);
    g.send("one");
    g.goal("win");
    g.host.exit_all(1);
    g.poll();
    CHECK(g.snap().queue.empty() && g.snap().transcript.back().text.find("may not have reached ada") != std::string::npos);
}

// Another harness: a goal that waited for the old one is kept by nexus for one that holds none, never sent as a word.
void test_a_waiting_goal_and_another_harness() {
    Rig r(Harness::Grok, "goal-command-home");
    r.send("one");
    for (int i = 0; i < 8 && r.snap().open_turn == 0; ++i) r.poll();
    r.goal("win");
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().command);
    CHECK(r.mgr->set_account("1", {{"m", Harness::Mock, "/bin/mock", "", {}, {}}, "", "", {}, false}, ++r.now).is_ok());
    r.say(R"({"jsonrpc":"2.0","id":)" + r.prompt_id() + R"(,"result":{"stopReason":"end_turn"}})");
    r.poll();
    CHECK(r.snap().config.harness == Harness::Mock && r.snap().queue.empty());
    CHECK(r.snap().goal == "win" && r.count("/goal win") == 0);
    CHECK(r.mgr->remind_goal("1", kEvery, ++r.now).is_ok());
    CHECK(r.lines.back().find("win") != std::string::npos);
}

// The tool friends read of an AI is a tool's name: Claude's is one; Grok's call names itself by a title its model wrote.
void test_a_title_is_no_tools_name() {
    Rig g(Harness::Grok, "goal-command-title");
    g.send("one");
    for (int i = 0; i < 8 && g.snap().open_turn == 0; ++i) g.poll();
    CHECK(g.snap().open_turn != 0);
    const auto heard = g.snap().heard;
    g.say(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s1","update":{"sessionUpdate":"tool_call","toolCallId":"c1","kind":"execute","title":"cat /work/private.txt"}}})");
    CHECK(g.snap().heard > heard && g.snap().tool.empty());
    Rig c(Harness::Claude);
    c.send("one");
    c.say(R"({"type":"assistant","message":{"id":"m","content":[{"type":"tool_use","id":"t1","name":"Bash","input":{"command":"cat /work/private.txt"}}]}})");
    CHECK(c.snap().tool == "Bash");
}

// Taken by the harness, and stopped before it said so: the goal may stand there, and is cleared all the same.
void test_a_stop_while_it_is_set() {
    Rig r(Harness::Claude);
    r.goal("win");
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.snap().goal_clear_owed);
}

// A goal that waited is in the store until Codex has been given it: a server that dies before has it still.
void test_codex_has_it_before_the_store_forgets() {
    Rig r(Harness::Codex);
    bool given = false, kept = false;
    r.on_line = [&](std::string_view line) {
        if (line.find("find the bug") == std::string_view::npos) return;
        given = true;
        const auto record = whole_session_record(*r.store, "1");
        SessionSnapshot stored;
        CHECK(record && decode_session_record(st::ByteSpan(record->value), stored).is_ok());
        kept = std::any_of(stored.queue.begin(), stored.queue.end(), [](const auto& q) { return q.command && q.text == "/goal find the bug"; });
    };
    r.goal("find the bug");
    for (int i = 0; i < 6 && !given; ++i) r.poll();
    CHECK(given && kept);
    CHECK(r.snap().queue.empty());
}

// Codex: a request on the thread, in its place, outside any turn; the answer is read by its id.
void test_codex_is_asked_on_its_thread() {
    Rig r(Harness::Codex);
    r.goal("win");
    for (int i = 0; i < 8 && r.count("thread/goal/set") == 0; ++i) r.poll();
    CHECK(r.count("thread/goal/set") == 1 && r.count("turn/start") == 0);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && r.snap().goal.empty());
    CHECK(r.lines.back().find(R"("objective":"win")") != std::string::npos);
    r.say(R"({"id":)" + Rig::id_of(r.lines.back()) +
          R"(,"result":{"goal":{"threadId":"th","objective":"win","status":"active","createdAt":1,"updatedAt":1,"timeUsedSeconds":0,"tokensUsed":0}}})");
    CHECK(r.snap().goal == "win");
    r.send("one");
    r.goal("");
    CHECK(r.count("thread/goal/clear") == 1 && r.snap().open_turn != 0);       // at once, whatever runs
    r.say(R"({"id":)" + Rig::id_of(r.lines.back()) + R"(,"result":{"cleared":true}})");
    CHECK(r.snap().goal.empty());
    // Refused: nothing is shown and nothing said.
    r.goal("lose");
    r.say(R"({"id":)" + Rig::id_of(r.lines.back()) + R"(,"error":{"code":-32600,"message":"goals are off"}})");
    CHECK(r.snap().goal.empty());
    CHECK(r.shown() == "/goal win|one|/goal lose|");
    // The person's stop is told to Codex with it: its goal may start a turn by itself at any moment.
    r.goal("win");
    r.say(R"({"id":)" + Rig::id_of(r.lines.back()) +
          R"(,"result":{"goal":{"threadId":"th","objective":"win","status":"active","createdAt":1,"updatedAt":1,"timeUsedSeconds":0,"tokensUsed":0}}})");
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.count("thread/goal/clear") == 2 && r.snap().goal.empty() && r.snap().goal_clear_owed);
    for (auto it = r.lines.rbegin(); it != r.lines.rend(); ++it) {
        if (it->find("thread/goal/clear") == std::string::npos) continue;
        r.say(R"({"id":)" + Rig::id_of(*it) + R"(,"result":{"cleared":true}})");
        break;
    }
    CHECK(!r.snap().goal_clear_owed);
    // Stopped before Codex has answered: the clear goes all the same.
    r.say(R"({"method":"turn/completed","params":{"threadId":"th","turn":{"id":"t1","status":"interrupted"}}})");
    CHECK(r.snap().open_turn == 0 && !r.snap().driver_alive);
    r.goal("late");
    for (int i = 0; i < 8 && r.count(R"("objective":"late")") == 0; ++i) r.poll();
    CHECK(r.count(R"("objective":"late")") == 1 && r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.count("thread/goal/clear") == 3 && r.snap().goal_clear_owed && !r.snap().driver_alive);
    // Its driver ended before it could say so: the fresh one clears it before the next prompt.
    r.send("two");
    for (int i = 0; i < 8 && r.count("turn/start") < 2; ++i) r.poll();
    CHECK(r.host.spawned_specs().size() == 3 && r.count("turn/start") == 2);
    CHECK(r.count("thread/goal/clear") == 4 && r.lines.back().find("turn/start") != std::string::npos);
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

// Ready after a restart, the AI waits for the person's prompt, and "/goal clear" is none: another AI's message still waits.
void test_a_clear_is_no_prompt() {
    Rig r(Harness::Claude);
    r.send("one");
    r.say(kResult);
    CHECK(r.mgr->restart_driver("1", ++r.now).is_ok());
    for (int i = 0; i < 8 && !r.snap().await_person; ++i)
        r.say(R"({"type":"control_response","response":{"subtype":"success","request_id":"init-1","response":{}}})");
    CHECK(r.snap().await_person && !r.snap().stopped_by_person);
    CHECK(r.mgr->submit_prompt("1", "bob's message", nullptr, true, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1);
    r.goal("");
    r.poll();
    CHECK(r.snap().await_person && r.snap().open_turn == 0 && r.snap().queue.size() == 1);
    CHECK(r.count("/goal clear") == 0);
}

// What the outbox hands over is in the session's record, with the outbox's name for it, before the driver is given a byte:
// a server that dies at any point neither loses it nor sends it twice (bus_given.h).
void test_the_record_names_what_the_person_sent() {
    const auto open = [](Rig& r) {
        r.mgr->shutdown();
        CHECK(DriverSessionManager::open(*r.store, r.host, "srv1", "/srv", r.mgr).is_ok());
    };
    Rig r(Harness::Claude);
    std::vector<std::string> at_line;
    r.on_line = [&](std::string_view line) {
        for (const char* text : {"\"one\"", "/goal clear", "/goal draw"}) {
            if (line.find("appendSystemPrompt") == std::string_view::npos && line.find(text) != std::string_view::npos)
                at_line.push_back(person_given(*r.store, "1"));
        }
    };
    r.mgr->person_gives("1", "a");
    r.send("one");
    CHECK(at_line == std::vector<std::string>{"a"});
    r.mgr->person_gives("1", "b");      // behind the open turn: in the queue
    r.send("two");
    CHECK(r.mgr->person_gave("1", "b") && !r.mgr->person_gave("1", "a") && !r.mgr->person_gave("1", ""));
    r.mgr->person_gives({}, {});
    r.send("not the outbox's");
    CHECK(r.mgr->person_gave("1", "b"));
    open(r);
    const auto& queue = r.snap().queue;
    CHECK(r.mgr->person_gave("1", "b"));
    CHECK(std::count_if(queue.begin(), queue.end(), [](const auto& q) { return q.text == "two"; }) + r.count("\"two\"") == 1);

    // Refused: it is nowhere, and the record does not say otherwise.
    r.mgr->person_gives("1", "c");
    CHECK(!r.mgr->submit_prompt("1", "", nullptr, false, ++r.now).is_ok());
    CHECK(!r.mgr->person_gave("1", "c"));

    // nexus's own clear goes before the goal: only the goal is what the person sent.
    Rig m(Harness::Claude);
    m.goal("win");
    m.claude_says("Goal set: win");
    m.say(kResult);
    CHECK(m.mgr->blank_slate("1").is_ok());
    CHECK(m.mgr->submit_prompt("1", "mail", nullptr, true, ++m.now).is_ok());
    CHECK(m.mgr->end_stop_by_person("1", ++m.now).is_ok());
    CHECK(m.snap().open_turn != 0 && m.snap().goal_clear_owed);
    std::vector<std::string> goals;
    m.on_line = [&](std::string_view line) {
        if (line.find("/goal ") != std::string_view::npos) goals.push_back(person_given(*m.store, "1"));
    };
    m.mgr->person_gives("1", "g");
    m.goal("draw");
    CHECK((goals == std::vector<std::string>{"", "g"}));

    // Codex's goal is written first and stored after.
    Rig x(Harness::Codex);
    x.send("hello");
    for (int i = 0; i < 6 && x.snap().open_turn == 0; ++i) x.poll();
    CHECK(x.snap().open_turn != 0);
    x.mgr->person_gives("1", "x");
    x.goal("win");
    CHECK(x.count("thread/goal/set") == 1 && x.mgr->person_gave("1", "x"));
}

// Claude's driver goes while it carries out the clear of a goal the person stopped: the clear is given again before nexus
// tells the AI to go on, whichever server does, or it would go on with that goal.
void test_a_go_on_waits_for_the_clear() {
    for (const bool server_too : {false, true}) {
        Rig r(Harness::Claude);
        r.goal("win");
        r.claude_says("Goal set: win");
        r.say(kResult);
        CHECK(r.mgr->blank_slate("1").is_ok());
        r.send("next");
        CHECK(r.count(kGoalClear) == 1 && r.snap().open_turn != 0);
        r.host.exit_all(1);
        r.poll();
        CHECK(r.snap().open_turn == 0 && r.snap().goal_clear_owed);
        if (server_too) {
            r.mgr->shutdown();
            CHECK(DriverSessionManager::open(*r.store, r.host, "srv1", "/srv", r.mgr).is_ok());
            r.mgr->set_admin_authority([](const std::string&) { return true; });
        }
        for (int i = 0; i < 10 && r.snap().open_turn == 0; ++i) {
            r.now += 5000;
            r.poll();
        }
        CHECK(r.count(kGoalClear) == 2 && r.count("The session was interrupted") == 0);
        r.claude_says("Goal cleared: win");
        r.say(kResult);
        CHECK(r.count(kGoalClear) == 2 && r.count("The session was interrupted") == 1);
        r.say(kResult);
        CHECK(r.count("next\"") == 1 && r.count("The session was interrupted") == 1);
    }
}

// The same when it was the login that ended the turn, and has landed again.
void test_a_login_that_lands_clears_first() {
    Rig r(Harness::Claude);
    r.goal("win");
    r.claude_says("Goal set: win");
    r.say(kResult);
    CHECK(r.mgr->blank_slate("1").is_ok());
    r.send("next");
    r.say(R"({"type":"assistant","error":"authentication_failed","message":{"id":"m","content":[{"type":"text","text":"Not logged in"}]}})");
    r.say(R"({"type":"result","subtype":"success","is_error":true,"result":"Not logged in"})");
    CHECK(r.snap().sign_in_held && r.snap().open_turn == 0 && r.snap().goal_clear_owed);
    r.now += 10'000;
    CHECK(r.mgr->resume_after_sign_in("1", r.now).is_ok());
    CHECK(r.count("next\"") == 0);
    CHECK(r.count(kGoalClear) == 2 && r.count("The session was interrupted") == 0);

    // Of another AI's message, which waited for no clear, with nothing behind it.
    Rig m(Harness::Claude);
    m.goal("win");
    m.claude_says("Goal set: win");
    m.say(kResult);
    CHECK(m.mgr->blank_slate("1").is_ok());
    CHECK(m.mgr->submit_prompt("1", "mail", nullptr, true, ++m.now).is_ok());
    CHECK(m.mgr->end_stop_by_person("1", ++m.now).is_ok());
    CHECK(m.count("mail\"") == 1 && m.count(kGoalClear) == 0);
    m.say(R"({"type":"assistant","error":"authentication_failed","message":{"id":"m","content":[{"type":"text","text":"Not logged in"}]}})");
    m.say(R"({"type":"result","subtype":"success","is_error":true,"result":"Not logged in"})");
    CHECK(m.snap().sign_in_held && m.snap().open_turn == 0 && m.snap().queue.empty());
    m.now += 10'000;
    CHECK(m.mgr->resume_after_sign_in("1", m.now).is_ok());
    CHECK(m.count(kGoalClear) == 1 && m.count("The session was interrupted") == 0);
    m.claude_says("Goal cleared: win");
    m.say(kResult);
    CHECK(m.count("The session was interrupted") == 1);
}

// The credits come back: the request the limit cut waits for the clear, as nexus's word to go on does.
void test_the_credits_go_on_waits_for_the_clear() {
    Rig r(Harness::Claude);
    r.goal("win");
    r.claude_says("Goal set: win");
    r.say(kResult);
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.mgr->submit_prompt("1", "mail", nullptr, true, ++r.now).is_ok());
    CHECK(r.mgr->end_stop_by_person("1", ++r.now).is_ok());
    CHECK(r.count("mail\"") == 1 && r.snap().open_turn != 0 && r.snap().goal_clear_owed);
    r.say(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":4000}})");
    r.say(R"({"type":"result","subtype":"error_during_execution","is_error":true})");
    CHECK(r.snap().credits.out() && r.snap().open_turn == 0 && r.count(kGoalClear) == 0);
    r.now = 4000 * 1000ULL + 1;
    bool woke = false;
    CHECK(r.mgr->check_session_credit_reset("1", r.now, woke).is_ok() && woke);
    for (int i = 0; i < 3; ++i) r.poll();
    CHECK(r.count(kGoalClear) == 1 && r.count("Credits have reset") == 0);
    r.claude_says("Goal cleared: win");
    r.say(kResult);
    CHECK(r.count("Continue the unfinished request below") == 1 && r.count("Credits have reset") == 0);
}

// A server that died between a /goal's record and its write: it comes back a command, not shown yet; nexus's own clear comes
// back as itself, which nothing shows.
void test_an_unwritten_command_comes_back_as_one() {
    for (const char* text : {"/goal win", "/goal clear"}) {
        Rig r(Harness::Claude);
        r.send("one");
        SessionSnapshot died = r.snap();
        SessionSnapshot::PendingSteer steer;
        steer.steer_id = 7;
        steer.text = text;
        steer.recovery_text = text;     // what the record keeps of it
        steer.person = true;
        died.pending_steers.push_back(steer);
        r.mgr->shutdown();
        r.mgr.reset();
        const st::Bytes record = encode_session_record(died);
        CHECK(r.store->transact([&](st::Transaction& tx) {
            return tx.put(std::string(DriverSessionManager::kSessionKind), "1", record);
        }).is_ok());
        CHECK(DriverSessionManager::open(*r.store, r.host, "srv1", "/srv", r.mgr).is_ok());
        const auto& queue = r.snap().queue;
        const auto back = std::find_if(queue.begin(), queue.end(), [&](const auto& q) { return q.text == text; });
        CHECK(back != queue.end() && back->command && back->shown == (std::string(text) == kGoalClear));
    }
}

// Another session on the account is answered before the reset: the wake it lets go waits for the clear too, over a server's end.
void test_a_wake_waits_for_the_clear() {
    for (const bool server_too : {false, true}) {
        Rig r(Harness::Claude);
        r.goal("win");
        r.claude_says("Goal set: win");
        r.say(kResult);
        CHECK(r.mgr->blank_slate("1").is_ok());
        CHECK(r.mgr->submit_prompt("1", "mail", nullptr, true, ++r.now).is_ok());
        CHECK(r.mgr->end_stop_by_person("1", ++r.now).is_ok());
        r.say(kResult);
        CHECK(r.count("mail\"") == 1 && r.snap().open_turn == 0 && r.snap().goal_clear_owed && r.count(kGoalClear) == 0);
        std::uint64_t turn = 1;
        CHECK(r.mgr->send_automated_wake("1", "go on now", ++r.now, &turn).is_ok());
        CHECK(turn == 0 && r.count(kGoalClear) == 1 && r.count("go on now") == 0);
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().goes_on);
        if (server_too) {
            r.mgr->shutdown();
            CHECK(DriverSessionManager::open(*r.store, r.host, "srv1", "/srv", r.mgr).is_ok());
            r.mgr->set_admin_authority([](const std::string&) { return true; });
            const auto& queue = r.snap().queue;
            CHECK(std::count_if(queue.begin(), queue.end(), [](const auto& q) { return q.goes_on && q.text == "go on now"; }) == 1);
            for (int i = 0; i < 3 && r.snap().open_turn == 0; ++i) r.poll();
            CHECK(r.count(kGoalClear) == 2 && r.count("go on now") == 0);
        }
        r.claude_says("Goal cleared: win");
        r.say(kResult);
        for (int i = 0; i < 3; ++i) {
            if (r.snap().open_turn != 0) r.say(kResult);
        }
        CHECK(!r.snap().goal_clear_owed && r.count("go on now") == 1);
    }
}

// Asked for twice, it is told once; and it goes before the mail that waits, as with no clear owed.
void test_a_wake_that_waits_is_told_once() {
    Rig r(Harness::Claude);
    r.goal("win");
    r.claude_says("Goal set: win");
    r.say(kResult);
    CHECK(r.mgr->blank_slate("1").is_ok());
    r.host.exit_all(0);
    r.poll();
    r.mgr->set_admin_authority([](const std::string&) { return false; });      // the admin's driver has no wall to be refused
    r.mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&, std::vector<int>&) {
        return Status::refused("no wall yet");
    });
    CHECK(r.mgr->submit_prompt("1", "mail", nullptr, true, ++r.now).is_ok());
    (void)r.mgr->end_stop_by_person("1", ++r.now);
    CHECK(r.snap().open_turn == 0 && r.snap().goal_clear_owed && r.count("mail\"") == 0);
    for (int i = 0; i < 2; ++i) (void)r.mgr->send_automated_wake("1", "go on now", ++r.now, nullptr);
    const auto& queue = r.snap().queue;
    CHECK(std::count_if(queue.begin(), queue.end(), [](const auto& q) { return q.goes_on; }) == 1);
    const auto place = [&](std::string_view text) {
        return std::find_if(queue.begin(), queue.end(), [&](const auto& q) { return q.text == text; }) - queue.begin();
    };
    CHECK(place(kGoalClear) < place("go on now") && place("go on now") < place("mail"));
    // Mail of a cut turn, given again now, goes before neither.
    CHECK(r.mgr->submit_bus_prompt("1", "cut mail", BusGive{1, 42, true, 7, true}).is_ok());
    CHECK(place(kGoalClear) == 0 && place("go on now") == 1 && place("cut mail") == 2 && place("mail") == 3);
}

void finish_turn(Rig& r) {
    proto::Done d;
    d.turn = r.snap().open_turn;
    d.outcome = proto::Outcome::Ok;
    r.say(proto::encode_driver_message(d));
}

void test_a_goal_does_not_name_the_session() {
    Rig r(Harness::Mock);
    r.goal("win");
    CHECK(called_name(*r.store).empty());
    finish_turn(r);
    r.send("Hello there");
    CHECK(called_name(*r.store) == "Hello there");
}

void test_a_stored_line_names_the_session_before_this_prompt() {
    Rig r(Harness::Mock);
    r.send("Plant the tree");
    finish_turn(r);
    CHECK(r.store->transact([&](st::Transaction& tx) {
        return tx.erase(nexus::app::sync::kKindSessionCalled, "1");
    }).is_ok());
    r.send("Water it");
    CHECK(called_name(*r.store) == "Plant the tree");
}

void test_a_slash_line_does_not_name_the_session() {
    Rig r(Harness::Mock);
    r.send("/goal climb the hill");
    CHECK(called_name(*r.store).empty());
    finish_turn(r);
    r.send("Hello there");
    CHECK(called_name(*r.store) == "Hello there");
}

void test_a_harness_name_is_scrubbed() {
    Rig r(Harness::Mock);
    r.send("hello");
    proto::HarnessName named;
    named.text = "sk-ant-api03-fictionalSecretToken9988776655";
    r.say(proto::encode_driver_message(named));
    const auto name = called_name(*r.store);
    CHECK(name.find("sk-ant") == std::string::npos);
    CHECK(name.find("REDACTED") != std::string::npos);
}

void test_a_changed_goal_does_not_name_the_session() {
    Rig r(Harness::Mock);
    r.goal("win");
    finish_turn(r);
    r.goal("draw");
    finish_turn(r);
    r.send("Hello there");
    CHECK(called_name(*r.store) == "Hello there");
}

void test_a_title_is_kept_when_the_read_is_done() {
    Rig r(Harness::Claude, "claude-title-ready");
    ClaudeTitleResult more;
    more.code = ClaudeTitleResult::Code::More;
    more.say = "old title";
    more.state.ai = "old title";
    more.state.said = "old title";
    r.mgr->finish_claude_title("1", "", 0, more);
    CHECK(called_name(*r.store).empty());
    ClaudeTitleResult ready;
    ready.code = ClaudeTitleResult::Code::Ready;
    ready.say = "new title";
    ready.state.ai = "new title";
    ready.state.said = "new title";
    r.mgr->finish_claude_title("1", "", 0, ready);
    CHECK(called_name(*r.store) == "new title");
    std::filesystem::remove_all(std::filesystem::current_path() / "claude-title-ready");
}

void test_an_old_title_does_not_land() {
    {
        Rig r(Harness::Mock);
        ClaudeTitleResult landed;
        landed.code = ClaudeTitleResult::Code::Ready;
        landed.say = "Old title";
        landed.state.said = "Old title";
        r.mgr->finish_claude_title("1", "", 0, landed);
        CHECK(called_name(*r.store).empty());
    }
    {
        Rig r(Harness::Claude, "claude-title-vendor");
        ClaudeTitleResult primed;
        primed.code = ClaudeTitleResult::Code::More;
        primed.state.session = "sess-old";
        primed.state.off = 4;
        r.mgr->finish_claude_title("1", "", 0, primed);
        ClaudeTitleResult landed;
        landed.code = ClaudeTitleResult::Code::Ready;
        landed.say = "Old title";
        landed.state.session = "sess-old";
        landed.state.said = "Old title";
        landed.state.ai = "Old title";
        r.mgr->finish_claude_title("1", "sess-old", 0, landed);
        CHECK(called_name(*r.store).empty());
        std::filesystem::remove_all(std::filesystem::current_path() / "claude-title-vendor");
    }
}


void test_a_move_does_not_reread_the_title() {
    Rig r(Harness::Claude, "claude-title-move");
    r.send("Title turn.");
    for (int i = 0; i < 8 && r.snap().open_turn == 0; ++i) r.poll();
    CHECK(r.snap().open_turn != 0);
    r.say(R"({"type":"system","subtype":"init","session_id":"sess-old"})");
    CHECK(r.snap().vendor_session_id == "sess-old");
    const auto inflight = r.mgr->begin_claude_title("1");
    CHECK(inflight.has_value());
    CHECK(inflight->vendor_id == "sess-old");
    r.say(kResult);
    CHECK(r.snap().open_turn == 0);
    const auto home = r.snap().config.account_home;
    CHECK(r.mgr->set_account("1", {{"other", Harness::Claude, "/bin/driver", home, {}, {}}, "", "", {}, false},
                             ++r.now)
              .is_ok());
    CHECK(r.snap().vendor_session_id.empty());
    ClaudeTitleResult ready;
    ready.code = ClaudeTitleResult::Code::Ready;
    ready.say = "Old title";
    ready.state.session = "sess-old";
    ready.state.said = "Old title";
    ready.state.ai = "Old title";
    r.mgr->finish_claude_title("1", inflight->vendor_id, inflight->epoch, ready);
    nexus::app::sync::CalledNames names;
    CHECK(nexus::app::sync::load_called_names(*r.store, "1", names));
    CHECK(names.harness.empty());
    CHECK(names.prompt == "Title turn.");
    int reads = 0;
    for (int i = 0; i < 5; ++i) {
        r.poll();
        const auto again = r.mgr->begin_claude_title("1");
        if (!again) continue;
        ++reads;
        ClaudeTitleResult absent;
        absent.code = ClaudeTitleResult::Code::Absent;
        r.mgr->finish_claude_title("1", again->vendor_id, again->epoch, absent);
    }
    CHECK(reads == 0);
    std::filesystem::remove_all(std::filesystem::current_path() / "claude-title-move");
}

void test_an_older_epoch_stays_due() {
    Rig r(Harness::Claude, "claude-title-epoch");
    r.send("Title turn.");
    for (int i = 0; i < 8 && r.snap().open_turn == 0; ++i) r.poll();
    CHECK(r.snap().open_turn != 0);
    r.say(R"({"type":"system","subtype":"init","session_id":"sess-1"})");
    CHECK(r.snap().vendor_session_id == "sess-1");
    const auto first = r.mgr->begin_claude_title("1");
    CHECK(first.has_value());
    r.say(kResult);
    CHECK(r.snap().open_turn == 0);
    ClaudeTitleResult absent;
    absent.code = ClaudeTitleResult::Code::Absent;
    r.mgr->finish_claude_title("1", first->vendor_id, first->epoch, absent);
    CHECK(r.mgr->begin_claude_title("1").has_value());
    std::filesystem::remove_all(std::filesystem::current_path() / "claude-title-epoch");
}

void test_a_late_answer_keeps_the_new_sessions_due() {
    Rig r(Harness::Claude, "claude-title-late");
    r.send("Title turn.");
    for (int i = 0; i < 8 && r.snap().open_turn == 0; ++i) r.poll();
    CHECK(r.snap().open_turn != 0);
    r.say(R"({"type":"system","subtype":"init","session_id":"sess-old"})");
    CHECK(r.snap().vendor_session_id == "sess-old");
    const auto old = r.mgr->begin_claude_title("1");
    CHECK(old.has_value());
    r.say(R"({"type":"system","subtype":"init","session_id":"sess-new"})");
    CHECK(r.snap().vendor_session_id == "sess-new");
    ClaudeTitleResult late;
    late.code = ClaudeTitleResult::Code::Ready;
    late.say = "Old title";
    late.state.session = "sess-old";
    late.state.said = "Old title";
    late.state.ai = "Old title";
    r.mgr->finish_claude_title("1", old->vendor_id, old->epoch, late);
    const auto again = r.mgr->begin_claude_title("1");
    CHECK(again.has_value());
    CHECK(again->vendor_id == "sess-new");
    CHECK(called_name(*r.store) != "Old title");
    std::filesystem::remove_all(std::filesystem::current_path() / "claude-title-late");
}

void test_a_goal_line_keeps_the_earlier_prompt() {
    Rig r(Harness::Mock);
    r.send("Plant the tree");
    finish_turn(r);
    CHECK(r.store->transact([&](st::Transaction& tx) {
        return tx.erase(nexus::app::sync::kKindSessionCalled, "1");
    }).is_ok());
    r.goal("climb the hill");
    CHECK(called_name(*r.store) == "Plant the tree");
}

void test_a_claude_title_stays_due() {
    Rig r(Harness::Claude, "claude-name-home");
    ClaudeTitleResult result;
    result.code = ClaudeTitleResult::Code::More;
    result.state.session = "sess-1";
    result.state.off = 9;
    r.mgr->finish_claude_title("1", "", 0, result);
    const auto job = r.mgr->begin_claude_title("1");
    CHECK(job.has_value());
    CHECK(job->request.state.off == 9);
    std::filesystem::remove_all(std::filesystem::current_path() / "claude-name-home");
}

// Replaced while its reminder waits behind a turn, the old goal is not given any more; a replacement that is refused leaves
// all as it was.
void test_a_replaced_goal_is_not_sent_again() {
    for (const bool refused : {false, true}) {
        Rig r(Harness::Mock);
        const auto done = [&] {
            proto::Done d;
            d.turn = r.snap().open_turn;
            d.outcome = proto::Outcome::Ok;
            r.say(proto::encode_driver_message(d));
        };
        r.goal("win");
        r.now += 2 * kEvery;
        CHECK(r.mgr->remind_goal("1", kEvery, r.now).is_ok());
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().is_wake);
        if (refused) {
            CHECK(!r.mgr->set_goal("1", std::string(proto::kMaxLineBytes, 'x'), kEvery, ++r.now).is_ok());
            CHECK(r.snap().goal == "win" && r.snap().queue.size() == 1);
            done();
            CHECK(r.count("win") == 2);
            continue;
        }
        r.goal("draw");
        CHECK(r.snap().goal == "draw" && r.snap().queue.size() == 1 && r.snap().queue.front().text == "draw");
        done();
        CHECK(r.count("win") == 1 && r.count("draw") == 1);
        done();
        CHECK(r.snap().open_turn == 0 && r.count("win") == 1);
    }
}

// /goal typed at a driver that has just died, before the server has looked: it is kept as a prompt is, goes first and once
// with the next driver, and a stop drops it. Codex is written it outside any turn, or in one; Claude and Grok as a prompt of
// its own; the others the goal's text. A clear is kept too, and shows nothing.
void test_a_goal_to_a_driver_just_dead_is_kept() {
    for (const Harness h : {Harness::Codex, Harness::Claude, Harness::Grok, Harness::Antigravity, Harness::Muse, Harness::Mock}) {
        const bool holds = harness_holds_goals(h);
        for (const bool in_turn : {false, true}) {
            if (in_turn && h != Harness::Codex) continue;
            for (const bool stop : {false, true}) {
                for (const bool clear : {false, true}) {
                    if (clear && !holds) continue;      // nexus's own to forget: nothing is written
                    const std::string name(harness_name(h));
                    std::fprintf(stderr, "  %s%s%s%s\n", name.c_str(), in_turn ? " in a turn" : "", clear ? " clear" : "", stop ? ", stopped" : "");
                    Rig r(h, ("goal-dead-home-" + name).c_str(), true);
                    CHECK(r.mgr->start_driver("1").is_ok());
                    for (int i = 0; i < 12; ++i) {
                        if (h == Harness::Antigravity && r.lines.back().find("\"session/new\"") != std::string::npos)
                            r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + Rig::id_of(r.lines.back()) + R"(,"result":{"sessionId":"s1"}})");
                        if (h == Harness::Muse && !r.lines.empty())
                            for (const auto& said : muse_answers::at_start(r.lines.back(), "s1")) r.host.enqueue_stdout_all(said);
                        r.poll();
                    }
                    if (in_turn) r.send("work");
                    CHECK((r.snap().open_turn != 0) == in_turn && r.snap().queue.empty());
                    const std::string words = clear ? "/goal clear" : holds ? "/goal win" : "win";
                    const std::string wire = h != Harness::Codex ? words : clear ? "thread/goal/clear" : R"("objective":"win")";
                    const std::string entry = words + "|";
                    const auto entries = [&] {
                        std::size_t n = 0;
                        const std::string all = r.shown();
                        for (auto at = all.find(entry); at != std::string::npos; at = all.find(entry, at + 1)) ++n;
                        return n;
                    };
                    const auto written = r.lines.size();
                    const std::size_t before = r.count(wire);
                    const std::size_t want = clear ? 0 : 1;

                    r.host.exit_all(1);
                    r.goal(clear ? "" : "win");
                    CHECK(r.lines.size() == written && r.snap().queue.size() == 1 && r.snap().queue.front().command == holds);
                    CHECK(r.snap().queue.front().text == words && entries() == (in_turn ? 0 : want));
                    if (stop) {
                        CHECK(r.mgr->blank_slate("1").is_ok());
                        CHECK(r.snap().queue.empty() && r.snap().goal.empty() && !r.snap().goal_clear_owed);
                    }
                    for (int i = 0; i < 40; ++i) {
                        if (h == Harness::Antigravity && r.lines.size() > written && r.lines.back().find("\"session/") != std::string::npos &&
                            r.lines.back().find("\"session/prompt\"") == std::string::npos)
                            r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + Rig::id_of(r.lines.back()) + R"(,"result":{"sessionId":"s1"}})");
                        if (h == Harness::Muse && r.lines.size() > written)
                            for (const auto& said : muse_answers::at_start(r.lines.back(), "s1")) r.host.enqueue_stdout_all(said);
                        // Ahead of the word to go on with the turn that was cut.
                        if (in_turn && !stop && r.count("turn/start") == 2) CHECK(r.count(wire) == before + 1);
                        r.poll();
                        r.now += 1000;
                    }
                    if (stop) {
                        CHECK(r.host.spawned_specs().size() == 1 && r.count(wire) == before && r.snap().stopped_by_person);
                        continue;
                    }
                    CHECK(r.count(wire) == before + 1 && entries() == want && r.snap().queue.empty());
                    CHECK(in_turn ? r.count("turn/start") == 2 : r.host.spawned_specs().size() == 2);
                }
            }
        }
    }
}

int main() {
    test_a_goal_to_a_driver_just_dead_is_kept();
    test_a_replaced_goal_is_not_sent_again();
    test_a_goal_does_not_name_the_session();
    test_a_changed_goal_does_not_name_the_session();
    test_a_title_is_kept_when_the_read_is_done();
    test_an_old_title_does_not_land();
    test_a_move_does_not_reread_the_title();
    test_an_older_epoch_stays_due();
    test_a_late_answer_keeps_the_new_sessions_due();
    test_a_goal_line_keeps_the_earlier_prompt();
    test_a_stored_line_names_the_session_before_this_prompt();
    test_a_slash_line_does_not_name_the_session();
    test_a_claude_title_stays_due();
    test_a_harness_name_is_scrubbed();
    test_a_title_is_no_tools_name();
    test_a_wake_waits_for_the_clear();
    test_a_wake_that_waits_is_told_once();
    test_an_unwritten_command_comes_back_as_one();
    test_the_credits_go_on_waits_for_the_clear();
    test_a_go_on_waits_for_the_clear();
    test_a_login_that_lands_clears_first();
    test_the_record_names_what_the_person_sent();
    test_codex_has_it_before_the_store_forgets();
    test_a_clear_is_no_prompt();
    test_claude_is_given_the_command();
    test_nothing_goes_before_a_command();
    test_a_stop_ends_it();
    test_the_clear_is_owed_until_done();
    test_a_refusal_is_told_to_the_ai();
    test_a_goal_in_a_turn_that_fails();
    test_a_waiting_goal_and_another_harness();
    test_a_stop_while_it_is_set();
    test_codex_is_asked_on_its_thread();
    test_a_kept_goal_is_sent_again();
    std::printf("goal command: %d checks passed\n", g_checks);
}
