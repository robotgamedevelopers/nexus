// Where a JSON-RPC harness's answers and own turns cross nexus's turns (harness_own_turn.cpp), as v1.0.80's rpc driver
// has them, through the real session manager with a mock process. The lines have the shape of the recorded wires
// (drivers/rpc/fixtures/codex-0.167.2-steer-late.json, -subagent-after-turn.json, -goal.json; muse-1.4.25-steer-late.json,
// -subagent-after-turn.json; grok-1.0.88-*.json); every id and text is made up. No real time, sockets or network.
#include "sessions.h"
#include "json.h"
#include "muse_answers.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> written;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    Harness h;
    std::uint64_t now = 1000;

    explicit Rig(Harness harness) : h(harness) {
        host.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            return std::vector<std::string>{};
        });
        CHECK(st::Store::open(mem, "own-turn", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {  // the stand-in host starts nothing: that it would be walled is enough
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "ada";
        cfg.harness = h;
        cfg.binary = "/bin/driver";
        static int made = 0;
        const fs::path home = fs::current_path() / "own-turn-homes" / std::to_string(++made);
        fs::create_directories(home);
        cfg.account_home = home.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver("s").is_ok());
        poll();
        if (h == Harness::Codex) {
            answer("initialize", "{}");
            answer("account/read", R"({"account":{"type":"chatgpt","planType":"plus"}})");
            answer("thread/start", R"({"thread":{"id":"root"}})");
        } else if (h == Harness::Muse) {
            for (int i = 0; i < muse_answers::kStartPolls; ++i) {
                for (const auto& l : muse_answers::at_start(written.back(), "root")) out(l);
            }
        } else if (h == Harness::Grok || h == Harness::Antigravity) {
            answer("session/new", R"({"sessionId":"root"})");
        }
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    void poll() { CHECK(mgr->poll_session("s", 0, ++now).is_ok()); }
    void out(std::string_view line) {
        host.enqueue_stdout_all(line);
        poll();
    }
    std::uint64_t person(const char* text) {
        std::uint64_t turn = 0;
        CHECK(mgr->submit_prompt("s", text, &turn, false, ++now).is_ok());
        return turn;
    }
    void peer_steer(const char* text) {
        CHECK(mgr->steer_open_turn("s", text, false, nullptr, ++now).is_ok());
        poll();
    }
    JsonValue last(const char* method) const {
        for (auto it = written.rbegin(); it != written.rend(); ++it) {
            JsonValue v;
            if (parse_json(*it, v).is_ok() && v.get_str("method") == std::string(method)) return v;
        }
        std::fprintf(stderr, "no %s was written\n", method);
        std::exit(1);
    }
    void answer(const char* method, const std::string& result) {
        out(R"({"jsonrpc":"2.0","id":)" + last(method).get("id")->dump() + R"(,"result":)" + result + "}");
    }
    void refuse(const char* method, const std::string& error) {
        out(R"({"jsonrpc":"2.0","id":)" + last(method).get("id")->dump() + R"(,"error":)" + error + "}");
    }
    std::size_t count(std::string_view needle) const {
        std::size_t n = 0;
        for (const auto& w : written) n += w.find(needle) != std::string::npos ? 1 : 0;
        return n;
    }
    std::string ai_text() const {
        std::string all;
        for (const auto& t : snap().transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::AiText) all += t.text + "|";
        }
        return all + snap().growing_text;
    }
    std::string notices() const {
        std::string all;
        for (const auto& t : snap().transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::Notice) all += t.text + "|";
        }
        return all;
    }

    // The harness's turn, on the AI's own thread.
    void begins(const std::string& id) {
        if (h == Harness::Codex)
            out(R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":")" + id + R"(","items":[],"status":"inProgress"}}})");
        else
            out(R"({"jsonrpc":"2.0","method":"turn/started","params":{"sessionId":"root","turnId":")" + id + R"("}})");
    }
    void says(const std::string& id, const std::string& text) {
        if (h == Harness::Codex)
            out(R"({"method":"item/completed","params":{"threadId":"root","turnId":")" + id +
                R"(","item":{"type":"agentMessage","id":"m-)" + id + text + R"(","text":")" + text + R"("}}})");
        else
            out(R"({"jsonrpc":"2.0","method":"item/completed","params":{"sessionId":"root","item":{"itemId":"m-)" + id + text +
                R"(","kind":"agentMessage","status":"completed","text":")" + text + R"(","turnId":")" + id + R"("}}})");
    }
    void ends(const std::string& id, const char* how = "completed") {
        if (h == Harness::Codex)
            out(R"({"method":"turn/completed","params":{"threadId":"root","turn":{"id":")" + id + R"(","items":[],"status":")" +
                how + R"("}}})");
        else if (h == Harness::Muse)
            out(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":")" + id +
                R"(","terminal":")" + how + R"("}})");
        else
            answer("session/prompt", R"({"stopReason":"end_turn"})");
    }
    // The harness takes the prompt just written as the turn id.
    void takes(const std::string& id) {
        if (h == Harness::Codex) answer("turn/start", R"({"turn":{"id":")" + id + R"(","items":[],"status":"inProgress"}})");
        if (h == Harness::Muse) answer("turn/start", R"({"status":"accepted","turnId":")" + id + R"("})");
        if (h == Harness::Codex || h == Harness::Muse) begins(id);
    }
    const char* steer_method() const { return h == Harness::Grok ? "_x.ai/interject" : "turn/steer"; }
    const char* start_method() const { return h == Harness::Grok ? "session/prompt" : "turn/start"; }
    static const char* late() { return R"({"code":-32600,"message":"no active turn to steer"})"; }

    // A Codex agent of the AI's own thread.
    void agent(const std::string& id, const char* kind, const char* turn = "t1") {
        out(R"({"method":"item/completed","params":{"threadId":"root","turnId":")" + std::string(turn) +
            R"(","item":{"type":"subAgentActivity","kind":")" + kind + R"(","agentThreadId":")" + id +
            R"(","agentPath":"/root/)" + id + R"("}}})");
    }
    void agent_ends(const std::string& id, const std::string& text) {
        out(R"({"method":"turn/completed","params":{"threadId":")" + id + R"(","turn":{"id":"turn-)" + id +
            R"(","status":"completed","items":[{"type":"reasoning","id":"r"},{"type":"agentMessage","id":"a","text":")" + text +
            R"("}]}}})");
    }
};

// v1 driver.py steered_end (1098-1141) and Rpc.read (472-503): the harness's turn ended while another AI's message was on
// its way into it. The turn's end waits for the answer; refused, the message is the next turn's prompt, that turn is not
// touched by the refusal, and nobody is told of an error.
void a_steer_refused_after_the_end_goes_first_in_the_next_turn(Harness h) {
    Rig r(h);
    const std::uint64_t first = r.person("work");
    r.takes("t1");
    r.peer_steer("MAIL-FROM-BO");
    CHECK(r.count("MAIL-FROM-BO") == 1);
    CHECK(r.mgr->submit_prompt("s", "the person's next", nullptr, false, ++r.now).is_ok());
    r.ends("t1");
    CHECK(r.snap().open_turn == first);  // the end waits
    r.refuse(r.steer_method(), Rig::late());
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_peer);
    CHECK(r.count("MAIL-FROM-BO") == 2);
    CHECK(r.last(r.start_method()).dump().find("MAIL-FROM-BO") != std::string::npos);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "the person's next");
    CHECK(!r.snap().last_turn_errored && r.notices().empty());
    r.takes("t2");
    r.ends("t2");
    CHECK(r.snap().open_turn == first + 2 && r.count("the person's next") == 1);
}

// The harness took it: the turn ends once it says so, and the message is not given again.
void a_steer_taken_after_the_end_is_given_once(Harness h) {
    Rig r(h);
    const std::uint64_t first = r.person("work");
    r.takes("t1");
    r.peer_steer("MAIL-FROM-BO");
    r.ends("t1");
    CHECK(r.snap().open_turn == first);
    r.answer(r.steer_method(), "{}");
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && r.count("MAIL-FROM-BO") == 1);
}

// A harness that never answers does not hold the turn for ever.
void a_steer_never_answered_does_not_hold_the_turn(Harness h) {
    Rig r(h);
    const std::uint64_t first = r.person("work");
    r.takes("t1");
    r.peer_steer("MAIL-FROM-BO");
    r.ends("t1");
    r.now += HarnessAdapter::kClaudeSteerAckTimeoutMs - 10;
    r.poll();
    CHECK(r.snap().open_turn == first);
    r.now += 10;
    r.poll();
    CHECK(r.snap().open_turn == first + 1 && r.count("MAIL-FROM-BO") == 2);
}

// v1 driver.py:539-540: an answer to a call nexus never made fails the turn at once, whatever steer is unanswered.
void an_answer_to_no_call_fails_the_turn_at_once(Harness h) {
    Rig r(h);
    const std::uint64_t first = r.person("work");
    r.takes("t1");
    r.peer_steer("MAIL-FROM-BO");
    r.out(R"({"jsonrpc":"2.0","id":987654,"error":{"code":-32603,"message":"no such call"}})");
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_peer && r.count("MAIL-FROM-BO") == 2);
    CHECK(r.notices().find("no such call") != std::string::npos || r.snap().last_error_message.find("no such call") != std::string::npos);
}

// v1 backends.py codex_turn, raise_failed: a turn that failed waits as well, and what it did not take is kept.
void a_failed_turn_gives_the_steer_back() {
    Rig r(Harness::Codex);
    const std::uint64_t first = r.person("work");
    r.takes("t1");
    r.peer_steer("MAIL-FROM-BO");
    r.ends("t1", "failed");
    CHECK(r.snap().open_turn == first);
    r.refuse("turn/steer", Rig::late());
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_peer && r.count("MAIL-FROM-BO") == 2);
}

// v1 supervisor.cpp:1684-1728 (giveBack): another AI's message that waits while Antigravity generates is the next turn's
// when the turn ends in an error.
void an_unwritten_steer_outlives_antigravitys_error() {
    Rig r(Harness::Antigravity);
    const std::uint64_t first = r.person("work");
    r.peer_steer("MAIL-FROM-BO");
    CHECK(r.count("MAIL-FROM-BO") == 0);
    r.refuse("session/prompt", R"({"code":-32000,"message":"the model failed"})");
    // Antigravity's process ends with its failed prompt, as in v1: the message goes to a fresh one, once.
    CHECK(r.snap().open_turn == 0 && r.count("MAIL-FROM-BO") == 0 && r.snap().queue.size() == 1);
    for (int i = 0; i < 3; ++i) r.poll();
    CHECK(r.last("session/load").get("params")->get_str("sessionId") == "root");     // in the same conversation
    r.answer("session/load", "{}");
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_peer && r.count("MAIL-FROM-BO") == 1);
}

// Grok refuses the turn's prompt and says nothing more: neither what became of a message on its way into the turn, nor its
// billing. The turn fails without them, the message is the next turn's prompt, once, and that turn ends as it is done; an
// answer that comes late is that message's, and fails nothing.
void a_failed_turn_gives_back_what_grok_never_answered() {
    Rig r(Harness::Grok);
    const std::uint64_t first = r.person("work");
    CHECK(r.mgr->steer_bus_turn("s", "MAIL-FROM-BO", BusGive{17, 42}).is_ok());
    r.poll();
    CHECK(r.count("MAIL-FROM-BO") == 1);
    const std::string call = r.last("_x.ai/interject").get("id")->dump();
    r.refuse("session/prompt", R"({"code":-32603,"message":"Internal error"})");
    CHECK(r.snap().open_turn == first);     // its billing is asked first
    r.now += 6000;
    for (int i = 0; i < 3; ++i) r.poll();
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_peer && r.snap().opening_give == 42);
    CHECK(r.count("MAIL-FROM-BO") == 2 && r.snap().queue.empty());
    r.out(R"({"jsonrpc":"2.0","id":)" + call + R"(,"result":{}})");
    CHECK(r.snap().open_turn == first + 1);
    r.ends("t2");
    CHECK(r.snap().open_turn == 0 && r.count("MAIL-FROM-BO") == 2);
}

// Of two messages written into the turn the second is refused, and the first never answered: both come back as they were sent.
void untaken_messages_keep_their_order() {
    Rig r(Harness::Grok);
    const std::uint64_t first = r.person("work");
    CHECK(r.mgr->steer_bus_turn("s", "MAIL-ONE", BusGive{17, 42}).is_ok());
    r.poll();
    CHECK(r.mgr->steer_bus_turn("s", "MAIL-TWO", BusGive{17, 43}).is_ok());
    r.poll();
    CHECK(r.count("MAIL-ONE") == 1 && r.count("MAIL-TWO") == 1);
    r.refuse("_x.ai/interject", R"({"code":-32603,"message":"No."})");
    r.refuse("session/prompt", R"({"code":-32603,"message":"Internal error"})");
    r.now += 6000;
    for (int i = 0; i < 3; ++i) r.poll();
    CHECK(r.snap().open_turn == first + 1 && r.snap().opening_give == 42);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().give == 43);
}

// The previous turn's notification cannot name a pending steer for the new turn.
void codex_waits_for_the_steered_turn() {
    Rig r(Harness::Codex);
    r.person("previous");
    r.takes("t1");
    r.ends("t1");
    const auto turn = r.person("work");
    CHECK(r.mgr->steer_bus_turn("s", "MAIL-FROM-BO", BusGive{17, 42}).is_ok());
    r.poll();
    CHECK(r.count("turn/steer") == 0 && r.snap().pending_steers.size() == 1);
    CHECK(r.snap().unwritten_turn_gives == std::vector<std::uint64_t>{42});
    r.begins("t1");
    CHECK(r.snap().open_turn == turn && r.count("turn/steer") == 0);
    r.begins("fresh-goal");  // a new goal can race the prompt, too
    CHECK(r.snap().open_turn == turn && r.count("turn/steer") == 0);
    r.answer("turn/start", R"({"turn":{"id":"t2"}})");
    CHECK(r.count("turn/steer") == 1 && r.snap().pending_steers.empty());
    CHECK(r.last("turn/steer").get("params")->get_str("expectedTurnId") == "t2");
    CHECK(r.snap().turn_gives == std::vector<std::uint64_t>{42} && r.snap().unwritten_turn_gives.empty());
    r.begins("t2");
    r.answer("turn/steer", "{}");
    r.ends("t2");
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && r.count("MAIL-FROM-BO") == 1);
}

// Antigravity can answer the original prompt and the steer in either order.
void a_steer_antigravity_refuses_goes_back(bool end_first, const char* cause = "no") {
    Rig r(Harness::Antigravity);
    const std::uint64_t first = r.person("work");
    const std::string parent = r.last("session/prompt").get("id")->dump();
    CHECK(r.mgr->steer_bus_turn("s", "MAIL-FROM-BO", BusGive{17, 42}).is_ok());
    r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"so far"}}}})");
    r.now += HarnessAdapter::kAntigravityIdleSettleMs;
    r.poll();
    CHECK(r.count("MAIL-FROM-BO") == 1);
    const std::string steer = r.last("session/prompt").get("id")->dump();
    const std::string done = R"({"jsonrpc":"2.0","id":)" + parent + R"(,"result":{"stopReason":"end_turn"}})";
    const std::string refused = R"({"jsonrpc":"2.0","id":)" + steer + R"(,"error":{"code":-32000,"message":")" + cause + R"("}})";
    r.out(end_first ? done : refused);
    CHECK(r.snap().open_turn == first && r.count("MAIL-FROM-BO") == 1);
    r.out(end_first ? refused : done);
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_peer && r.count("MAIL-FROM-BO") == 2);
    CHECK(r.snap().opening_give == 42 && r.snap().queue.empty() && r.snap().pending_steers.empty());
    r.out(refused);  // a duplicate answer cannot refuse the new turn
    CHECK(r.snap().open_turn == first + 1 && r.snap().refused_steers.empty());
    r.ends("retry");
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored && r.count("MAIL-FROM-BO") == 2);
}

// v1 backends.py:2718, 2738: the prompt was cut (a token limit), and a message written into the turn runs on after it. The turn
// ends when that one is answered, and as the cut it was, not as a success; the message was read and is not given again.
void antigravitys_cut_prompt_fails_the_turn_after_its_steer() {
    for (const bool cut : {true, false}) {
        Rig r(Harness::Antigravity);
        const std::uint64_t first = r.person("work");
        const std::string parent = r.last("session/prompt").get("id")->dump();
        r.peer_steer("MAIL-FROM-BO");
        r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"so far"}}}})");
        r.now += HarnessAdapter::kAntigravityIdleSettleMs;
        r.poll();
        CHECK(r.count("MAIL-FROM-BO") == 1);
        const std::string steer = r.last("session/prompt").get("id")->dump();
        r.out(R"({"jsonrpc":"2.0","id":)" + parent + R"(,"result":{"stopReason":")" + (cut ? "max_tokens" : "end_turn") + R"("}})");
        CHECK(r.snap().open_turn == first && !r.snap().last_turn_errored);
        r.out(R"({"jsonrpc":"2.0","id":)" + steer + R"(,"result":{"stopReason":"end_turn"}})");
        CHECK(r.snap().open_turn != first && r.snap().last_turn_errored == cut);
        CHECK((r.snap().last_error_message.find("before completion (max_tokens)") != std::string::npos) == cut);
        CHECK(r.count("MAIL-FROM-BO") == 1 && r.snap().queue.empty());
    }
    // The message is refused instead, before the prompt's end or after it: the cut is told all the same, and the message
    // is the next turn's.
    for (const bool cut_first : {true, false}) {
        Rig r(Harness::Antigravity);
        const std::uint64_t first = r.person("work");
        const std::string parent = r.last("session/prompt").get("id")->dump();
        CHECK(r.mgr->steer_bus_turn("s", "MAIL-FROM-BO", BusGive{17, 42}).is_ok());
        r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"so far"}}}})");
        r.now += HarnessAdapter::kAntigravityIdleSettleMs;
        r.poll();
        const std::string steer = r.last("session/prompt").get("id")->dump();
        const std::string cut = R"({"jsonrpc":"2.0","id":)" + parent + R"(,"result":{"stopReason":"max_tokens"}})";
        const std::string refused = R"({"jsonrpc":"2.0","id":)" + steer + R"(,"error":{"code":-32000,"message":"no"}})";
        r.out(cut_first ? cut : refused);
        CHECK(r.snap().open_turn == first);
        r.out(cut_first ? refused : cut);
        // Told in the conversation: the next turn, open already, has cleared the red.
        CHECK(r.notices().find("before completion (max_tokens)") != std::string::npos);
        CHECK(r.snap().open_turn == first + 1 && r.snap().opening_give == 42 && r.count("MAIL-FROM-BO") == 2);
    }
}

// The turn ends as its own prompt says, whichever answer comes last and whatever a message's own answer says; when the
// person has stopped it, it ends as a stop.
void antigravitys_turn_ends_as_its_prompt_says() {
    for (const char* said : {"end_turn", "cancelled", "max_tokens"}) {
        for (const bool cut : {false, true}) {
            for (const bool prompt_first : {true, false}) {
                for (const bool stopped : {false, true}) {
                    if (stopped && (!prompt_first || std::string(said) != "cancelled")) continue;
                    Rig r(Harness::Antigravity);
                    const std::uint64_t first = r.person("work");
                    const std::string parent = r.last("session/prompt").get("id")->dump();
                    r.peer_steer("MAIL-FROM-BO");
                    r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"so far"}}}})");
                    r.now += HarnessAdapter::kAntigravityIdleSettleMs;
                    r.poll();
                    CHECK(r.count("MAIL-FROM-BO") == 1);
                    const std::string steer = r.last("session/prompt").get("id")->dump();
                    const std::string prompt_end = R"({"jsonrpc":"2.0","id":)" + parent + R"(,"result":{"stopReason":")" + (cut ? "max_tokens" : "end_turn") + R"("}})";
                    const std::string steer_end = R"({"jsonrpc":"2.0","id":)" + steer + R"(,"result":{"stopReason":")" + said + R"("}})";
                    r.out(prompt_first ? prompt_end : steer_end);
                    CHECK(r.snap().open_turn == first);
                    if (stopped) CHECK(r.mgr->stop_open_turn("s").is_ok());
                    r.out(prompt_first ? steer_end : prompt_end);
                    const bool fails = cut && !stopped;
                    CHECK(r.snap().last_turn_errored == fails && r.snap().go_on_owed == fails);
                    CHECK((r.notices().find("before completion (max_tokens)") != std::string::npos) == fails);
                    CHECK(r.snap().open_turn == 0 && r.count("MAIL-FROM-BO") == 1);
                }
            }
        }
    }
}

// The old answer neither delivers anything to the fresh turn nor opens its gate for another steer.
void antigravity_ignores_an_old_steer_success() {
    Rig r(Harness::Antigravity);
    r.person("work");
    const std::string parent = r.last("session/prompt").get("id")->dump();
    r.peer_steer("MAIL-FROM-BO");
    r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"so far"}}}})");
    r.now += HarnessAdapter::kAntigravityIdleSettleMs;
    r.poll();
    CHECK(r.count("MAIL-FROM-BO") == 1);
    const std::string steer = r.last("session/prompt").get("id")->dump();
    const auto done = [](const std::string& id) {
        return R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"stopReason":"end_turn"}})";
    };
    r.out(done(parent));
    r.out(done(steer));
    CHECK(r.snap().open_turn == 0);
    const auto fresh = r.person("fresh");
    r.out(done(steer));
    CHECK(r.snap().open_turn == fresh && r.snap().delivered_steers.empty());
    r.peer_steer("SECOND-MAIL");
    CHECK(r.count("SECOND-MAIL") == 0 && r.snap().pending_steers.size() == 1);
}

// A duplicate numeric answer from the last prompt must not erase an unanswered peer steer.
void antigravity_ignores_an_old_prompt_end() {
    Rig r(Harness::Antigravity);
    r.person("previous");
    const auto done = [](const std::string& id) {
        return R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"stopReason":"end_turn"}})";
    };
    const auto old = r.last("session/prompt").get_u64("id");
    CHECK(old.has_value());
    r.out(done(std::to_string(*old)));
    CHECK(r.snap().open_turn == 0);
    const auto fresh = r.person("work");
    const auto parent = r.last("session/prompt").get_u64("id");
    CHECK(parent && *parent > *old);
    CHECK(r.mgr->steer_bus_turn("s", "MAIL-FROM-BO", BusGive{17, 42}).is_ok());
    r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"so far"}}}})");
    r.now += HarnessAdapter::kAntigravityIdleSettleMs;
    r.poll();
    CHECK(r.count("MAIL-FROM-BO") == 1 && r.snap().in_flight_steers.size() == 1);
    r.out(done(std::to_string(*old)));
    CHECK(r.snap().open_turn == fresh && r.snap().in_flight_steers.size() == 1);
    r.out(done(std::to_string(*parent)));
    CHECK(r.snap().open_turn == fresh);
    r.refuse("session/prompt", R"({"code":-32000,"message":"no"})");
    CHECK(r.snap().open_turn == fresh + 1 && r.snap().open_turn_is_peer && r.snap().opening_give == 42);
    CHECK(r.count("MAIL-FROM-BO") == 2 && r.snap().queue.empty());
    r.ends("retry");
    CHECK(r.snap().open_turn == 0 && r.count("MAIL-FROM-BO") == 2);
}

// v1 supervisor.cpp:1684-1728: what Claude never took in goes back as whose words it is.
void a_message_claude_never_took_stays_another_ais() {
    Rig r(Harness::Claude);
    const std::uint64_t first = r.person("work");
    r.peer_steer("MAIL-FROM-BO");
    CHECK(r.count("MAIL-FROM-BO") == 1);
    r.out(R"({"type":"result","subtype":"success","is_error":false})");
    r.now += HarnessAdapter::kClaudeSteerAckTimeoutMs;
    r.poll();
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_peer && r.count("MAIL-FROM-BO") == 2);
}

// The answer to nexus's own stop ends no turn and fails none (v1's interrupt has the id -1, never read as the turn's).
void a_stops_answer_is_no_event_of_the_turn() {
    Rig r(Harness::Codex);
    r.person("work");
    r.takes("t1");
    CHECK(r.mgr->blank_slate("s").is_ok());
    r.refuse("turn/interrupt", R"({"code":-32600,"message":"no active turn to interrupt"})");
    CHECK(r.snap().open_turn != 0);
    r.ends("t1", "interrupted");
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
}

// v1 codex_idle and codex_prompt (fixtures/codex-0.167.2-subagent-after-turn.json): Codex begins no turn when agents end.
// Once none runs, a wake opens by itself and its prompt is their results in full.
void codex_results_open_a_wake() {
    Rig r(Harness::Codex);
    const std::uint64_t first = r.person("spawn two agents");
    r.takes("t1");
    r.agent("ada", "started");
    r.agent("bo", "started");
    r.ends("t1");
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 2);
    r.agent_ends("ada", "RESULT-A");
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 1);
    r.agent_ends("bo", "RESULT-B");
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_wake && r.snap().child_count == 0);
    const JsonValue start = r.last("turn/start");
    CHECK(start.get("params")->get("input")->as_array()->front().get_str("text") ==
          "[nexus: your sub-agents finished while no turn was open. Their results follow.]\n\n"
          "Sub-agent /root/ada finished. Its result:\nRESULT-A\n\nSub-agent /root/bo finished. Its result:\nRESULT-B");
    r.agent("bo", "completed", "t0");  // what Codex says of it after
    r.takes("t2");
    r.says("t2", "BOTH-READ");
    r.ends("t2");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "BOTH-READ|");
    r.poll();
    CHECK(r.snap().open_turn == 0 && r.count("RESULT-A") == 1);
}

// A prompt that comes first has the results ahead of it, and no wake follows.
void codex_results_go_ahead_of_a_prompt() {
    Rig r(Harness::Codex);
    r.person("spawn two agents");
    r.takes("t1");
    r.agent("ada", "started");
    r.agent("bo", "started");
    r.ends("t1");
    r.agent_ends("ada", "RESULT-A");
    const std::uint64_t second = r.person("and now?");
    CHECK(r.last("turn/start").get("params")->get("input")->as_array()->front().get_str("text") ==
          "[nexus: your sub-agents finished while no turn was open. Their results follow.]\n\n"
          "Sub-agent /root/ada finished. Its result:\nRESULT-A\n\n---\n\nand now?");
    r.takes("t2");
    r.agent_ends("bo", "RESULT-B");  // in the turn: a wake of its own after it
    CHECK(r.snap().open_turn == second);
    r.ends("t2");
    CHECK(r.snap().open_turn == second + 1 && r.snap().open_turn_is_wake);
    CHECK(r.count("RESULT-A") == 1 && r.count("RESULT-B") == 1);
}

// The AI waited for the agent itself: its result is not given again (v1 codex_turn; models/RpcWake.tla, Taken).
void results_the_ai_waited_for_open_nothing() {
    Rig r(Harness::Codex);
    r.person("spawn one and wait");
    r.takes("t1");
    r.agent("ada", "started");
    r.agent_ends("ada", "RESULT-A");
    r.out(R"({"method":"item/completed","params":{"threadId":"root","turnId":"t1","item":{"type":"collabAgentToolCall","tool":"wait","agentsStates":{}}}})");
    r.ends("t1");
    CHECK(r.snap().open_turn == 0 && r.count("RESULT-A") == 0);
}

// v1 CodexAgents (backends.py:838-860): an agent's own agents and a new turn on an agent's thread count as well.
void the_whole_family_of_agents_counts() {
    Rig r(Harness::Codex);
    r.person("spawn");
    r.takes("t1");
    r.agent("ada", "started");
    r.out(R"({"method":"item/completed","params":{"threadId":"ada","turnId":"x","item":{"type":"subAgentActivity","kind":"started","agentThreadId":"cy","agentPath":"/root/ada/cy"}}})");
    CHECK(r.snap().child_count == 2);
    r.agent_ends("cy", "C");
    r.agent_ends("ada", "A");
    CHECK(r.snap().child_count == 0);
    r.out(R"({"method":"turn/started","params":{"threadId":"ada","turn":{"id":"again"}}})");
    CHECK(r.snap().child_count == 1 && r.snap().child_labels.front() == "/root/ada");
    r.out(R"({"method":"turn/started","params":{"threadId":"stranger","turn":{"id":"again"}}})");
    CHECK(r.snap().child_count == 1);
}

// v1 codex_idle (backends.py:2057-2060): a turn Codex starts to go on with its goal is the wake's; nothing is written.
// Muse's own turn to give the AI its sub-agents' results likewise (muse_idle, 3029-3058;
// fixtures/muse-1.4.25-subagent-after-turn.json).
void the_harnesss_own_turn_is_shown(Harness h) {
    Rig r(h);
    const std::uint64_t first = r.person("work");
    r.takes("t1");
    if (h == Harness::Muse)
        r.out(R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"running","agentPath":"main/spark/1","turnId":"t1"}}})");
    r.ends("t1");
    if (h == Harness::Muse) {
        CHECK(r.snap().child_count == 1);
        r.out(R"({"jsonrpc":"2.0","method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"resultReady","role":"spark","result":{"summary":"FOUND-IT"},"turnId":"t1"}}})");
        CHECK(r.snap().child_count == 0 && r.snap().open_turn == 0);  // Muse wakes its AI itself
    }
    const std::size_t written = r.written.size();
    r.begins("own");
    CHECK(r.snap().open_turn == first + 1 && r.snap().open_turn_is_wake);
    r.says("own", "THE-RESULT");
    CHECK(r.written.size() == written);
    r.peer_steer("MAIL-FROM-BO");
    CHECK(r.last("turn/steer").get("params")->get_str("expectedTurnId") == "own");
    r.answer("turn/steer", "{}");
    r.ends("own");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "THE-RESULT|");
    r.person("next");
    r.takes("t3");
    r.says("t3", "ANSWER");
    r.ends("t3");
    CHECK(r.ai_text() == "THE-RESULT|ANSWER|" && r.snap().open_turn == 0);
}

// While a stated wait holds the account, the own turn's wake is kept; a prompt of the person's that crosses it.
void hold(Rig& r) {
    r.person("work");
    r.takes("t1");
    r.ends("t1");
    r.person("more");
    r.takes("t2");
    r.refuse("turn/start", R"({"message":"rate limit","data":{"resetsAt":9000}})");
    CHECK(r.snap().open_turn == 0 && r.snap().credits.holds(r.now));
    if (r.h == Harness::Codex) r.ends("t2", "failed");
}

void a_prompt_crosses_muses_own_turn() {
    Rig r(Harness::Muse);
    hold(r);
    r.begins("own");
    r.says("own", "OWN-ONE");
    CHECK(r.snap().open_turn == 0 && !r.snap().held_wake.empty());
    const std::uint64_t turn = r.person("the person's prompt");
    CHECK(turn != 0 && r.snap().open_turn == turn && r.count("the person's prompt") == 0);  // it waits (v1 muse_prompt)
    CHECK(r.ai_text().find("OWN-ONE") != std::string::npos);
    r.says("own", "OWN-TWO");
    r.ends("own");
    CHECK(r.snap().open_turn == turn && r.count("the person's prompt") == 1);
    r.takes("t3");
    r.says("t3", "THE-ANSWER");
    r.ends("t3");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "OWN-ONE|OWN-TWO|THE-ANSWER|");
}

// The same while the prompt waits for a model chosen since (muse_host.cpp): the own turn that began meanwhile goes first.
void muses_own_turn_begins_while_a_prompt_waits_for_its_model() {
    Rig r(Harness::Muse);
    r.person("one");
    r.takes("t1");
    r.ends("t1");
    SessionConfig c = r.snap().config;
    c.model = "model-b";
    CHECK(r.mgr->create_or_update_session(c).is_ok());
    const std::uint64_t turn = r.person("PROMPT-TWO");
    CHECK(r.count("session/setModel") == 1 && r.count("PROMPT-TWO") == 0);
    r.begins("own");
    r.says("own", "OWN");
    CHECK(r.snap().open_turn == turn);
    r.answer("session/setModel", "{}");
    CHECK(r.snap().open_turn == turn && r.count("PROMPT-TWO") == 0);
    r.ends("own");
    CHECK(r.snap().open_turn == turn && r.count("PROMPT-TWO") == 1);
    r.takes("t2");
    r.says("t2", "ANSWER");
    r.ends("t2");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "OWN|ANSWER|");
}

// An agent begun in an own turn that is held (the account waits out a limit), and ended before that turn is shown: it is
// counted while it runs and not after, and on Codex its result reaches the AI.
void an_agent_of_a_held_own_turn_is_counted_and_heard(Harness h) {
    Rig r(h);
    hold(r);
    r.begins("own");
    CHECK(r.snap().open_turn == 0 && !r.snap().held_wake.empty());
    if (h == Harness::Codex) {
        r.agent("ada", "started", "own");
    } else {
        r.out(R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"running","agentPath":"main/spark/1","turnId":"own"}}})");
    }
    CHECK(r.snap().child_count == 1);
    if (h == Harness::Codex) r.agent_ends("ada", "RESULT-A");
    r.says("own", "OWN-ONE");
    r.ends("own");
    if (h == Harness::Codex) {
        r.agent("ada", "completed", "own");
    } else {
        r.out(R"({"jsonrpc":"2.0","method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"resultReady","role":"spark","result":{"summary":"FOUND-IT"},"turnId":"own"}}})");
    }
    CHECK(r.snap().child_count == 0 && r.snap().open_turn == 0);
    r.person("the person's prompt");
    CHECK(r.snap().child_count == 0 && r.ai_text().find("OWN-ONE") != std::string::npos);
    if (h == Harness::Codex) CHECK(r.count("RESULT-A") == 1);
}

// Muse 1.4.25 can show a child of a spawn it then refuses (muse_spawns.h). In a held own turn as in any: it is not counted,
// before that turn is shown or after.
void a_failed_spawn_of_a_held_own_turn_is_not_counted() {
    Rig r(Harness::Muse);
    hold(r);
    r.begins("own");
    const auto item = [&](const char* method, const char* body) {
        r.out(R"({"jsonrpc":"2.0","method":")" + std::string(method) + R"(","params":{"sessionId":"root","item":{"turnId":"own",)" + body + "}}}");
    };
    item("item/started", R"("itemId":"call-x","kind":"toolCall","tool":"subagent_spawn","callId":"x","status":"inProgress","args":"{\"task_name\":\"x\"}")");
    item("item/started", R"("itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"accepted","agentPath":"main/x/1")");
    CHECK(r.snap().child_count == 1);
    item("item/completed", R"("itemId":"call-x","kind":"toolCall","tool":"subagent_spawn","callId":"x","status":"failed","args":"{\"task_name\":\"x\"}","failureReason":"no")");
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0);
    r.ends("own");
    r.person("the person's prompt");
    CHECK(r.snap().child_count == 0);
}

// /stop while the prompt waits for its model and Muse runs a turn of its own: that turn is interrupted, by its id, and
// shows nothing.
void a_stop_while_the_model_is_asked_stops_muses_own_turn(bool slate) {
    Rig r(Harness::Muse);
    r.person("one");
    r.takes("t1");
    r.ends("t1");
    SessionConfig c = r.snap().config;
    c.model = "model-b";
    CHECK(r.mgr->create_or_update_session(c).is_ok());
    const std::uint64_t turn = r.person("PROMPT-TWO");
    r.begins("own");
    CHECK(r.snap().open_turn == turn && r.count("turn/interrupt") == 0);
    CHECK((slate ? r.mgr->blank_slate("s").is_ok() : r.mgr->stop_open_turn("s").is_ok()));
    CHECK(r.count("turn/interrupt") == 1);
    CHECK(r.last("turn/interrupt").get("params")->get_str("turnId") == "own");
    r.answer("session/setModel", "{}");
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored && r.count("PROMPT-TWO") == 0);
    r.says("own", "NOT-SHOWN");
    r.ends("own", "cancelled");
    r.person("go on");
    r.takes("t3");
    r.says("t3", "ANSWER");
    r.ends("t3");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "ANSWER|");
}

// v1 grok_idle, _acp_prompt: Grok's own turn that comes while another AI's message waits out a limit is shown in the turn
// that opens next, never dropped.
void groks_own_turn_is_kept_while_mail_waits() {
    Rig r(Harness::Grok);
    r.person("work");
    r.ends("t1");
    r.person("more");
    CHECK(r.mgr->submit_prompt("s", "MAIL-FROM-BO", nullptr, true, ++r.now).is_ok());
    r.refuse("session/prompt", R"({"code":-32603,"message":"Too many requests","data":{"kind":"rate_limited","resetsAt":9000}})");
    CHECK(r.snap().open_turn == 0 && r.snap().credits.holds(r.now) && r.snap().queue.size() == 1);
    r.out(R"({"jsonrpc":"2.0","method":"_x.ai/queue/changed","params":{"entries":[],"runningKind":"prompt","runningPromptId":"subagent-completed-c","sessionId":"root"}})");
    r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"content":{"text":"OWN","type":"text"},"sessionUpdate":"agent_message_chunk"}}})");
    r.out(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"root","update":{"sessionUpdate":"turn_completed","prompt_id":"subagent-completed-c","stop_reason":"end_turn"}}})");
    CHECK(r.snap().open_turn == 0 && r.count("session/cancel") == 0);
    r.person("the person's prompt");
    CHECK(r.snap().open_turn != 0 && r.ai_text().find("OWN") != std::string::npos);
    CHECK(r.count("the person's prompt") == 1);
}

// Codex: turn/start joins the turn that runs, and its answer says so (backends.py:1851-1857).
void a_prompt_joins_codexs_own_turn() {
    Rig r(Harness::Codex);
    hold(r);
    r.begins("own");
    r.says("own", "OWN-ONE");
    const std::uint64_t turn = r.person("the person's prompt");
    CHECK(r.snap().open_turn == turn && r.count("the person's prompt") == 1);
    r.answer("turn/start", R"({"turn":{"id":"own"}})");
    r.says("own", "THE-ANSWER");
    r.ends("own");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "OWN-ONE|THE-ANSWER|");
}

// The own turn was over when the prompt came: the prompt has a turn of its own, and only that one's end is its end.
void codexs_own_turn_ends_before_the_prompt_is_taken() {
    Rig r(Harness::Codex);
    hold(r);
    r.begins("own");
    const std::uint64_t turn = r.person("the person's prompt");
    r.says("own", "OWN-ONE");
    r.ends("own");
    CHECK(r.snap().open_turn == turn);  // nobody knows yet whose end it is
    r.takes("t3");
    CHECK(r.snap().open_turn == turn);
    r.says("t3", "THE-ANSWER");
    r.ends("t3");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "OWN-ONE|THE-ANSWER|");
}

// The prompt is refused after the own turn that ran had ended: the turn ends with the refusal, at once.
void a_prompt_refused_past_codexs_own_turn_ends_its_turn() {
    Rig r(Harness::Codex);
    hold(r);
    r.begins("own");
    const std::uint64_t turn = r.person("the person's prompt");
    r.ends("own");
    CHECK(r.snap().open_turn == turn);
    r.refuse("turn/start", R"({"code":-32000,"message":"no"})");
    CHECK(r.snap().open_turn == 0 && r.snap().last_turn_errored);
}

// A sibling lifting the AI-wide stop does not ask for a cancelled child's result.
void stop_then_lift(Rig& r) {
    r.ends("t1");
    CHECK(r.snap().child_count == 1 && r.mgr->blank_slate("s").is_ok());
    CHECK(r.mgr->end_stop_by_person("s", ++r.now).is_ok());
}

void codex_drops_a_stopped_result() {
    Rig r(Harness::Codex);
    r.person("spawn");
    r.takes("t1");
    r.agent("ada", "started");
    stop_then_lift(r);
    r.agent_ends("ada", "STOPPED-RESULT");
    CHECK(r.snap().child_count == 0 && r.snap().open_turn == 0);
    r.person("next");
    CHECK(r.count("STOPPED-RESULT") == 0);
    r.takes("t2");
    r.ends("t2");
    r.begins("goal");
    CHECK(r.snap().open_turn_is_wake && r.snap().open_turn != 0);
    r.ends("goal");
}

void codex_status_from_the_stopped_turn_cannot_restart_an_agent() {
    Rig r(Harness::Codex);
    r.person("spawn");
    r.takes("t1");
    r.agent("ada", "started");
    CHECK(r.mgr->blank_slate("s").is_ok());
    // A wait already in flight reports the same child running while the interrupt lands.
    r.out(R"({"method":"item/completed","params":{"threadId":"root","turnId":"t1","item":{"type":"collabAgentToolCall","tool":"wait","agentsStates":{"ada":{"status":"running"}}}}})");
    r.ends("t1", "interrupted");
    CHECK(r.mgr->end_stop_by_person("s", ++r.now).is_ok());
    r.agent_ends("ada", "STOPPED-RESULT");
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0 && r.count("STOPPED-RESULT") == 0);

    // The same thread can take a new assignment on the next turn.
    r.person("reuse");
    r.takes("t2");
    r.agent("ada", "interacted", "t2");
    r.ends("t2");
    r.agent_ends("ada", "NEW-RESULT");
    CHECK(r.snap().open_turn_is_wake && r.count("NEW-RESULT") == 1 && r.count("STOPPED-RESULT") == 0);
}

void codex_wait_on_a_new_turn_only_observes_a_stopped_agent() {
    Rig r(Harness::Codex);
    r.person("spawn");
    r.takes("t1");
    r.agent("ada", "started");
    stop_then_lift(r);

    r.person("check status");
    r.takes("t2");
    r.out(R"({"method":"item/completed","params":{"threadId":"root","turnId":"t2","item":{"type":"collabAgentToolCall","tool":"wait","agentsStates":{"ada":{"status":"running"}}}}})");
    r.ends("t2");
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 1);
    r.agent_ends("ada", "STOPPED-RESULT");
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0 && r.count("STOPPED-RESULT") == 0);

    r.person("start again");
    r.takes("t3");
    r.agent("ada", "started", "t3");
    r.ends("t3");
    r.agent_ends("ada", "FRESH-RESULT");
    CHECK(r.snap().open_turn_is_wake && r.count("FRESH-RESULT") == 1 && r.count("STOPPED-RESULT") == 0);
}

void muse_interrupts_a_stopped_result(bool reported_late) {
    Rig r(Harness::Muse);
    r.person("spawn");
    r.takes("t1");
    constexpr auto child_started = R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"running","agentPath":"main/spark/1","turnId":"t1"}}})";
    if (reported_late) {
        CHECK(r.mgr->blank_slate("s").is_ok());
        r.ends("t1", "cancelled");
        CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0);
        r.out(child_started);
        CHECK(r.snap().child_count == 1 && r.snap().stopped_children);
        CHECK(r.mgr->end_stop_by_person("s", ++r.now).is_ok());
    } else {
        r.out(child_started);
        stop_then_lift(r);
    }
    r.out(R"({"jsonrpc":"2.0","method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"resultReady","role":"spark","result":{"summary":"FOUND-IT"},"turnId":"t1"}}})");
    CHECK(r.snap().child_count == 0 && r.snap().open_turn == 0);
    const auto interrupts = r.count("turn/interrupt");
    r.begins("own");
    CHECK(r.count("turn/interrupt") == interrupts + 1);
    CHECK(r.snap().open_turn == 0 && r.last("turn/interrupt").get("params")->get_str("turnId") == "own");
    r.ends("own", "cancelled");
    r.person("next");
    CHECK(r.snap().open_turn != 0 && !r.snap().open_turn_is_wake);
}

enum class MuseRetask { StatusOnly, FailedSend, NewWork, StoppedAgain };

// The recorded Muse items retain the spawning turn and advance the item revision.
// A fresh assignment through subagent_send_message can reuse that same child item.
void muse_retasking_a_stopped_child_allows_its_result(MuseRetask outcome) {
    const bool stopped_again = outcome == MuseRetask::StoppedAgain;
    const bool retasked = outcome == MuseRetask::NewWork || stopped_again;
    Rig r(Harness::Muse);
    r.person("start the child");
    r.takes("t1");
    r.out(R"({"method":"item/started","params":{"sessionId":"root","item":{"itemId":"c1","turnId":"t1","revision":1,"kind":"subagent","status":"inProgress","controlStatus":"accepted","subagentId":"subagent-1"}}})");
    constexpr auto running = R"({"method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1","turnId":"t1","revision":2,"kind":"subagent","status":"inProgress","controlStatus":"running","subagentId":"subagent-1","childSessionId":"child"}}})";
    r.out(running);
    CHECK(r.snap().child_count == 1);
    // An idle stop marks the child but has no parent turn to mark as stopped.
    if (stopped_again) r.ends("t1");
    CHECK(r.mgr->blank_slate("s").is_ok());
    if (!stopped_again) r.ends("t1", "cancelled");
    if (retasked) {
        r.out(R"({"method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1","turnId":"t1","revision":3,"kind":"subagent","status":"inProgress","controlStatus":"resultReady","subagentId":"subagent-1","childSessionId":"child","result":{"summary":"OLD-RESULT"}}}})");
    }
    CHECK(r.mgr->end_stop_by_person("s", ++r.now).is_ok());

    r.person(outcome == MuseRetask::StatusOnly ? "check the stopped child's status" : "give the same child new work");
    r.takes("t2");
    if (outcome != MuseRetask::StatusOnly) {
        r.out(std::string(R"({"method":"item/completed","params":{"sessionId":"root","item":{"itemId":"send","turnId":"t2","revision":2,"kind":"toolCall","status":")") +
              (retasked ? "completed" : "failed") +
              R"(","tool":"subagent_send_message","callId":"call-send","args":"{\"command_id\":\"send-new\",\"subagent_id\":\"subagent-1\",\"message\":\"Do the new work\"}"}}})");
    }
    if (stopped_again) {
        // No running report has arrived for the re-tasked child. The second stop must use its new parent.
        CHECK(r.snap().open_turn != 0 && r.snap().child_count == 0);
        const auto interrupts = r.count("turn/interrupt");
        CHECK(r.mgr->blank_slate("s").is_ok() && r.snap().stopped_by_person);
        CHECK(r.count("turn/interrupt") == interrupts + 1);
        CHECK(r.last("turn/interrupt").get("params")->get_str("turnId") == "t2");
        r.ends("t2", "cancelled");
        CHECK(r.snap().open_turn == 0 && r.mgr->end_stop_by_person("s", ++r.now).is_ok());
    }
    if (outcome != MuseRetask::StatusOnly) {
        r.out(R"({"method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1","turnId":"t1","revision":4,"kind":"subagent","status":"inProgress","controlStatus":"running","subagentId":"subagent-1","childSessionId":"child"}}})");
    } else {
        r.out(running);  // Reobserving the old assignment during a fresh turn is insufficient.
    }
    CHECK(r.snap().child_count == 1);
    if (!stopped_again) {
        CHECK(r.snap().open_turn != 0);
        r.ends("t2");
    }
    r.out(R"({"method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1","turnId":"t1","revision":5,"kind":"subagent","status":"inProgress","controlStatus":"resultReady","subagentId":"subagent-1","childSessionId":"child","result":{"summary":"WORK-RESULT"}}}})");
    CHECK(r.snap().child_count == 0 && r.snap().open_turn == 0);
    if (retasked) {
        // A native turn can also open with no IDs. Check the reused child's fresh result before adoption consumes it.
        const auto pending = r.mgr->adapter("s")->snapshot_turn_context().muse_results;
        CHECK(pending.size() == 1);
        CHECK(pending.front().first == "c1" && pending.front().second == "subagent-1: WORK-RESULT");
    }
    const auto interrupts = r.count("turn/interrupt");
    r.begins("native-result");
    if (outcome == MuseRetask::NewWork) {
        CHECK(r.snap().open_turn != 0 && r.snap().open_turn_is_wake && r.count("turn/interrupt") == interrupts);
        r.says("native-result", "RESULT-ANSWER");
        r.ends("native-result");
        CHECK(r.ai_text() == "RESULT-ANSWER|");
    } else {
        CHECK(r.snap().open_turn == 0 && r.count("turn/interrupt") == interrupts + 1);
        CHECK(r.last("turn/interrupt").get("params")->get_str("turnId") == "native-result");
    }
}

void muse_distinguishes_overlapping_child_results(bool cancelled_first, bool reported_late) {
    Rig r(Harness::Muse);
    const auto start_child = [&](const std::string& child, const std::string& turn) {
        r.out(R"({"method":"item/started","params":{"sessionId":"root","item":{"itemId":")" + child +
              R"(","kind":"subagent","status":"inProgress","controlStatus":"running","turnId":")" + turn + R"("}}})");
    };
    const auto finish_child = [&](const std::string& child, const std::string& turn, const std::string& text) {
        r.out(R"({"method":"item/updated","params":{"sessionId":"root","item":{"itemId":")" + child +
              R"(","kind":"subagent","status":"inProgress","controlStatus":"resultReady","turnId":")" + turn +
              R"(","result":{"summary":")" + text + R"("}}}})");
    };
    r.person("start the old child");
    r.takes("t1");
    if (reported_late) {
        CHECK(r.mgr->blank_slate("s").is_ok());
        r.ends("t1", "cancelled");
        CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0);
        start_child("c1", "t1");
        CHECK(r.snap().child_count == 1 && r.snap().stopped_children);
        CHECK(r.mgr->end_stop_by_person("s", ++r.now).is_ok());
    } else {
        start_child("c1", "t1");
        stop_then_lift(r);
    }

    const auto turn = r.person("start the fresh child");
    r.takes("t2");
    start_child("c2", "t2");
    CHECK(turn != 0 && r.snap().open_turn == turn);
    CHECK(r.snap().child_count == 2 && !r.snap().stopped_children);

    if (cancelled_first) finish_child("c1", "t1", "CANCELLED-RESULT");
    else finish_child("c2", "t2", "FRESH-RESULT");
    CHECK(r.snap().open_turn == turn && r.snap().child_count == 1);
    r.ends("t2");
    CHECK(r.snap().open_turn == 0);

    if (cancelled_first) finish_child("c2", "t2", "FRESH-RESULT");
    else finish_child("c1", "t1", "CANCELLED-RESULT");
    CHECK(r.snap().child_count == 0 && r.snap().open_turn == 0);
    const auto interrupts = r.count("turn/interrupt");
    r.begins("own-result");
    CHECK(r.snap().open_turn_is_wake && r.snap().open_turn != 0);
    CHECK(r.count("turn/interrupt") == interrupts);
    for (const auto& item : r.snap().transcript) {
        CHECK(item.text.find("CANCELLED-RESULT") == std::string::npos);
    }
    r.says("own-result", "FRESH-ANSWER");
    r.ends("own-result");
    CHECK(r.ai_text() == "FRESH-ANSWER|");
}

void muse_repeated_result_cannot_admit_a_cancelled_wake() {
    Rig r(Harness::Muse);
    const std::string result = R"({"method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","controlStatus":"resultReady","turnId":"t1","result":{"summary":"ALREADY-HEARD"}}}})";
    r.person("start the first child");
    r.takes("t1");
    r.out(R"({"method":"item/started","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","controlStatus":"running","turnId":"t1"}}})");
    r.ends("t1");
    r.out(result);
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0);
    r.begins("first-result");
    CHECK(r.snap().open_turn != 0 && r.snap().open_turn_is_wake);
    r.says("first-result", "FIRST-ANSWER");
    r.ends("first-result");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "FIRST-ANSWER|");

    r.person("start the child to stop");
    r.takes("t2");
    r.out(R"({"method":"item/started","params":{"sessionId":"root","item":{"itemId":"c2","kind":"subagent","controlStatus":"running","turnId":"t2"}}})");
    r.ends("t2");
    CHECK(r.snap().child_count == 1 && r.mgr->blank_slate("s").is_ok());
    CHECK(r.mgr->end_stop_by_person("s", ++r.now).is_ok());
    r.out(R"({"method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c2","kind":"subagent","controlStatus":"resultReady","turnId":"t2","result":{"summary":"CANCELLED-RESULT"}}}})");
    r.out(result);  // Muse repeats the first child's result after its native turn was already adopted.
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0);
    const auto interrupts = r.count("turn/interrupt");
    r.begins("cancelled-result");
    CHECK(r.snap().open_turn == 0 && r.count("turn/interrupt") == interrupts + 1);
    CHECK(r.last("turn/interrupt").get("params")->get_str("turnId") == "cancelled-result");
}

// Stopped by the person: a turn the harness begins itself is interrupted and shows nothing (v1 driver.ts stopOwn).
void a_stopped_ais_own_turn_is_interrupted(Harness h) {
    Rig r(h);
    r.person("work");
    r.takes("t1");
    CHECK(r.mgr->blank_slate("s").is_ok());
    r.ends("t1", h == Harness::Codex ? "interrupted" : "cancelled");
    CHECK(r.snap().open_turn == 0);
    r.begins("own");
    CHECK(r.snap().open_turn == 0);
    CHECK(r.last("turn/interrupt").get("params")->get_str("turnId") == "own");
    r.says("own", "NOT-SHOWN");
    r.ends("own", h == Harness::Codex ? "interrupted" : "cancelled");
    r.person("go on");
    r.takes("t3");
    r.says("t3", "ANSWER");
    r.ends("t3");
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "ANSWER|");
}

// v1 Supervisor::retire (supervisor.cpp:2578-2596): with no turn open the driver of the account that is left ends at the
// person's choice, with the child agents it still runs. The AI is told, is asked to go on on the new account, and every
// later prompt goes there. A choice made in a turn that leaves an agent at work is taken at that turn's end.
void child_agents_do_not_keep_an_account(Harness h, bool in_turn) {
    Rig r(h);
    const std::uint64_t first = r.person("spawn");
    r.takes("t1");
    if (h == Harness::Claude) {
        r.out(R"({"type":"system","subtype":"task_started","task_id":"t","task_type":"local_agent","is_backgrounded":true,"description":"w"})");
    } else if (h == Harness::Codex) {
        r.agent("ada", "started");
    } else if (h == Harness::Muse) {
        r.out(R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"running","agentPath":"main/spark/1","turnId":"t1"}}})");
    } else if (h == Harness::Grok) {
        r.out(R"({"method":"_x.ai/session_notification","params":{"sessionId":"root","update":{"sessionUpdate":"subagent_spawned","subagent_id":"w1","description":"Shard","model":"grok-4.7"}}})");
    } else {
        r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call","toolCallId":"c1","name":"invoke_subagent","rawInput":{"Role":"Reviewer","TypeName":"nexus-worker"},"status":"in_progress"}}})");
        r.out(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call_update","toolCallId":"c1","status":"completed","rawOutput":"{\"conversationId\":\"cid\"}"}}})");
    }
    CHECK(r.snap().open_turn == first && r.snap().child_count == 1);
    const auto end = [&] {
        if (h == Harness::Claude) r.out(R"({"type":"result","subtype":"success","is_error":false,"result":"r"})");
        else r.ends("t1");
        r.poll();
    };
    const auto choose = [&] {
        DriverSessionManager::AccountChange change;
        change.next = {"home", h, "/bin/of-home", r.snap().config.account_home, "", ""};
        change.notice = "Switched to home";
        change.go_on = "Switched to another account. Please continue";
        CHECK(r.mgr->set_account("s", std::move(change), ++r.now).is_ok());
    };
    // Antigravity's end with its turn (clear_antigravity_turn_children): it is never idle with one.
    const std::uint32_t left = h == Harness::Antigravity ? 0 : 1;
    const std::size_t started = r.host.spawned_specs().size();
    if (in_turn) {
        choose();
        CHECK(r.snap().config.account != "home" && r.snap().shown_account() == "home");
        CHECK(r.snap().open_turn == first && r.snap().child_count == 1);    // neither is cut
        end();
    } else {
        end();
        CHECK(r.snap().open_turn == 0 && r.snap().child_count == left);
        choose();
    }
    CHECK(r.snap().config.account == "home" && !r.snap().next_account && r.snap().child_count == 0);
    CHECK(left == 0 || r.snap().last_return_notice == "RETURNED: your driver was ended with its child agents: the session went to another account.");
    // Only the switch of an idle AI asks it to go on.
    CHECK((r.snap().open_turn != 0 || !r.snap().queue.empty()) == !in_turn);
    r.person("the person's next");
    r.poll();
    CHECK(r.host.spawned_specs().size() == started + 1);
    bool on_home = false;
    for (const auto& arg : r.host.spawned_specs().back().argv) on_home = on_home || arg == "/bin/of-home";
    CHECK(on_home);
}

}  // namespace

// A case's name as the argument runs that one alone.
int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    int ran = 0;
#define RUN(call)                                                                 \
    do {                                                                          \
        if (!only.empty() && std::string(#call).rfind(only + "(", 0) != 0) break; \
        ++ran;                                                                    \
        std::printf("RUN %s\n", #call);                                           \
        std::fflush(stdout);                                                      \
        call;                                                                     \
    } while (0)
    for (const Harness h : {Harness::Codex, Harness::Muse, Harness::Grok}) {
        RUN(a_steer_refused_after_the_end_goes_first_in_the_next_turn(h));
        RUN(a_steer_taken_after_the_end_is_given_once(h));
        RUN(a_steer_never_answered_does_not_hold_the_turn(h));
        RUN(an_answer_to_no_call_fails_the_turn_at_once(h));
    }
    RUN(a_failed_turn_gives_the_steer_back());
    RUN(an_unwritten_steer_outlives_antigravitys_error());
    RUN(codex_waits_for_the_steered_turn());
    RUN(a_steer_antigravity_refuses_goes_back(false));
    RUN(a_steer_antigravity_refuses_goes_back(true));
    RUN(a_steer_antigravity_refuses_goes_back(true, "The driver failed the turn: late"));
    RUN(a_failed_turn_gives_back_what_grok_never_answered());
    RUN(untaken_messages_keep_their_order());
    RUN(antigravitys_cut_prompt_fails_the_turn_after_its_steer());
    RUN(antigravitys_turn_ends_as_its_prompt_says());
    RUN(antigravity_ignores_an_old_steer_success());
    RUN(antigravity_ignores_an_old_prompt_end());
    RUN(a_message_claude_never_took_stays_another_ais());
    RUN(a_stops_answer_is_no_event_of_the_turn());
    RUN(codex_drops_a_stopped_result());
    RUN(codex_status_from_the_stopped_turn_cannot_restart_an_agent());
    RUN(codex_wait_on_a_new_turn_only_observes_a_stopped_agent());
    RUN(muse_repeated_result_cannot_admit_a_cancelled_wake());
    for (const bool reported_late : {false, true}) {
        RUN(muse_interrupts_a_stopped_result(reported_late));
        RUN(muse_distinguishes_overlapping_child_results(true, reported_late));
        RUN(muse_distinguishes_overlapping_child_results(false, reported_late));
    }
    RUN(muse_retasking_a_stopped_child_allows_its_result(MuseRetask::StatusOnly));
    RUN(muse_retasking_a_stopped_child_allows_its_result(MuseRetask::FailedSend));
    RUN(muse_retasking_a_stopped_child_allows_its_result(MuseRetask::NewWork));
    RUN(muse_retasking_a_stopped_child_allows_its_result(MuseRetask::StoppedAgain));
    for (const Harness h : {Harness::Claude, Harness::Codex, Harness::Muse, Harness::Grok, Harness::Antigravity}) {
        for (const bool in_turn : {false, true}) RUN(child_agents_do_not_keep_an_account(h, in_turn));
    }
    RUN(codex_results_open_a_wake());
    RUN(codex_results_go_ahead_of_a_prompt());
    RUN(results_the_ai_waited_for_open_nothing());
    RUN(the_whole_family_of_agents_counts());
    for (const Harness h : {Harness::Codex, Harness::Muse}) {
        RUN(the_harnesss_own_turn_is_shown(h));
        RUN(a_stopped_ais_own_turn_is_interrupted(h));
        RUN(an_agent_of_a_held_own_turn_is_counted_and_heard(h));
    }
    RUN(a_prompt_crosses_muses_own_turn());
    RUN(muses_own_turn_begins_while_a_prompt_waits_for_its_model());
    for (const bool slate : {true, false}) RUN(a_stop_while_the_model_is_asked_stops_muses_own_turn(slate));
    RUN(a_failed_spawn_of_a_held_own_turn_is_not_counted());
    RUN(groks_own_turn_is_kept_while_mail_waits());
    RUN(a_prompt_joins_codexs_own_turn());
    RUN(codexs_own_turn_ends_before_the_prompt_is_taken());
    RUN(a_prompt_refused_past_codexs_own_turn_ends_its_turn());
    CHECK(ran > 0);
    std::printf("PASS own_turn_test\n");
    return 0;
}
