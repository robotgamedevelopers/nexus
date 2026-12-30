// The person's empty Enter with prompts queued (app/drivers/take_queue.cpp) and a session's model and effort set without
// a word (session_settings.cpp): what the conversation shows and what a line's size limit leaves, beside the walk, which
// checks the order of the prompts. Mock processes only: no real time, sockets or network.
#include "sessions.h"

#include "json.h"
#include "muse_answers.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
using Kind = SessionSnapshot::TranscriptItem::Kind;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

const char* const kResult = R"({"type":"result","subtype":"success","is_error":false,"result":"r"})";
// Claude's usage limit with its reset ahead: the event says which limit, and the turn's own failing result ends the turn
// (v1 driver.ts:2271-2283).
const char* const kLimit =
    R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":4000}})";
const char* const kFailed = R"({"type":"result","subtype":"success","is_error":true,"result":"You've hit your limit"})";

std::string delta(const std::string& text) {
    return R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")" +
           text + R"("}}})";
}

// The configOptions an ACP session lists, v1's shapes: Grok's ids are model/reasoning_effort
// (drivers/rpc/fixtures/grok-1.0.92-goal.json), Antigravity's model/effort (drivers_test.cpp:4367).
std::string acp_config_options(Harness harness, const std::string& model, const std::string& effort,
                               bool with_model = true, const std::string& effort_values = "") {
    const std::string effort_id = harness == Harness::Antigravity ? "effort" : "reasoning_effort";
    const std::string models = harness == Harness::Antigravity
        ? R"([{"name":"Gemini 4 Carbon","value":"gemini-4-carbon"},{"name":"Gemini 4 Hydrogen","value":"gemini-4-hydrogen"}])"
        : R"([{"name":"Grok 4.7","value":"grok-4.7"},{"name":"Grok 4.7 Fast","value":"grok-4.7-build-fast"}])";
    const std::string levels = effort_values.empty()
        ? R"([{"name":"Low","value":"low"},{"name":"Medium","value":"medium"},{"name":"High","value":"high"}])"
        : effort_values;
    const std::string model_entry =
        R"([{"category":"model","currentValue":")" + model + R"(","id":"model","name":"Model","options":)" +
        models + R"(,"type":"select"},)";
    return (with_model ? model_entry : std::string("[")) +
           R"({"category":"thought_level","currentValue":")" + effort + R"(","id":")" + effort_id +
           R"(","name":"Reasoning Effort","options":)" + levels + R"(,"type":"select"}])";
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> lines;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1000;
    // What this rig's ACP session lists and answers (fault 2): its current model and effort, by the ids above.
    std::string acp_model = "grok-4.7";
    std::string acp_effort = "high";
    bool refuse_acp_set = false;
    bool hold_open = false;              // the session/new|load answer is withheld: the session loads
    bool never_answer_settings = false;  // session/set_config_option and session/set_model go unanswered
    bool never_answer_billing = false;   // _x.ai/billing goes unanswered: the account check fails the turn first
    bool refuse_billing = false;         // _x.ai/billing reports an unsupported plan: the refused check fails the turn
    bool omit_acp_model = false;         // the session lists no model option: the model goes by session/set_model
    // A different effort level list per model: with narrow_fast_efforts the fast model offers only low.
    bool narrow_fast_efforts = false;
    std::string effort_levels_for(const std::string& model) const {
        if (narrow_fast_efforts && model == "grok-4.7-build-fast") return R"([{"name":"Low","value":"low"}])";
        return "";
    }
    std::string open_answer(const std::string& id, Harness harness) const {
        return R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"sessionId":"s-1","configOptions":)" +
               acp_config_options(harness, acp_model, acp_effort, !omit_acp_model,
                                  effort_levels_for(acp_model)) +
               R"(}})";
    }

    explicit Rig(Harness harness = Harness::Claude) {
        if (harness == Harness::Antigravity) acp_model = "gemini-4-carbon";
        host.ends_on_eof = true;
        host.set_reply_handler([this, harness](std::string_view line) {
            lines.emplace_back(line);
            if (harness == Harness::Muse) return muse_answers::at_start(line, "s-1");
            // Grok and Muse are given their first prompt once their session is open (row 2.3).
            JsonValue v;
            if (!parse_json(line, v).is_ok() || !v.get_u64("id")) return std::vector<std::string>{};
            const std::string id = std::to_string(*v.get_u64("id"));
            const auto method = v.get_str("method").value_or("");
            if (harness == Harness::Codex && method == "account/read")
                return std::vector<std::string>{R"({"id":)" + id + R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})"};
            if (harness == Harness::Codex && method == "thread/start")
                return std::vector<std::string>{R"({"id":)" + id + R"(,"result":{"thread":{"id":"s-1"}}})"};
            if (method == "initialize") return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})"};
            if (method == "session/new" || method == "session/load" || method == "session/start") {
                if (hold_open) return std::vector<std::string>{};
                if (harness == Harness::Grok || harness == Harness::Antigravity)
                    return std::vector<std::string>{open_answer(id, harness)};
                return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"sessionId":"s-1","session":{"sessionId":"s-1"}}})"};
            }
            if (method == "session/set_config_option" &&
                (harness == Harness::Grok || harness == Harness::Antigravity)) {
                if (never_answer_settings) return std::vector<std::string>{};
                if (refuse_acp_set)
                    return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id +
                                                    R"(,"error":{"code":-32602,"message":"unknown value"}})"};
                const JsonValue* params = v.get("params");
                const std::string cid = params ? params->get_str("configId").value_or("") : "";
                const std::string value = params ? params->get_str("value").value_or("") : "";
                if (cid == "model") acp_model = value;
                if (cid == "reasoning_effort" || cid == "effort") acp_effort = value;
                return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"configOptions":)" +
                                                acp_config_options(harness, acp_model, acp_effort, !omit_acp_model,
                                                                   effort_levels_for(acp_model)) +
                                                R"(}})"};
            }
            // Grok reads its billing once the session is answered (adapters.cpp): a paid tier signs the
            // account in, so only the setting under test stays silent. Billing silent instead is
            // never_answer_billing: the account check, not the setting, fails the turn.
            if (method == "_x.ai/billing" && harness == Harness::Grok) {
                if (never_answer_billing) return std::vector<std::string>{};
                if (refuse_billing)
                    return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id +
                                                    R"(,"result":{"subscription_tier":"Expired"}})"};
                return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id +
                                                R"(,"result":{"subscription_tier":"SuperGrok Heavy"}})"};
            }
            if (method == "session/set_model") {
                if (never_answer_settings) return std::vector<std::string>{};
                return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})"};
            }
            return std::vector<std::string>{};
        });
        CHECK(st::Store::open(mem, "take", st::OpenOptions{}, store).is_ok());
        reopen();
        SessionConfig cfg;
        cfg.session_id = "1";
        cfg.ai_name = "ada";
        cfg.harness = harness;
        cfg.binary = "/bin/driver";
        // Grok's and Muse's room is written there at each start (rooms.h), inside the test's own directory.
        const auto home = std::filesystem::current_path() / "take-queue-homes" / std::string(harness_name(harness));
        std::filesystem::create_directories(home);
        std::filesystem::permissions(home, std::filesystem::perms::owner_all);
        cfg.account_home = home.string();
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    void reopen() {
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return true; });
    }

    const SessionSnapshot& snap() const { return *mgr->session("1"); }
    void send(const std::string& text) {
        const Status sent = mgr->submit_prompt("1", text, nullptr, false, ++now);
        if (!sent.is_ok()) std::fprintf(stderr, "a prompt of %zu bytes: %s\n", text.size(), sent.message().c_str());
        CHECK(sent.is_ok());
        for (int i = 0; i < 4 && snap().config.harness != Harness::Claude && snap().open_turn == 0; ++i)
            CHECK(mgr->poll_session("1", 0, ++now).is_ok());
    }
    // The first prompt, up to its turn: Codex and Muse are asked more before it than send() waits for.
    void start(const std::string& text) {
        send(text);
        for (int i = 0; i < 16 && snap().open_turn == 0; ++i) CHECK(mgr->poll_session("1", 0, ++now).is_ok());
        CHECK(snap().open_turn != 0);
    }
    void say(const std::string& line) {
        host.enqueue_stdout_all(line);
        CHECK(mgr->poll_session("1", 0, ++now).is_ok());
    }
    // The lines that hold the text, but for the one with nexus's own instructions, which may hold any words.
    std::size_t count(std::string_view text) const {
        std::size_t n = 0;
        for (const auto& l : lines) {
            if (l.find("appendSystemPrompt") == std::string::npos && l.find(text) != std::string::npos) ++n;
        }
        return n;
    }
    // The conversation, one letter and its text an entry: P the person's, A the AI's, N a notice.
    std::string shown() const {
        std::string out;
        for (const auto& t : snap().transcript) {
            out += t.kind == Kind::UserPrompt ? "P:" : t.kind == Kind::AiText ? "A:" : "N:";
            out += t.text + "|";
        }
        return out;
    }
};

// Into a running turn: one message, nothing stopped, and the person's entry between the reply before it and after.
void test_written_into_the_turn() {
    Rig r;
    r.send("one");
    r.say(delta("before "));
    r.send("two");
    r.send("three");
    const auto lines = r.lines.size();
    CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
    CHECK(r.lines.size() == lines + 1);
    CHECK(r.lines.back().find(R"(two\n\nthree)") != std::string::npos);
    CHECK(r.count("\"interrupt\"") == 0);
    CHECK(r.snap().queue.empty());
    r.say(delta("after"));
    CHECK(r.shown() == "P:one|A:before |P:two\n\nthree|");
    CHECK(r.snap().growing_text == "after");
    CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());     // nothing queued: nothing more
    CHECK(r.lines.size() == lines + 1);
}

// Not taken in: it is the next turn's prompt, and its entry is not shown a second time. The same words typed again are.
void test_given_back_is_shown_once() {
    Rig r;
    r.send("one");
    r.send("two");
    CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
    r.say(kResult);
    CHECK(r.snap().open_turn == 1);     // the harness may still take it in
    r.say(kResult);
    CHECK(r.snap().open_turn == 2);
    CHECK(r.count("\"two\"") == 2);
    CHECK(r.shown() == "P:one|P:two|");
    r.say(kResult);
    r.send("two");
    CHECK(r.shown() == "P:one|P:two|P:two|");
}

// To a driver whose turn takes no message back: stopped once, and one joined prompt next, whatever was typed meanwhile.
void test_joined_next_turn() {
    Rig g(Harness::Grok);
    CHECK(g.mgr->take_queue("1", " + ", ++g.now).is_ok());      // no turn open: nothing, and nothing kept for later
    CHECK(!g.mgr->joins_next_take("1"));
    g.send("one");
    for (int i = 0; i < 4 && g.snap().open_turn == 0; ++i) CHECK(g.mgr->poll_session("1", 0, ++g.now).is_ok());
    CHECK(g.snap().open_turn == 1);
    g.send("prompt-b");
    CHECK(g.mgr->take_queue("1", " + ", ++g.now).is_ok());
    CHECK(g.mgr->take_queue("1", " + ", ++g.now).is_ok());
    CHECK(g.count("session/cancel") == 1);
    CHECK(g.mgr->joins_next_take("1"));
    g.send("three");
    CHECK(g.snap().queue.size() == 2);
    CHECK(g.count("prompt-b") == 0);
    // The person's stop takes it back.
    CHECK(g.mgr->blank_slate("1").is_ok());
    CHECK(!g.mgr->joins_next_take("1"));
}

// The AI is in a nexus tool call that the message ends: it is ended and the turn is not stopped, child agents or none, and
// the prompts go next, joined. With no call to end, the empty Enter is what it was. Another AI's message ends none.
void test_a_tool_call_is_ended_not_the_turn() {
    for (const Harness harness : {Harness::Codex, Harness::Grok, Harness::Muse, Harness::Antigravity}) {
        Rig r(harness);
        std::vector<std::string> ended;
        bool in_call = true;
        r.mgr->set_end_calls([&](const std::string& session) {
            if (in_call) ended.push_back(session);
            return std::exchange(in_call, false);
        });
        r.start("one");
        (void)r.mgr->steer_open_turn("1", "another AI's", /*person=*/false);
        r.send("prompt-b");
        CHECK(ended.empty());  // typed, and not yet to go in
        const std::uint64_t turn = r.snap().open_turn;
        const auto stops = [&r] {
            return r.count("\"interrupt\"") + r.count("session/cancel") + r.count("turn/interrupt") + r.count("turn/cancel");
        };
        CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
        CHECK(ended == std::vector<std::string>{"1"} && r.snap().open_turn == turn && stops() == 0);
        CHECK(r.mgr->joins_next_take("1"));
        CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
        CHECK(ended.size() == 1 && stops() == 1);
    }
}

// Claude, as v1: a message that goes in while it is in a nexus tool call, or a /goal, is written into the turn, and the call
// goes on to its own end. Nothing is stopped, and the turn goes on when the call has ended.
void test_claude_reads_it_when_the_call_has_ended() {
    for (const std::string said : {"prompt-b", "/goal prompt-b"}) {
        Rig r;
        r.start("one");
        int ended = 0;
        r.mgr->set_end_calls([&](const std::string& session) {
            const bool ends = r.mgr->turn_waits_on(session, r.snap().open_turn);     // as engine/live_calls.h asks
            ended += ends ? 1 : 0;
            return ends;
        });
        r.say(R"({"type":"assistant","message":{"id":"m1","content":[{"type":"tool_use","id":"toolu_1","name":"mcp__nexus__nexus_ssh","input":{}}]}})");
        const std::uint64_t turn = r.snap().open_turn;
        r.send(said);
        CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
        CHECK(ended == 0 && r.count("\"interrupt\"") == 0 && r.count("prompt-b") != 0);
        CHECK(r.snap().open_turn == turn && r.snap().queue.empty());
        r.say(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_1","content":"done"}]}})");
        CHECK(r.snap().open_turn == turn && ended == 0);
    }
}

// Whose tool call it is, as each harness says it: a sub-agent's over the same connection is not the AI's own.
void test_whose_call_it_is() {
    HarnessAdapter codex(Harness::Codex);
    codex.bind_codex_thread("root");
    std::vector<proto::DriverMessage> out;
    const auto item = [&](const char* method, const char* thread, const char* type) {
        CHECK(codex.feed_vendor_line(std::string(R"({"method":")") + method + R"(","params":{"threadId":")" + thread +
                                         R"(","turnId":"t1","item":{"type":")" + type + R"(","id":"call_1"}}})", 1, out).is_ok());
    };
    item("item/started", "child", "mcpToolCall");
    item("item/started", "root", "commandExecution");
    CHECK(!codex.in_own_call());
    item("item/started", "root", "mcpToolCall");
    CHECK(codex.in_own_call());
    item("item/completed", "child", "mcpToolCall");
    CHECK(codex.in_own_call());
    item("item/completed", "root", "mcpToolCall");
    CHECK(!codex.in_own_call());

    for (const Harness harness : {Harness::Muse, Harness::Grok, Harness::Antigravity}) {
        Rig r(harness);
        r.start("one");
        const std::uint64_t turn = r.snap().open_turn;
        CHECK(r.mgr->turn_waits_on("1", turn));
        CHECK(r.mgr->turn_waits_on("1", turn + 1) == (harness != Harness::Muse));
        CHECK(!r.mgr->turn_waits_on("2", turn));
    }
}

void test_a_stop_lifting_prompt_joins_up_to_ranked_replay() {
    for (const bool with_replay : {false, true}) {
        Rig r(Harness::Mock);
        r.send("old turn");
        CHECK(r.mgr->blank_slate("1").is_ok());
        r.send("replacement");
        CHECK(r.snap().queue.front().resumes_stopped_session);
        if (with_replay) {
            CHECK(r.mgr->submit_bus_prompt("1", "cut mail", BusGive{1, 42, true, 7, true}).is_ok());
        }
        r.send("later person");
        CHECK(r.mgr->take_queue("1", " + ", ++r.now).is_ok());
        proto::Done done;
        done.turn = r.snap().open_turn;
        done.outcome = proto::Outcome::Stopped;
        r.say(proto::encode_driver_message(done));
        if (with_replay) {
            CHECK(r.count("replacement + later person") == 0 && r.count("replacement") == 1);
            CHECK(r.snap().queue.size() == 2 && r.snap().queue.front().replay_order == 7);
            CHECK(r.snap().queue.back().text == "later person");
        } else {
            CHECK(r.count("replacement + later person") == 1 && r.snap().queue.empty());
        }
    }
}

// Empty Enter interrupts the turn without a blank slate. If the driver exits instead of answering the stop,
// even a poll late enough for recovery must open the ranked replay first.
void test_take_queue_exit_keeps_ranked_replay_first() {
    Rig r(Harness::Mock);
    r.send("old turn");
    CHECK(r.mgr->submit_bus_prompt("1", "cut mail", BusGive{1, 42, true, 7, true}).is_ok());
    r.send("later person");
    CHECK(r.mgr->take_queue("1", " + ", ++r.now).is_ok());
    CHECK(r.mgr->joins_next_take("1"));
    r.host.exit_all(1);
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 2);
    CHECK(r.snap().queue.front().replay_order == 7 && r.snap().queue.front().give == 42);
    CHECK(!r.snap().go_on_owed);
    r.now += 5000;
    CHECK(r.mgr->poll_session("1", 0, r.now).is_ok());
    CHECK(r.snap().open_turn != 0 && r.snap().open_turn_is_peer && !r.snap().open_turn_is_wake);
    CHECK(r.count("cut mail") == 1 && r.count("later person") == 0);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "later person");
    proto::Done done;
    done.turn = r.snap().open_turn;
    done.outcome = proto::Outcome::Ok;
    r.say(proto::encode_driver_message(done));
    CHECK(r.count("cut mail") == 1 && r.count("later person") == 1 && r.snap().queue.empty());
}

void test_take_queue_survives_power_loss_without_resuming_old_turn(bool late_child) {
    Rig r(Harness::Mock);
    r.send("old turn");
    CHECK(r.mgr->submit_bus_prompt("1", "ranked replay", BusGive{1, 42, true, 7, true}).is_ok());
    r.send("later person");
    CHECK(r.mgr->take_queue("1", " + ", ++r.now).is_ok());
    CHECK(r.count("\"stop\"") == 1 && r.snap().open_turn != 0 && r.snap().queue.size() == 2);
    if (late_child) {
        r.say(proto::encode_driver_message(proto::ChildAgents{1, {"late child"}, false, {}, {}}));
        CHECK(r.snap().child_count == 1 && !r.snap().stopped_children);
    }

    r.mem.kill();  // The interrupt was sent, but its answer has not arrived.
    r.mgr.reset();
    r.store.reset();
    r.mem.clean_reboot();
    CHECK(st::Store::open(r.mem, "take", st::OpenOptions{}, r.store).is_ok());
    r.reopen();

    CHECK(!r.snap().stopped_by_person && r.snap().open_turn == 0);
    const std::size_t replay = late_child ? 1 : 0;
    CHECK(r.snap().queue.size() == replay + 2);
    CHECK(r.snap().queue[replay].text == "ranked replay" && r.snap().queue[replay].give == 42 &&
          r.snap().queue[replay].replay_order == 7);
    CHECK(r.snap().queue[replay + 1].text == "later person");
    if (late_child) {
        CHECK(r.snap().queue.front().is_wake);
        CHECK(r.snap().queue.front().text.find("Please continue") != std::string::npos);
        return;
    }
    for (int i = 0; i < 3 && r.snap().open_turn == 0; ++i) {
        r.now += 5000;
        CHECK(r.mgr->poll_session("1", 0, r.now).is_ok());
    }
    CHECK(r.snap().open_turn != 0 && r.snap().open_turn_is_peer && !r.snap().open_turn_is_wake);
    CHECK(r.count("ranked replay") == 1 && r.count("later person") == 0);
    proto::Done done;
    done.turn = r.snap().open_turn;
    done.outcome = proto::Outcome::Ok;
    r.say(proto::encode_driver_message(done));
    CHECK(r.count("ranked replay") == 1 && r.count("later person") == 1 && r.snap().queue.empty());
}

// A turn that fails before the harness took it in (Claude's usage limit): it waits again, and is shown once. With a reset
// ahead or without.
void test_a_failed_turn_gives_it_back() {
    for (const bool reset_ahead : {true, false}) {
        Rig r;
        r.send("one");
        r.send("two");
        r.send("three");
        CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
        CHECK(r.count(R"(two\n\nthree)") == 1);
        r.say(reset_ahead ? kLimit
                          : R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour"}})");
        r.say(kFailed);     // a turn that failed takes nothing in: its first result ends it (v1 driver.ts:2477)
        if (reset_ahead) {
            CHECK(r.snap().open_turn == 0);
        }
        // Behind the request the limit cut, and with it: neither goes by itself (28 December 2026).
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 2 && r.snap().queue.front().unfinished);
        CHECK(r.snap().queue.back().text == "two\n\nthree" && r.count(R"(two\n\nthree)") == 1);
        CHECK(r.shown() == "P:one|P:two\n\nthree|");
    }
}

// The driver goes with the turn: what may not have been read is said, in v1's words, and not sent again.
void test_a_cut_turn_says_so() {
    Rig r;
    r.send("one");
    r.send("two");
    CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
    r.host.exit_all(1);
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().queue.empty());
    CHECK(r.shown().find("N:1 message written into the turn may not have reached ada; send again what you still want "
                         "it to have.|") != std::string::npos);
    CHECK(r.count("\"two\"") == 1);   // the standing instructions have the word too
}

// Read and answered in its own turn, it is done with: a later turn that fails, or a driver that goes under one, neither
// sends it again nor says it may not have been read.
void test_a_later_turn_leaves_it_alone() {
    for (const bool exits : {false, true}) {
        Rig r;
        r.send("one");
        r.send("two");
        CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
        std::string uuid = r.lines.back().substr(r.lines.back().find("\"uuid\":\"") + 8);
        uuid = uuid.substr(0, uuid.find('"'));
        r.say(R"({"type":"command_lifecycle","state":"completed","command_uuid":")" + uuid + R"("})");
        r.say(kResult);
        CHECK(r.snap().open_turn == 0);
        r.send("three");
        CHECK(r.snap().open_turn == 2);
        if (exits) {
            r.host.exit_all(1);
            CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        } else {
            r.say(kLimit);
            r.say(kFailed);
        }
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.size() == (exits ? 0u : 1u));     // the later turn's own request alone, when a limit cut it
        CHECK(exits || r.snap().queue.front().text == "three");
        CHECK(r.count("\"two\"") == 1);
        CHECK(r.shown().find("may not have reached") == std::string::npos);
    }
}

// Given back at its turn's end and sent as the next turn, it is that turn's own prompt: a failure then queues nothing.
void test_given_back_then_failed_is_not_queued_twice() {
    Rig r;
    r.send("one");
    r.send("two");
    CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
    r.say(kResult);
    r.say(kResult);
    CHECK(r.snap().open_turn == 2);
    r.say(kLimit);
    r.say(kFailed);
    r.say(kLimit);
    r.say(kFailed);       // once more, with no turn open
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "two");     // the turn's request, once
    CHECK(r.count("\"two\"") == 2);
    CHECK(r.shown() == "P:one|P:two|");
}

// At no moment does the store lack them: after each write they are queued or shown, so a crash after any one loses none.
void test_no_write_lacks_them() {
    Rig r;
    r.send("one");
    r.send("two");
    unsigned writes = 0;
    unsigned lacking = 0;
    // After every transaction, whatever it wrote: what a server that opened the store then would find.
    const auto watcher = r.store->watch({}, [&](const st::WatchBatch&) {
        ++writes;
        const auto stored = whole_session_record(*r.store, "1");
        const std::string record = stored ? std::string(stored->value.begin(), stored->value.end()) : std::string();
        lacking += record.find("\"two\"") == std::string::npos ? 1 : 0;
    });
    CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
    r.store->unwatch(watcher);
    CHECK(writes >= 1 && lacking == 0);
    r.mgr.reset();
    CHECK(DriverSessionManager::open(*r.store, r.host, "srv1", "/srv", r.mgr).is_ok());
    CHECK(r.snap().queue.size() == 1 && r.snap().queue[0].is_wake);  // the cut turn's "go on" alone (v1 supervisor.cpp:171-192)
    CHECK(r.shown().find("P:two|") != std::string::npos);
}

// A prompt whose entry is there already (the importer's) is given with the rest, and is not shown again: neither written
// into a running turn, nor opening one, where it goes alone and the others joined after it.
void test_one_shown_already_is_not_shown_again() {
    for (const bool into_turn : {true, false}) {
        Rig r;
        SessionSnapshot imported = r.snap();
        if (!into_turn) imported.queue.push_back({"peer", true, false});
        imported.queue.push_back({"old", false, false, true});
        imported.queue.push_back({"new", false, false});
        imported.queue.push_back({"last", false, false});
        CHECK(r.store->transact([&](st::Transaction& tx) {
            return tx.put(std::string(DriverSessionManager::kSessionKind), "1", encode_session_record(imported),
                          st::SchemaVersion{1, 1, 1});
        }).is_ok());
        r.mgr.reset();
        r.reopen();
        CHECK(r.snap().queue.size() == imported.queue.size());
        if (into_turn) {
            // A wake's turn runs before them.
            auto queue = r.snap().queue.size();
            CHECK(r.mgr->submit_prompt("1", "now", nullptr, false, ++r.now).is_ok());
            CHECK(r.snap().open_turn == 1 && r.snap().queue.size() == queue);
            CHECK(r.shown().empty());               // "old" opened it, shown before
            CHECK(r.mgr->take_queue("1", "+", ++r.now).is_ok());
            CHECK(r.shown() == "P:new+last+now|");
        } else {
            CHECK(r.mgr->start_driver("1").is_ok());
            CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
            CHECK(r.snap().open_turn == 1 && r.snap().open_turn_is_peer);
            CHECK(r.mgr->take_queue("1", "+", ++r.now).is_ok());
            CHECK(r.shown() == "P:peer|P:new+last|");
            CHECK(r.count("old+new+last") == 1);
        }
    }
}

// The store fails as the queue is to be written in: nothing goes to the driver, no stop either, and the failure is said.
void test_a_failed_commit_stops_nothing() {
    Rig r;
    r.send("one");
    r.send("two");
    const auto lines = r.lines.size();
    r.mem.fail_next_write(4);
    CHECK(!r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
    CHECK(r.store->failed());
    CHECK(r.lines.size() == lines);
    CHECK(r.snap().queue.size() == 1);
}

// What one line cannot hold goes joined after it: nothing is lost, nothing refused.
void test_a_join_past_the_line_limit() {
    Rig r;
    const std::string big(max_write_line_bytes(Harness::Claude) / 2, 'x');
    r.send("one");
    r.send("a" + big);
    r.send("b" + big);
    r.send("c");
    CHECK(r.mgr->take_queue("1", "\n\n", ++r.now).is_ok());
    CHECK(r.snap().queue.size() == 2);
    CHECK(r.mgr->joins_next_take("1"));
    CHECK(r.count("\"interrupt\"") == 0);
    CHECK(r.snap().transcript.back().text == "a" + big);
}

void test_settings_say_nothing() {
    Rig r;
    r.send("one");
    CHECK(r.mgr->set_model_or_effort("1", true, "opus").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "high").is_ok());
    CHECK(r.snap().config.model == "opus" && r.snap().config.effort == "high");
    CHECK(r.shown() == "P:one|");
    CHECK(r.mgr->set_model_or_effort("1", true, "").is_ok());
    CHECK(r.snap().config.model.empty() && r.snap().config.effort == "high");
    CHECK(!r.mgr->set_model_or_effort("2", true, "opus").is_ok());
    // Kept across a server restart.
    CHECK(r.mgr->set_model_or_effort("1", true, "sonnet").is_ok());
    r.mgr.reset();
    CHECK(DriverSessionManager::open(*r.store, r.host, "srv1", "/srv", r.mgr).is_ok());
    CHECK(r.snap().config.model == "sonnet" && r.snap().config.effort == "high");
}

std::string request_id(const std::string& line) {
    const std::string open = "\"request_id\":\"";
    const auto from = line.find(open) + open.size();
    return line.substr(from, line.find('"', from) - from);
}

// A running Claude is told ahead of the next turn's prompt, once, by the same driver.
void test_a_running_claude_is_told() {
    Rig r;
    r.send("one");
    CHECK(r.mgr->set_model_or_effort("1", true, "opus").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "high").is_ok());
    CHECK(r.count("opus") == 0);        // the running turn is let be
    r.say(kResult);
    const auto lines = r.lines.size();
    r.send("two");
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(r.lines.size() == lines + 3);
    CHECK(r.lines[lines].find("\"set_model\"") != std::string::npos && r.lines[lines].find("opus") != std::string::npos);
    CHECK(r.lines[lines + 1].find("\"apply_flag_settings\"") != std::string::npos);
    CHECK(r.lines[lines + 1].find("\"effortLevel\":\"high\"") != std::string::npos);
    CHECK(r.lines[lines + 2].find("two") != std::string::npos);
    r.say(R"({"type":"control_response","response":{"subtype":"success","request_id":")" + request_id(r.lines[lines]) + R"("}})");
    r.say(kResult);
    r.send("three");
    CHECK(r.count("\"set_model\"") == 1);
    CHECK(r.shown() == "P:one|P:two|P:three|");
}

// Refused by Claude: the session says and uses the one before.
void test_a_refused_model_goes_back() {
    Rig r;
    r.send("one");
    r.say(kResult);
    CHECK(r.mgr->set_model_or_effort("1", true, "sonnet").is_ok());
    r.send("two");
    r.say(kResult);
    CHECK(r.mgr->set_model_or_effort("1", true, "nope").is_ok());
    const auto lines = r.lines.size();
    r.send("three");
    r.say(R"({"type":"control_response","response":{"subtype":"error","error":"unknown model","request_id":")" +
          request_id(r.lines[lines]) + R"("}})");
    CHECK(r.snap().config.model == "sonnet");
    CHECK(r.shown().find("N:Claude did not take the model nope: unknown model; the model stays as it was|") !=
          std::string::npos);
    r.say(kResult);
    r.send("four");
    CHECK(r.count("\"set_model\"") == 2);       // nothing more is asked
}

// Taken by Claude and then found to be no model of its: the turn fails, and the next goes back to the one before.
void test_a_model_claude_has_not_goes_back() {
    Rig r;
    CHECK(r.mgr->set_model_or_effort("1", true, "sonnet").is_ok());
    r.send("one");
    r.say(kResult);
    CHECK(r.mgr->set_model_or_effort("1", true, "sonnte").is_ok());
    r.send("two");
    // A child agent's own model is not the session's.
    r.say(R"({"type":"assistant","error":"model_not_found","parent_tool_use_id":"toolu_1","message":{"role":"assistant","content":[]}})");
    CHECK(r.snap().config.model == "sonnte");
    r.say(R"({"type":"assistant","error":"model_not_found","parent_tool_use_id":null,"message":{"role":"assistant","content":[]}})");
    CHECK(r.snap().config.model == "sonnet");
    CHECK(r.shown().find("Claude has no such model (sonnte); the model goes back to sonnet from the next turn|") !=
          std::string::npos);
    r.say(R"({"type":"result","subtype":"success","is_error":true,"result":"no model"})");
    const auto lines = r.lines.size();
    r.send("three");
    CHECK(r.lines[lines].find("\"set_model\"") != std::string::npos);
    CHECK(r.lines[lines].find("\"sonnet\"") != std::string::npos);
}

bool has_arg(const HarnessLaunchSpec& spec, std::string_view arg) {
    for (const auto& a : spec.argv) {
        if (a == arg) return true;
    }
    return false;
}

// Back to the default, which no harness can be told: the idle driver ends, and the next one starts without it.
void test_back_to_the_default_is_a_fresh_driver() {
    Rig r;
    CHECK(r.mgr->set_model_or_effort("1", true, "opus").is_ok());
    r.send("one");
    CHECK(has_arg(r.host.spawned_specs().back(), "opus"));
    CHECK(r.mgr->set_model_or_effort("1", true, "").is_ok());
    // Not while a child agent runs in it.
    r.say(R"({"type":"system","subtype":"task_started","task_id":"t1","task_type":"local_agent","is_backgrounded":true,"description":"w"})");
    r.say(kResult);
    r.send("two");
    CHECK(r.host.spawned_specs().size() == 1);
    r.say(R"({"type":"system","subtype":"task_notification","task_id":"t1","status":"completed"})");
    // Claude takes the child's result on the next request within this turn.
    r.say(R"({"type":"system","subtype":"status","status":"requesting"})");
    r.say(kResult);
    r.send("three");
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(!has_arg(r.host.spawned_specs().back(), "opus"));
    CHECK(r.shown() == "P:one|P:two|P:three|");
    CHECK(r.count("three") == 1 && r.count("RETURNED") == 0);
}

// The turn's end and more, read at once, with a prompt queued and a setting back at its default: the fresh driver's turn
// is not ended by what the old one wrote after.
void test_the_old_drivers_lines_are_not_the_new_ones() {
    Rig r;
    CHECK(r.mgr->set_model_or_effort("1", true, "opus").is_ok());
    r.send("one");
    r.send("two");
    CHECK(r.mgr->set_model_or_effort("1", true, "").is_ok());
    r.host.enqueue_stdout_all(kResult);
    r.host.enqueue_stdout_all(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","message":"out"}})");
    r.host.enqueue_stdout_all(kResult);
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.snap().open_turn == 2 && !r.snap().driver_down && !r.snap().credits.out());
    CHECK(r.shown() == "P:one|P:two|");
}

// v1 gives Muse its model by session/setModel, where the session is on another, and its effort as reasoningEffort.
void test_muse_is_told_as_v1_tells_it() {
    Rig r(Harness::Muse);
    CHECK(r.mgr->set_model_or_effort("1", true, "muse-wonder").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "high").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.count("turn/start") == 1);
    CHECK(r.count("session/setModel") == 1 && r.count(R"("reasoningEffort":"high")") == 1);
}

// Fault 2's turn helpers: opening and ending an ACP turn, v1's prompt answer shape (grok_batch_test.cpp fake_grok).
void open_acp_turn(Rig& r, const std::string& text) {
    // The prompt waits for the setting's answers (session_settings.cpp): it leaves only once nothing is unanswered.
    const auto before = r.lines.size();
    r.send(text);
    for (int i = 0; i < 40; ++i) {
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        if (r.snap().open_turn == 0) continue;
        for (std::size_t k = before; k < r.lines.size(); ++k) {
            if (r.lines[k].find("\"session/prompt\"") != std::string::npos) return;
        }
    }
    CHECK(false);  // the prompt never left: still held for an answer, or the turn failed
}

void end_acp_turn(Rig& r) {
    std::uint64_t pid = 0;
    for (const auto& l : r.lines) {
        JsonValue d;
        if (!parse_json(l, d).is_ok()) continue;
        if (d.get_str("method").value_or("") == "session/prompt" && d.get_u64("id")) pid = *d.get_u64("id");
    }
    CHECK(pid != 0);
    r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(pid) + R"(,"result":{"stopReason":"end_turn"}})");
    CHECK(r.snap().open_turn == 0);
}

// /model for Grok reaches the session the way v1 selects it (drivers/rpc/nexus_rpc/backends.py acp_select): a
// session/set_config_option naming the listed option's id and the harness's session, ahead of the prompt that needs
// it, saying nothing in the conversation.
void test_grok_model_reaches_the_session_as_v1_selects_it() {
    Rig r(Harness::Grok);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    open_acp_turn(r, "one");
    std::size_t set_at = r.lines.size(), prompt_at = r.lines.size();
    for (std::size_t i = 0; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("\"configId\":\"model\"") != std::string::npos &&
            r.lines[i].find("grok-4.7-build-fast") != std::string::npos)
            set_at = std::min(set_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(set_at < r.lines.size());
    CHECK(prompt_at < r.lines.size());
    CHECK(set_at < prompt_at);
    CHECK(r.lines[set_at].find("\"sessionId\":\"s-1\"") != std::string::npos);
    CHECK(r.shown() == "P:one|");
}

// /model and /effort for Antigravity each reach the session through the options it lists (model, effort).
void test_antigravity_model_and_effort_reach_the_session_as_v1_selects_them() {
    Rig r(Harness::Antigravity);
    CHECK(r.mgr->set_model_or_effort("1", true, "gemini-4-hydrogen").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "medium").is_ok());
    open_acp_turn(r, "one");
    std::size_t model_at = r.lines.size(), effort_at = r.lines.size(), prompt_at = r.lines.size();
    for (std::size_t i = 0; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("\"configId\":\"model\"") != std::string::npos &&
            r.lines[i].find("gemini-4-hydrogen") != std::string::npos)
            model_at = std::min(model_at, i);
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("\"configId\":\"effort\"") != std::string::npos &&
            r.lines[i].find("\"medium\"") != std::string::npos)
            effort_at = std::min(effort_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(model_at < r.lines.size());
    CHECK(effort_at < r.lines.size());
    CHECK(prompt_at < r.lines.size());
    CHECK(model_at < prompt_at);
    CHECK(effort_at < prompt_at);
    CHECK(r.shown() == "P:one|");
}

// An effort the session does not offer goes back, saying v1's refusal (acp_select's "offers ... not ...").
void test_acp_effort_the_session_does_not_offer_goes_back() {
    Rig r(Harness::Antigravity);
    CHECK(r.mgr->set_model_or_effort("1", false, "ultra").is_ok());
    open_acp_turn(r, "one");
    CHECK(r.snap().config.effort.empty());
    CHECK(r.count("\"session/set_config_option\"") == 0);
    CHECK(r.shown().find("offers low, medium, high effort for this model, not ultra") != std::string::npos);
}

// An effort the session does not offer, while the one in use is one it still offers: the choice goes back to
// the effort in use, in v1's words, and nothing is told.
void test_acp_unlisted_effort_goes_back_to_the_effort_in_use() {
    Rig r(Harness::Antigravity);
    CHECK(r.mgr->set_model_or_effort("1", false, "medium").is_ok());
    open_acp_turn(r, "one");
    end_acp_turn(r);
    CHECK(r.snap().config.effort == "medium");
    CHECK(r.mgr->set_model_or_effort("1", false, "ultra").is_ok());
    const auto mark = r.lines.size();
    open_acp_turn(r, "two");
    CHECK(r.snap().config.effort == "medium");  // back to the effort in use, which is still offered
    bool told_ultra = false;
    for (std::size_t i = mark; i < r.lines.size(); ++i) {
        if (r.lines[i].find("ultra") != std::string::npos) told_ultra = true;
    }
    CHECK(!told_ultra);
    CHECK(r.shown().find("offers low, medium, high effort for this model, not ultra") != std::string::npos);
    end_acp_turn(r);
}

// A choice made between turns is told on the live session before the next prompt: the fresh driver of the
// first turn ran the default, and the choice is still un-told when the turn opens.
void test_acp_change_between_turns_is_told() {
    Rig r(Harness::Grok);
    open_acp_turn(r, "one");
    end_acp_turn(r);
    CHECK(r.count("\"session/set_config_option\"") == 0);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "medium").is_ok());
    const auto mark = r.lines.size();
    open_acp_turn(r, "two");
    std::size_t model_at = r.lines.size(), effort_at = r.lines.size(), prompt_at = r.lines.size();
    for (std::size_t i = mark; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("\"configId\":\"model\"") != std::string::npos &&
            r.lines[i].find("grok-4.7-build-fast") != std::string::npos)
            model_at = std::min(model_at, i);
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("\"configId\":\"reasoning_effort\"") != std::string::npos &&
            r.lines[i].find("\"medium\"") != std::string::npos)
            effort_at = std::min(effort_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(model_at < r.lines.size());
    CHECK(effort_at < r.lines.size());
    CHECK(prompt_at < r.lines.size());
    CHECK(model_at < effort_at && effort_at < prompt_at);
    CHECK(r.shown() == "P:one|P:two|");
    end_acp_turn(r);
}

// A resumed session tells the choice again: the fresh driver starts knowing nothing in use (finding 1), on the
// conversation it loads.
void test_acp_resumed_session_is_told() {
    Rig r(Harness::Grok);
    open_acp_turn(r, "one");
    end_acp_turn(r);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.mgr.reset();
    r.reopen();
    const auto mark = r.lines.size();
    open_acp_turn(r, "two");
    std::size_t load_at = r.lines.size(), set_at = r.lines.size(), prompt_at = r.lines.size();
    for (std::size_t i = mark; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/load\"") != std::string::npos) load_at = std::min(load_at, i);
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("grok-4.7-build-fast") != std::string::npos)
            set_at = std::min(set_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(load_at < r.lines.size());
    CHECK(set_at < r.lines.size());
    CHECK(prompt_at < r.lines.size());
    CHECK(load_at < set_at && set_at < prompt_at);
    CHECK(r.shown() == "P:one|P:two|");
    end_acp_turn(r);
}

// A setting changed while the saved conversation loads is not told until the session is open (finding 3): the
// effort is judged by the options once they arrive, not by none.
void test_acp_change_during_load_waits_for_options() {
    Rig r(Harness::Grok);
    open_acp_turn(r, "one");
    end_acp_turn(r);
    r.mgr.reset();
    r.reopen();
    r.hold_open = true;
    r.send("two");
    for (int i = 0; i < 4; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "medium").is_ok());
    for (int i = 0; i < 4; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.count("\"session/set_config_option\"") == 0);
    CHECK(r.count("\"session/set_model\"") == 0);
    // The load answers: the model goes first, the effort judged by its answer, then the prompt.
    r.hold_open = false;
    std::uint64_t load_id = 0;
    for (const auto& l : r.lines) {
        JsonValue d;
        if (!parse_json(l, d).is_ok()) continue;
        if (d.get_str("method").value_or("") == "session/load" && d.get_u64("id")) load_id = *d.get_u64("id");
    }
    CHECK(load_id != 0);
    const auto mark = r.lines.size();
    r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(load_id) + R"(,"result":{"sessionId":"s-1","configOptions":)" +
          acp_config_options(Harness::Grok, r.acp_model, r.acp_effort) + R"(}})");
    // The queued prompt opens, and its prompt leaves once the model and then the effort answer.
    for (int i = 0; i < 40; ++i) {
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        if (r.snap().open_turn == 0) continue;
        bool prompt = false;
        for (std::size_t k = mark; k < r.lines.size(); ++k) {
            if (r.lines[k].find("\"session/prompt\"") != std::string::npos) prompt = true;
        }
        if (prompt) break;
    }
    std::size_t set_at = r.lines.size(), effort_at = r.lines.size(), prompt_at = r.lines.size();
    for (std::size_t i = mark; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("grok-4.7-build-fast") != std::string::npos)
            set_at = std::min(set_at, i);
        if (r.lines[i].find("\"reasoning_effort\"") != std::string::npos &&
            r.lines[i].find("\"medium\"") != std::string::npos)
            effort_at = std::min(effort_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(set_at < prompt_at);
    CHECK(effort_at < r.lines.size() && effort_at < prompt_at);
    CHECK(r.snap().config.effort == "medium");
    CHECK(r.shown() == "P:one|P:two|");
}

// The harness never answers: at 45 s the choice goes back and the unbegun turn fails (finding 2's limit).
void test_acp_unanswered_setting_gives_up() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the answer
    r.now += 46'000;
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.count("\"session/prompt\"") == 0);  // never written
    CHECK(r.snap().config.model.empty());         // nothing unconfirmed is left shown
    CHECK(r.shown().find("Grok did not take the model grok-4.7-build-fast: no answer within 45 s") !=
          std::string::npos);
    // The prompt the setting held waits again instead of being lost: the failed turn gives it back with its
    // owner, shown already, and recovery is owed on the driver the timeout marked down.
    CHECK(r.snap().queue.size() == 1);
    CHECK(r.snap().queue.front().text == "one" && r.snap().queue.front().shown);
    CHECK(!r.snap().queue.front().is_peer && !r.snap().queue.front().is_wake);
    CHECK(r.snap().driver_down);
    // Recovery runs it on a fresh driver, with nothing left to tell.
    r.now += 5'000;
    const auto prompts = r.count("\"session/prompt\"");
    for (int i = 0; i < 40 && r.count("\"session/prompt\"") == prompts; ++i)
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    bool one_left = false;
    for (const auto& l : r.lines) {
        if (l.find("\"session/prompt\"") != std::string::npos && l.find("one") != std::string::npos)
            one_left = true;
    }
    CHECK(one_left);
    end_acp_turn(r);
    // The entry shown at the first open, not again: exactly one P:one beside the refusal notice.
    std::size_t ones = 0, at = 0;
    while ((at = r.shown().find("P:one", at)) != std::string::npos) {
        ++ones;
        ++at;
    }
    CHECK(ones == 1);
}

// The billing answer never comes either: the account check, not the setting, fails the unbegun turn, and the
// unanswered setting goes back all the same (sessions.cpp: the failed-turn path reverts what was never confirmed).
void test_acp_unanswered_setting_goes_back_when_the_account_check_fails() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    r.never_answer_billing = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the answer
    r.now += 46'000;
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.count("\"session/prompt\"") == 0);  // never written
    CHECK(r.snap().config.model.empty());         // nothing unconfirmed is left shown
    CHECK(r.shown().find("Grok did not take the model grok-4.7-build-fast") != std::string::npos);
}

// Billing refused while the prompt waits for the setting: begun_turn is 0, so the refused check's Error names
// no turn, yet with a turn open it is that turn's failure (sessions.cpp) — the unanswered setting goes back, no
// prompt is ever written, and the driver ends on its failed check.
void test_acp_refused_billing_during_the_wait_ends_the_driver() {
    // A failed billing check hands the held prompt back with the error: the turn never began, so the teardown
    // zeroes the turn the requeue needs, and the prompt is taken back before it (sessions.cpp).
    for (const bool peer_mail : {false, true}) {
        Rig r(Harness::Grok);
        r.never_answer_settings = true;
        r.refuse_billing = true;
        CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
        if (!peer_mail) {
            r.send("one");
        } else {
            // Imported mail waits the same way, in the deferred bus prompt (timer notes too).
            CHECK(r.mgr->submit_bus_prompt("1", "mail-one", BusGive{1, 0, true, 0, false}).is_ok());
            for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i)
                CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        }
        CHECK(r.snap().open_turn == 1);
        for (int i = 0; i < 12 && r.snap().open_turn != 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(r.snap().open_turn == 0);
        CHECK(r.count("\"session/prompt\"") == 0);  // v1 checks billing before it sends anything
        CHECK(r.snap().config.model.empty());         // nothing unconfirmed is left shown
        CHECK(r.snap().driver_down);                  // the driver ended on its failed check
        CHECK(r.shown().find("Grok did not take the model grok-4.7-build-fast") != std::string::npos);
        // The prompt the failed check ended sits at the FRONT of the queue, exactly once, with its owner.
        CHECK(r.snap().queue.size() == 1);
        const auto& back = r.snap().queue.front();
        CHECK(back.text == (peer_mail ? "mail-one" : "one") && back.shown);
        CHECK(back.is_peer == peer_mail && !back.is_wake);
    }
}

// Refused billing during the wait with a bus attempt that is NOT 0: the unbegun turn's prompt is handed
// back from the held peer text, not from a deferred prompt, so the driver's end must not queue it again.
// Mail is in the queue exactly once after the driver ends, and a second refusal adds no copy.
void test_acp_refused_billing_during_the_wait_with_a_bus_attempt_queues_once() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    r.refuse_billing = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    // A bus attempt, not 0: the held mail never becomes a deferred prompt, so the hand-back copies the held
    // peer text (sessions.cpp) while the driver's end would queue that same text again.
    CHECK(r.mgr->submit_bus_prompt("1", "mail-one", BusGive{1, 42, true, 0, false}).is_ok());
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    for (int i = 0; i < 12 && r.snap().open_turn != 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.count("\"session/prompt\"") == 0);  // v1 checks billing before it sends anything
    CHECK(r.snap().config.model.empty());         // nothing unconfirmed is left shown
    CHECK(r.snap().driver_down);                  // the driver ended on its failed check
    CHECK(r.snap().queue.size() == 1);
    CHECK(r.snap().queue.front().text == "mail-one" && r.snap().queue.front().shown);
    CHECK(r.snap().queue.front().is_peer && !r.snap().queue.front().is_wake);
    CHECK(r.snap().queue.front().give == 42);
    // A second refusal: the setting is chosen again and new mail wakes the driver; the failed check hands the
    // first mail back once more — still exactly one copy of it, ahead of the new mail.
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    CHECK(r.mgr->submit_bus_prompt("1", "mail-two", BusGive{1, 43, true, 0, false}).is_ok());
    for (int i = 0; i < 40 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 2);
    for (int i = 0; i < 40 && r.snap().open_turn != 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.snap().queue.size() == 2);
    CHECK(r.snap().queue.front().text == "mail-one" && r.snap().queue.front().shown);
    CHECK(r.snap().queue.back().text == "mail-two");
}

// A setting first sent after Grok's own turn ends starts its 45 s wait then: with no answer the deadline
// still fires, the held prompt goes back, and /stop frees the stuck turn instead of hanging it.
void test_acp_never_answered_setting_sent_after_groks_own_turn_gives_up() {
    for (const bool stop_first : {false, true}) {
        Rig r(Harness::Grok);
        r.never_answer_settings = true;
        open_acp_turn(r, "one");
        // Grok begins a turn of its own inside the open one: its lines are held, with no wake of their own.
        r.say(R"({"jsonrpc":"2.0","method":"_x.ai/queue/changed","params":{"entries":[],"runningKind":"prompt","runningPromptId":"subagent-completed-c","sessionId":"s-1"}})");
        r.say(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"OWN."}}}})");
        CHECK(r.snap().open_turn == 1);
        CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
        r.send("two");  // queued behind the open turn, held for the setting the own turn holds back
        std::uint64_t one_pid = 0;
        for (const auto& l : r.lines) {
            JsonValue d;
            if (!parse_json(l, d).is_ok()) continue;
            if (d.get_str("method").value_or("") == "session/prompt" && d.get_u64("id")) {
                one_pid = *d.get_u64("id");
                break;
            }
        }
        CHECK(one_pid != 0);
        // Answer the open turn: the queued prompt opens, still holding its prompt for the setting.
        r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(one_pid) + R"(,"result":{"stopReason":"end_turn"}})");
        for (int i = 0; i < 12 && r.snap().open_turn != 2; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(r.snap().open_turn == 2);
        CHECK(r.count("session/prompt") == 1);  // only "one" has left: "two" is held
        // The own turn ends: the wait lifts and the setting goes, unanswered, starting its 45 s wait now.
        r.say(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"s-1","update":{"sessionUpdate":"turn_completed","prompt_id":"subagent-completed-c","stop_reason":"end_turn"}}})");
        for (int i = 0; i < 40 && r.count("session/set_config_option") == 0; ++i)
            CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(r.count("session/set_config_option") == 1);  // sent after the own turn ended
        CHECK(r.count("session/prompt") == 1);              // ... and "two" never leaves
        if (stop_first) {
            CHECK(r.mgr->blank_slate("1").is_ok());
            CHECK(r.count("\"session/cancel\"") == 0);  // nothing runs to stop
        }
        r.now += 46'000;
        for (int i = 0; i < 12 && r.snap().open_turn != 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(r.snap().open_turn == 0);
        CHECK(r.count("\"session/prompt\"") == 1);  // "two" never written
        CHECK(r.snap().config.model.empty());         // nothing unconfirmed is left shown
        CHECK(r.shown().find("Grok did not take the model grok-4.7-build-fast: no answer within 45 s") !=
              std::string::npos);
        if (stop_first) {
            CHECK(r.snap().queue.empty());  // the stopped prompt is dropped, not queued again
        } else {
            CHECK(r.snap().queue.size() == 1);
            CHECK(r.snap().queue.front().text == "two" && r.snap().queue.front().shown);
        }
    }
}

// A setting that arrives while Grok runs a turn of its own waits for that turn: nothing is told into it,
// and the prompt the setting holds goes once the turn has ended and the setting has answered.
void test_acp_setting_waits_out_groks_own_turn() {
    Rig r(Harness::Grok);
    open_acp_turn(r, "one");
    // Grok begins a turn of its own inside the open one: its lines are held, with no wake of their own.
    r.say(R"({"jsonrpc":"2.0","method":"_x.ai/queue/changed","params":{"entries":[],"runningKind":"prompt","runningPromptId":"subagent-completed-c","sessionId":"s-1"}})");
    r.say(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"OWN."}}}})");
    CHECK(r.snap().open_turn == 1);
    CHECK(r.shown().find("OWN.") == std::string::npos);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("two");  // queued behind the open turn, so the wake the own turn would be is dropped, not opened
    std::uint64_t one_pid = 0;
    for (const auto& l : r.lines) {
        JsonValue d;
        if (!parse_json(l, d).is_ok()) continue;
        if (d.get_str("method").value_or("") == "session/prompt" && d.get_u64("id")) {
            one_pid = *d.get_u64("id");
            break;
        }
    }
    CHECK(one_pid != 0);
    // Answer the open turn: the queued prompt opens, still holding its prompt for the setting.
    r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(one_pid) + R"(,"result":{"stopReason":"end_turn"}})");
    for (int i = 0; i < 12 && r.snap().open_turn != 2; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 2);
    CHECK(r.count("session/prompt") == 1);  // only "one" has left: "two" is held
    CHECK(r.count("session/set_config_option") == 0);  // nothing is told into Grok's own turn
    // The own turn ends: the wait lifts, the setting goes, and its answer releases the prompt.
    r.say(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"s-1","update":{"sessionUpdate":"turn_completed","prompt_id":"subagent-completed-c","stop_reason":"end_turn"}}})");
    for (int i = 0; i < 40 && r.count("session/prompt") == 1; ++i)
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.count("session/set_config_option") == 1);  // sent after the own turn ended
    CHECK(r.count("session/prompt") == 2);              // ... and then "two" left
    end_acp_turn(r);
    CHECK(r.snap().open_turn == 0);
    CHECK(r.shown().find("P:one|") != std::string::npos && r.shown().find("P:two|") != std::string::npos);
}

// The same on a session that was already told a model and an effort: the choice made while Grok runs its own turn is told
// when that turn has ended, ahead of the prompt that waits, and that prompt runs on what the session shows. One more
// choice made while that one is unanswered waits for the turn after.
void test_acp_setting_after_an_earlier_one_waits_out_groks_own_turn() {
    for (const bool model : {true, false}) {
        for (const bool again : {false, true}) {
            Rig r(Harness::Grok);
            CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
            CHECK(r.mgr->set_model_or_effort("1", false, "medium").is_ok());
            open_acp_turn(r, "one");
            CHECK(r.acp_model == "grok-4.7-build-fast" && r.acp_effort == "medium");
            const auto told = r.count("session/set_config_option");
            r.say(R"({"jsonrpc":"2.0","method":"_x.ai/queue/changed","params":{"entries":[],"runningKind":"prompt","runningPromptId":"subagent-completed-c","sessionId":"s-1"}})");
            r.say(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"OWN."}}}})");
            CHECK(r.mgr->set_model_or_effort("1", model, model ? "grok-4.7" : "low").is_ok());
            r.send("two");
            std::uint64_t one_pid = 0;
            for (const auto& l : r.lines) {
                JsonValue d;
                if (parse_json(l, d).is_ok() && d.get_str("method").value_or("") == "session/prompt")
                    one_pid = d.get_u64("id").value_or(0);
            }
            CHECK(one_pid != 0);
            r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(one_pid) + R"(,"result":{"stopReason":"end_turn"}})");
            for (int i = 0; i < 12 && r.snap().open_turn != 2; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
            CHECK(r.snap().open_turn == 2 && r.count("\"session/prompt\"") == 1);
            CHECK(r.count("session/set_config_option") == told);    // nothing is told into Grok's own turn
            r.say(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"s-1","update":{"sessionUpdate":"turn_completed","prompt_id":"subagent-completed-c","stop_reason":"end_turn"}}})");
            for (int i = 0; i < 40 && r.count("session/set_config_option") == told; ++i) {
                CHECK(r.count("\"session/prompt\"") == 1);          // the prompt never leaves ahead of its setting
                CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
            }
            CHECK(r.count("session/set_config_option") > told && r.count("\"session/prompt\"") == 1);
            if (again) CHECK(r.mgr->set_model_or_effort("1", model, model ? "grok-4.7-build-fast" : "high").is_ok());
            for (int i = 0; i < 40 && r.count("\"session/prompt\"") == 1; ++i)
                CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
            CHECK(r.count("\"session/prompt\"") == 2);
            CHECK((model ? r.acp_model : r.acp_effort) == (model ? "grok-4.7" : "low"));    // what "two" runs on
            if (!again) CHECK((model ? r.snap().config.model : r.snap().config.effort) == (model ? "grok-4.7" : "low"));
            end_acp_turn(r);
            open_acp_turn(r, "three");
            CHECK(r.acp_model == r.snap().config.model && r.acp_effort == r.snap().config.effort);
            CHECK(r.shown().find("did not take") == std::string::npos);
            end_acp_turn(r);
        }
    }
}

// A model typed alone takes the effort with it, back to the new model's default (setting_commands.star), which only a fresh
// driver starts on. Typed while Grok runs its own turn inside the open one: what waits stays queued, Grok's own turn is shown
// as a turn of its own, and then the driver is ended and the prompt goes to the next, on what the session shows. Grok's
// turn may have ended before the open one, or not. With a child agent still at work no driver is ended: the model is told.
void test_acp_model_that_clears_the_effort_waits_out_groks_own_turn() {
    for (const bool ended_first : {false, true}) {
        for (const bool child : {false, true}) {
            Rig r(Harness::Grok);
            CHECK(r.mgr->set_model_and_effort("1", "grok-4.7-build-fast", "medium").is_ok());
            open_acp_turn(r, "one");
            CHECK(r.acp_model == "grok-4.7-build-fast" && r.acp_effort == "medium" && r.host.spawned_specs().size() == 1);
            if (child) r.say(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"s-1","update":{"sessionUpdate":"subagent_spawned","subagent_id":"w1","description":"Shard","model":"grok-4.7"}}})");
            r.say(R"({"jsonrpc":"2.0","method":"_x.ai/queue/changed","params":{"entries":[],"runningKind":"prompt","runningPromptId":"subagent-completed-c","sessionId":"s-1"}})");
            r.say(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"OWN."}}}})");
            const std::string own_end = R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"s-1","update":{"sessionUpdate":"turn_completed","prompt_id":"subagent-completed-c","stop_reason":"end_turn"}}})";
            CHECK(r.mgr->set_model_and_effort("1", "grok-4.7", "").is_ok());
            r.send("two");
            std::uint64_t one_pid = 0;
            for (const auto& l : r.lines) {
                JsonValue d;
                if (parse_json(l, d).is_ok() && d.get_str("method").value_or("") == "session/prompt")
                    one_pid = d.get_u64("id").value_or(0);
            }
            CHECK(one_pid != 0 && r.count("\"session/prompt\"") == 1);
            if (ended_first) r.say(own_end);
            r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(one_pid) + R"(,"result":{"stopReason":"end_turn"}})");
            CHECK(r.shown().find("OWN.") != std::string::npos || r.snap().growing_text.find("OWN.") != std::string::npos);
            if (!ended_first) {
                for (int i = 0; i < 5; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
                CHECK(r.count("\"session/prompt\"") == 1 && r.host.spawned_specs().size() == 1);
                if (!child) CHECK(r.snap().open_turn_is_wake && r.snap().queue.size() == 1);
                r.say(own_end);
            }
            // The fresh one's session is the harness's default until it is told.
            if (!child) r.acp_effort = "high";
            for (int i = 0; i < 40 && r.count("\"session/prompt\"") == 1; ++i)
                CHECK(r.mgr->poll_session("1", 0, r.now += 1000).is_ok());
            CHECK(r.count("\"session/prompt\"") == 2 && r.snap().open_turn != 0 && r.snap().queue.empty());
            CHECK(r.acp_model == "grok-4.7" && r.snap().config.model == "grok-4.7" && r.snap().config.effort.empty());
            CHECK(r.host.spawned_specs().size() == (child ? 1u : 2u));
            CHECK(r.acp_effort == (child ? "medium" : "high"));
            CHECK(r.shown().find("did not take") == std::string::npos);
            if (!child) continue;
            // The child agents have ended: the next turn has the fresh driver, on the default the session shows.
            r.say(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"s-1","update":{"sessionUpdate":"subagent_finished","subagent_id":"w1","status":"completed","will_wake":false,"output":"done"}}})");
            end_acp_turn(r);
            CHECK(r.snap().child_count == 0);
            r.acp_effort = "high";
            r.send("three");
            for (int i = 0; i < 40 && r.count("\"session/prompt\"") == 2; ++i)
                CHECK(r.mgr->poll_session("1", 0, r.now += 1000).is_ok());
            CHECK(r.count("\"session/prompt\"") == 3 && r.host.spawned_specs().size() == 2);
            CHECK(r.acp_model == "grok-4.7" && r.acp_effort == "high" && r.snap().config.effort.empty());
        }
    }
}

// v1 writes the model and effort with the send (supervisor.cpp:2344-2353): a turn runs on what was chosen when it opened,
// whatever is chosen after, also while its prompt still waits for Grok's own turn to end; the next turn has the later choice.
void test_acp_a_turn_runs_on_what_was_chosen_as_it_opened() {
    enum class When { BeforeOpen, AfterOpen, AfterOpenAgain, AfterWrite };
    for (const When when : {When::BeforeOpen, When::AfterOpen, When::AfterOpenAgain, When::AfterWrite}) {
        Rig r(Harness::Grok);
        const auto choose = [&](const char* model, const char* effort) {
            CHECK(r.mgr->set_model_and_effort("1", model, effort).is_ok());
        };
        const auto answer = [&] {   // the last prompt written
            std::uint64_t pid = 0;
            for (const auto& l : r.lines) {
                JsonValue d;
                if (parse_json(l, d).is_ok() && d.get_str("method").value_or("") == "session/prompt") pid = d.get_u64("id").value_or(0);
            }
            CHECK(pid != 0);
            r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(pid) + R"(,"result":{"stopReason":"end_turn"}})");
        };
        const auto until_prompts = [&](std::size_t n) {
            for (int i = 0; i < 40 && r.count("\"session/prompt\"") < n; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
            CHECK(r.count("\"session/prompt\"") == n);
        };
        choose("grok-4.7-build-fast", "medium");
        open_acp_turn(r, "one");
        r.say(R"({"jsonrpc":"2.0","method":"_x.ai/queue/changed","params":{"entries":[],"runningKind":"prompt","runningPromptId":"subagent-completed-c","sessionId":"s-1"}})");
        r.say(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s-1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"OWN."}}}})");
        r.send("two");
        r.send("three");
        if (when == When::BeforeOpen) choose("grok-4.7", "low");
        if (when == When::AfterOpenAgain) choose("grok-4.7", "high");
        answer();
        CHECK(r.snap().open_turn == 2 && r.count("\"session/prompt\"") == 1);     // two is open, its prompt not written
        if (when == When::AfterOpen || when == When::AfterOpenAgain) choose(when == When::AfterOpen ? "grok-4.7" : "grok-4.7-build-fast", "low");
        r.say(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":"s-1","update":{"sessionUpdate":"turn_completed","prompt_id":"subagent-completed-c","stop_reason":"end_turn"}}})");
        until_prompts(2);
        if (when == When::AfterWrite) choose("grok-4.7", "low");
        const std::string model = when == When::BeforeOpen || when == When::AfterOpenAgain ? "grok-4.7" : "grok-4.7-build-fast";
        const std::string effort = when == When::BeforeOpen ? "low" : when == When::AfterOpenAgain ? "high" : "medium";
        CHECK(r.acp_model == model && r.acp_effort == effort);
        answer();
        until_prompts(3);
        CHECK(r.snap().open_turn == 3 && r.acp_model == r.snap().config.model && r.acp_effort == "low");
        CHECK(r.acp_model == (when == When::AfterOpenAgain ? "grok-4.7-build-fast" : "grok-4.7"));
        CHECK(r.shown().find("did not take") == std::string::npos && r.host.spawned_specs().size() == 1);
    }
}

// Claude is told both without a wait, and a refusal may come late: after the person has chosen another model with the same
// effort, and even after a turn has opened on it. That choice stands, and is told. Beside a model that is refused too, the
// effort goes back as it does alone.
void test_a_late_refusal_of_claudes_takes_back_no_later_choice() {
    enum class Late { No, SameTurn, NextTurn, BothRefused };
    for (const Late late : {Late::No, Late::SameTurn, Late::NextTurn, Late::BothRefused}) {
        Rig r;
        const auto answer = [&](const std::string& id, bool refused) {
            r.say(R"({"type":"control_response","response":{"subtype":")" + std::string(refused ? "error" : "success") +
                  R"(","error":"refused","request_id":")" + id + R"("}})");
        };
        CHECK(r.mgr->set_model_and_effort("1", "sonnet", "low").is_ok());
        r.send("one");
        r.say(kResult);
        CHECK(r.mgr->set_model_and_effort("1", "opus", "high").is_ok());
        const auto at = r.lines.size();
        r.send("two");
        CHECK(r.lines.size() == at + 3);
        const std::string model = request_id(r.lines[at]), effort = request_id(r.lines[at + 1]);
        const bool again = late == Late::SameTurn || late == Late::NextTurn;
        if (again) CHECK(r.mgr->set_model_and_effort("1", "sonnet", "high").is_ok());
        answer(model, late == Late::BothRefused);
        if (late == Late::NextTurn) {
            r.say(kResult);
            r.send("three");
        }
        answer(effort, true);
        CHECK(r.snap().config.model == (late == Late::No ? "opus" : "sonnet"));
        CHECK(r.snap().config.effort == (again ? "high" : "low"));
        r.say(kResult);
        const auto next = r.lines.size();
        r.send("four");
        bool told = false;
        for (auto i = next; i < r.lines.size(); ++i) told = told || r.lines[i].find("\"effortLevel\":\"high\"") != std::string::npos;
        CHECK(told == again);
    }
}

// The effort is refused of the model the turn opened on, by the list of that model or by the harness's own word. Chosen
// again meanwhile with another model, it stands and is the next turn's; with the same model it goes back; and a model
// that is refused goes back whatever effort was chosen since.
void test_acp_a_refusal_takes_back_no_later_choice() {
    for (const bool by_list : {true, false}) {
        for (const char* later : {"medium", "low", ""}) {   // "": no later choice
            Rig r(Harness::Grok);
            r.narrow_fast_efforts = by_list;
            CHECK(r.mgr->set_model_and_effort("1", "grok-4.7-build-fast", "medium").is_ok());
            r.send("one");
            for (int i = 0; i < 40 && r.snap().open_turn != 1; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
            CHECK(r.snap().open_turn == 1 && r.count("\"session/prompt\"") == 0);
            if (*later) CHECK(r.mgr->set_model_and_effort("1", "grok-4.7", later).is_ok());
            r.refuse_acp_set = !by_list;    // the model's answer is on its way already: the effort is what is refused
            for (int i = 0; i < 40 && r.count("\"session/prompt\"") == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
            r.refuse_acp_set = false;
            CHECK(r.count("\"session/prompt\"") == 1 && r.acp_model == "grok-4.7-build-fast" && r.acp_effort == "high");
            CHECK(r.snap().config.effort == later && r.snap().config.model == (*later ? "grok-4.7" : "grok-4.7-build-fast"));
            CHECK(r.shown().find("N:") != std::string::npos);     // said all the same
            if (!*later) continue;
            end_acp_turn(r);
            open_acp_turn(r, "two");
            CHECK(r.acp_model == "grok-4.7" && r.acp_effort == later);
            end_acp_turn(r);
        }
    }
    Rig r(Harness::Grok);
    r.refuse_acp_set = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 40 && r.snap().open_turn != 1; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.count("\"session/prompt\"") == 0);
    CHECK(r.mgr->set_model_or_effort("1", false, "low").is_ok());
    for (int i = 0; i < 40 && r.count("\"session/prompt\"") == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().config.model.empty() && r.snap().config.effort == "low" && r.acp_model == "grok-4.7");
}

// A setting's answer arriving after the 45 s limit is too late: the wait is already cleared, so it matches
// nothing, and the choice stays back; the next turn still opens and runs.
void test_acp_late_answer_after_give_up_is_ignored() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    std::uint64_t set_id = 0;
    for (const auto& l : r.lines) {
        JsonValue d;
        if (!parse_json(l, d).is_ok()) continue;
        if (d.get_str("method").value_or("") == "session/set_config_option" && d.get_u64("id"))
            set_id = *d.get_u64("id");
    }
    CHECK(set_id != 0);
    r.now += 46'000;
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.snap().config.model.empty());
    r.never_answer_settings = false;
    r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(set_id) + R"(,"result":{"configOptions":)" +
          acp_config_options(Harness::Grok, "grok-4.7-build-fast", r.acp_effort) + R"(}})");
    CHECK(r.snap().config.model.empty());  // the choice stays back: the late answer matches nothing
    CHECK(r.snap().open_turn == 0);
    // The timed-out prompt waits again ahead, so "two" joins behind it and "one" runs first.
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "one");
    r.now += 5'000;
    open_acp_turn(r, "two");
    std::string first_prompt;
    for (const auto& l : r.lines) {
        if (l.find("\"session/prompt\"") == std::string::npos) continue;
        first_prompt = l;
        break;
    }
    CHECK(first_prompt.find("one") != std::string::npos);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "two");
    // Ending "one"'s recovered turn opens "two" behind it in the same poll.
    {
        std::uint64_t pid = 0;
        for (const auto& l : r.lines) {
            JsonValue d;
            if (!parse_json(l, d).is_ok()) continue;
            if (d.get_str("method").value_or("") == "session/prompt" && d.get_u64("id")) pid = *d.get_u64("id");
        }
        CHECK(pid != 0);
        r.say(R"({"jsonrpc":"2.0","id":)" + std::to_string(pid) + R"(,"result":{"stopReason":"end_turn"}})");
    }
    for (int i = 0; i < 12 && r.snap().open_turn != 0 && r.count("\"session/prompt\"") == 1; ++i)
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.count("\"session/prompt\"") == 2);  // "two" left right behind "one"
    CHECK(r.snap().open_turn == 3 && r.snap().queue.empty());  // one failed, one recovered, now two
    CHECK(r.shown().find("P:one|") != std::string::npos && r.shown().find("P:two|") != std::string::npos);
    end_acp_turn(r);
    CHECK(r.host.spawned_specs().size() == 2);  // the give-up ended the first driver; the rest runs on the second
}

// A batch that must be written at once (another AI's message beside the AI's own timer) is split when a setting has to be
// answered first, after that setting was told: with no turn open its wait has its 45 s all the same.
void test_acp_setting_told_for_a_split_batch_gives_up() {
    Rig r(Harness::Grok);
    open_acp_turn(r, "one");
    end_acp_turn(r);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    const BusGive both{1, 7, true, 0, false, true};
    CHECK(r.mgr->submit_bus_prompt("1", "mail-and-timer", both).message() == DriverSessionManager::kSplitBeforeQueue);
    CHECK(r.count("session/set_config_option") == 1 && r.snap().open_turn == 0 && r.mgr->driver_not_ready("1"));
    r.now += 44'000;
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.mgr->driver_not_ready("1"));
    r.now += 2'000;
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(!r.mgr->driver_not_ready("1") && r.snap().config.model.empty());
    CHECK(r.shown().find("Grok did not take the model grok-4.7-build-fast: no answer within 45 s") != std::string::npos);
    r.never_answer_settings = false;
    open_acp_turn(r, "two");
    end_acp_turn(r);
}

// Changed twice, the last wins: one set carries the last choice, judged once, ahead of the prompt.
void test_acp_two_changes_last_wins() {
    Rig r(Harness::Grok);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7").is_ok());
    const auto mark = r.lines.size();
    open_acp_turn(r, "one");
    std::size_t fast_at = r.lines.size(), plain_at = r.lines.size(), prompt_at = r.lines.size();
    for (std::size_t i = mark; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"value\":\"grok-4.7-build-fast\"") != std::string::npos)
            fast_at = std::min(fast_at, i);
        if (r.lines[i].find("\"value\":\"grok-4.7\"") != std::string::npos) plain_at = std::min(plain_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(fast_at == r.lines.size());
    CHECK(plain_at < prompt_at);
    CHECK(r.shown() == "P:one|");
    end_acp_turn(r);
}

// /stop during the wait: the prompt is dropped and no cancel is sent; the 45 s limit ends the turn still unbegun.
void test_acp_stop_during_the_wait_drops_the_prompt() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.count("\"session/cancel\"") == 0);  // nothing runs to stop
    r.now += 46'000;
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.count("\"session/prompt\"") == 0);  // never written
    CHECK(r.count("\"session/cancel\"") == 0);
    CHECK(r.snap().queue.empty());
    CHECK(r.shown().find("Grok did not take the model grok-4.7-build-fast: no answer within 45 s") !=
          std::string::npos);
}

// /clear during the wait: everything about the wait goes with the old driver; the prompt never leaves.
void test_acp_clear_during_the_wait_drops_everything() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
    CHECK(r.mgr->clear_session_context("1").is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.snap().queue.empty());
    CHECK(r.count("\"session/prompt\"") == 0);  // never written
    CHECK(r.snap().config.model == "grok-4.7-build-fast");  // the choice stays; the wait does not
    r.now += 46'000;
    for (int i = 0; i < 12; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.snap().queue.empty());
    CHECK(r.count("\"session/prompt\"") == 0);  // still never written, past the 45 s limit
    CHECK(r.snap().config.model == "grok-4.7-build-fast");  // the choice stays still
}

// The driver dies during the wait: another AI's message waits again, its entry shown already, exactly once:
// the deferred prompt keeps it, and the in-memory text is not kept beside it.
void test_acp_peer_message_waits_out_driver_death() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    CHECK(r.mgr->submit_prompt("1", "peer-one", nullptr, true, ++r.now).is_ok());
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
    r.host.exit_all(1);
    CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 0);
    CHECK(r.count("\"session/prompt\"") == 0);  // never written
    CHECK(r.snap().queue.size() == 1);
    CHECK(r.snap().queue.front().text == "peer-one");
    CHECK(r.snap().queue.front().is_peer);
    CHECK(r.snap().queue.front().shown);
}

// What rides a turn's prompt does not ride one held for a setting: that prompt may never be written, and the notes would
// be gone with it.
void test_acp_notes_do_not_ride_a_held_prompt() {
    for (const bool held : {true, false}) {
        Rig r(Harness::Grok);
        r.never_answer_settings = true;
        int taken = 0;
        r.mgr->set_turn_rider([&](const std::string&, const std::string&) { return TurnRider{"\n\nRIDING-NOTES", [&] { ++taken; }}; });
        if (held) CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
        r.send("one");
        for (int i = 0; i < 12; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(r.snap().open_turn == 1);
        CHECK(r.count("\"session/prompt\"") == (held ? 0u : 1u));
        CHECK(taken == (held ? 0 : 1) && r.count("RIDING-NOTES") == (held ? 0u : 1u));
        if (!held) continue;
        r.now += 46'000;  // the setting is given up, and its driver with it
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(taken == 0);
    }
}

// A change made while the first is unanswered: the second model waits for the next turn, while the new effort is
// picked up at the first model's answer and told before the held prompt.
void test_acp_change_during_the_wait_waits_for_the_next_turn() {
    Rig r(Harness::Grok);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    // Look before polling: Rig::send now polls until the turn is open (the window merge), so a poll here
    // would already read the setting's answer and send the held prompt.
    for (int i = 0; i < 40; ++i) {
        if (r.snap().open_turn == 1) break;
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    }
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // the first model is still unanswered
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "medium").is_ok());
    const auto mark = r.lines.size();
    for (int i = 0; i < 40 && r.count("\"session/prompt\"") == 0; ++i)
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    std::size_t effort_at = r.lines.size(), prompt_at = r.lines.size();
    for (std::size_t i = mark; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("\"reasoning_effort\"") != std::string::npos)
            effort_at = std::min(effort_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
        CHECK(r.lines[i].find("\"value\":\"grok-4.7\"") == std::string::npos);  // the second model waits
    }
    CHECK(effort_at == r.lines.size());  // nor the effort: the turn runs on what was chosen when it opened (v1)
    CHECK(prompt_at < r.lines.size());
    CHECK(r.shown() == "P:one|");
    end_acp_turn(r);
    const auto mark2 = r.lines.size();
    open_acp_turn(r, "two");
    std::size_t model_at = r.lines.size();
    prompt_at = r.lines.size();
    for (std::size_t i = mark2; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("\"value\":\"grok-4.7\"") != std::string::npos)
            model_at = std::min(model_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(model_at < prompt_at);  // ... and the second model is told on the next turn
    CHECK(r.acp_model == "grok-4.7" && r.acp_effort == "medium");
    CHECK(r.shown() == "P:one|P:two|");
    end_acp_turn(r);
}

// The effort is judged by the new model's own levels and sent again after every model change (finding 4): the
// same effort, still chosen, reaches the session again once the new model answers.
void test_acp_effort_is_resent_after_a_model_change() {
    Rig r(Harness::Grok);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "medium").is_ok());
    open_acp_turn(r, "one");
    end_acp_turn(r);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7").is_ok());
    const auto mark = r.lines.size();
    open_acp_turn(r, "two");
    std::size_t effort_sets = 0;
    std::size_t prompt_at = r.lines.size();
    for (std::size_t i = mark; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/set_config_option\"") != std::string::npos &&
            r.lines[i].find("\"reasoning_effort\"") != std::string::npos &&
            r.lines[i].find("\"medium\"") != std::string::npos)
            ++effort_sets;
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(effort_sets == 1);
    CHECK(prompt_at < r.lines.size());
    CHECK(r.shown() == "P:one|P:two|");
    end_acp_turn(r);
}

// A different effort level list per model (finding 4): judged by the new model's answer, the unlisted effort goes
// back to the one in use, in v1's words.
void test_acp_unlisted_effort_under_the_new_model_goes_back() {
    Rig r(Harness::Grok);
    r.narrow_fast_efforts = true;
    open_acp_turn(r, "one");
    end_acp_turn(r);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    CHECK(r.mgr->set_model_or_effort("1", false, "medium").is_ok());
    open_acp_turn(r, "two");
    CHECK(r.snap().config.effort.empty());
    CHECK(r.count("\"reasoning_effort\"") == 0);
    CHECK(r.shown().find("This ACP session offers low effort for grok-4.7-build-fast, not medium.") !=
          std::string::npos);
}

// The model goes by session/set_model when the session lists no model option (finding 2's fallback), ahead of the
// prompt that needs it.
void test_acp_model_fallback_set_model_is_told() {
    Rig r(Harness::Grok);
    r.omit_acp_model = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    const auto mark = r.lines.size();
    open_acp_turn(r, "one");
    std::size_t set_at = r.lines.size(), prompt_at = r.lines.size();
    for (std::size_t i = mark; i < r.lines.size(); ++i) {
        if (r.lines[i].find("\"session/set_model\"") != std::string::npos &&
            r.lines[i].find("grok-4.7-build-fast") != std::string::npos)
            set_at = std::min(set_at, i);
        if (r.lines[i].find("\"session/prompt\"") != std::string::npos) prompt_at = std::min(prompt_at, i);
    }
    CHECK(set_at < r.lines.size());
    CHECK(prompt_at < r.lines.size());
    CHECK(set_at < prompt_at);
    CHECK(r.shown() == "P:one|");
    end_acp_turn(r);
}

// Refused by the harness: the session says so and uses the one before, as Claude's refusal does.
void test_acp_refused_model_goes_back() {
    Rig r(Harness::Grok);
    r.refuse_acp_set = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    open_acp_turn(r, "one");
    CHECK(r.snap().config.model.empty());
    CHECK(r.shown().find("did not take the model grok-4.7-build-fast") != std::string::npos);
}

// Back to the default, which v1 never tells an ACP session (acp_select sends only what the turn names): the idle
// driver ends, and the next one starts on the harness's defaults, in the same conversation.
void test_acp_back_to_the_default_is_a_fresh_driver() {
    Rig r(Harness::Grok);
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    open_acp_turn(r, "one");
    end_acp_turn(r);
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(r.count("grok-4.7-build-fast") == 1);
    CHECK(r.mgr->set_model_or_effort("1", true, "").is_ok());
    open_acp_turn(r, "two");
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.count("grok-4.7-build-fast") == 1);
    CHECK(r.shown() == "P:one|P:two|");
}


// The ACP wait stores the person's prompt as deferred, like Stella's deferred prompts: a cut loses nothing,
// and the write is not marked done before the driver takes a byte.
void test_acp_waiting_person_prompt_is_deferred_and_survives_a_cut() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
    CHECK(r.snap().deferred_write_turn == 0);    // not marked written: a crash must not lose it
    CHECK(r.snap().deferred_person_prompt && r.snap().deferred_person_prompt->text == "one");
    r.mem.kill();
    r.mgr.reset();
    r.store.reset();
    r.mem.clean_reboot();
    CHECK(st::Store::open(r.mem, "take", st::OpenOptions{}, r.store).is_ok());
    r.reopen();
    CHECK(!r.snap().stopped_by_person && r.snap().open_turn == 0);
    CHECK(r.snap().queue.size() == 1);
    CHECK(r.snap().queue.front().text == "one" && r.snap().queue.front().shown);
    CHECK(!r.snap().queue.front().is_peer && !r.snap().queue.front().is_wake);
    CHECK(r.shown() == "P:one|");
    // It runs once on the next driver. The resumed session is told again, so let the answer through.
    r.never_answer_settings = false;
    r.now += 5'000;
    const auto prompts = r.count("\"session/prompt\"");
    for (int i = 0; i < 40 && r.count("\"session/prompt\"") == prompts; ++i)
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.count("\"session/prompt\"") == prompts + 1);
    CHECK(r.shown() == "P:one|");
    end_acp_turn(r);
}

// A peer's words waiting on the setting survive a cut or a driver death exactly once.
void test_acp_waiting_peer_mail_is_kept_once() {
    for (const bool power_cut : {true, false}) {
        Rig r(Harness::Grok);
        r.never_answer_settings = true;
        CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
        CHECK(r.mgr->submit_prompt("1", "peer-one", nullptr, true, ++r.now).is_ok());
        for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i)
            CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(r.snap().open_turn == 1);
        CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
        if (power_cut) {
            r.mem.kill();
            r.mgr.reset();
            r.store.reset();
            r.mem.clean_reboot();
            CHECK(st::Store::open(r.mem, "take", st::OpenOptions{}, r.store).is_ok());
            r.reopen();
        } else {
            r.host.exit_all(1);
            CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        }
        CHECK(r.snap().open_turn == 0);
        CHECK(r.snap().queue.size() == 1);
        CHECK(r.snap().queue.front().text == "peer-one" && r.snap().queue.front().shown);
        CHECK(r.snap().queue.front().is_peer);
    }
}

// The setting's last answer releases the waiting prompt at once, as the Muse model's does: on the other read
// path a consumed line returns before the end-of-poll push, so without this the prompt sits until a later line.
void test_acp_answer_releases_the_waiting_prompt_at_once() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
    std::uint64_t set_id = 0;
    for (const auto& l : r.lines) {
        JsonValue d;
        if (!parse_json(l, d).is_ok()) continue;
        if (d.get_str("method").value_or("") == "session/set_config_option" && d.get_u64("id"))
            set_id = *d.get_u64("id");
    }
    CHECK(set_id != 0);
    proto::LineReader lr(proto::kMaxLineBytes);
    CHECK(r.mgr
              ->feed_raw_chunk("1", lr,
                               R"({"jsonrpc":"2.0","id":)" + std::to_string(set_id) + R"(,"result":{}})" + "\n",
                               ++r.now)
              .is_ok());
    CHECK(r.count("\"session/prompt\"") == 1);  // released at once, not at a later line
    end_acp_turn(r);
    CHECK(r.shown() == "P:one|");
}

// A handover cannot take the driver while the opener waits: the prompt it holds would be lost.
void test_acp_handover_waits_for_the_setting_answer() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
    HandoverProcessState held;
    CHECK(r.mgr->detach_session_for_handover("1", held).code() == st::Status::Code::Refused);
}

// A steer cannot pass the waiting prompt: it stays pending while the setting is unanswered.
void test_acp_steer_waits_for_the_setting_answer() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
    CHECK(r.mgr->steer_open_turn("1", "later", true, nullptr, ++r.now).is_ok());
    CHECK(r.count("\"session/prompt\"") == 0);  // still held: the steer queues behind it
    CHECK(r.count("interject") == 0);             // and nothing of the steer reached the driver
    CHECK(r.snap().pending_steers.size() == 1);
}

// The driver is not ready while the opener waits: its session/setModel or set_config_option is still owed.
void test_acp_driver_not_ready_during_the_wait() {
    Rig r(Harness::Grok);
    r.never_answer_settings = true;
    CHECK(r.mgr->set_model_or_effort("1", true, "grok-4.7-build-fast").is_ok());
    r.send("one");
    for (int i = 0; i < 12 && r.snap().open_turn == 0; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
    CHECK(r.snap().open_turn == 1);
    CHECK(r.count("\"session/prompt\"") == 0);  // held for the setting's answer
    CHECK(r.mgr->driver_not_ready("1"));
}

// The driver has died before the server's next look, and the model or the effort was changed meanwhile: the setting is
// written before the prompt, and its write fails first. The words are in the conversation at once and go once, with the next
// driver, which has the setting. A stop before the server sees the end leaves them there, and nothing goes.
void test_a_prompt_behind_a_setting_is_kept_when_the_driver_had_died() {
    constexpr const char* words = "written behind a setting";
    struct Case {
        Harness h;
        bool model;
        const char* next;
        bool own_call = false;      // Grok with no model option: session/set_model
    };
    const std::vector<Case> cases = {
        {Harness::Claude, true, "opus"},
        {Harness::Claude, false, "low"},
        {Harness::Grok, true, "grok-4.7-build-fast"},
        {Harness::Grok, true, "grok-4.7-build-fast", true},
        {Harness::Grok, false, "low"},
        {Harness::Antigravity, true, "gemini-4-hydrogen"},
        {Harness::Antigravity, false, "low"},
        {Harness::Muse, true, "muse-wonder"},   // its effort goes with the prompt
    };
    for (const Case& c : cases) {
        for (const bool stop : {false, true}) {
            std::printf("  %s %s%s%s\n", std::string(harness_name(c.h)).c_str(), c.next, c.own_call ? " by its own call" : "",
                        stop ? ", stopped" : "");
            Rig r(c.h);
            r.omit_acp_model = c.own_call;
            r.send("one");
            for (int i = 0; i < 40 && r.count(c.h == Harness::Muse ? "turn/start" : "one") == 0; ++i)
                CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
            CHECK(r.snap().open_turn == 1);
            if (c.h == Harness::Claude) {
                r.say(kResult);
            } else if (c.h == Harness::Muse) {
                std::string id;
                for (const auto& l : r.lines) {
                    JsonValue v;
                    if (parse_json(l, v).is_ok() && v.get_str("method") == "turn/start") id = v.get("id")->dump();
                }
                r.say(muse_answers::result(id, R"({"turnId":"t1"})"));
                r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"s-1","turnId":"t1","terminal":"completed"}})");
            } else {
                end_acp_turn(r);
            }
            CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && r.host.spawned_specs().size() == 1);
            CHECK(r.mgr->set_model_or_effort("1", c.model, c.next).is_ok());
            const auto written = r.lines.size();
            const auto shown_once = [&] {
                const std::string all = r.shown(), entry = std::string("P:") + words + "|";
                const auto at = all.find(entry);
                return at != std::string::npos && all.find(entry, at + 1) == std::string::npos;
            };

            r.host.exit_all(1);
            std::uint64_t turn = 77;
            CHECK(r.mgr->submit_prompt("1", words, &turn, false, ++r.now).is_ok());
            CHECK(turn == 0 && r.snap().open_turn == 0 && r.lines.size() == written);
            CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == words && shown_once());
            if (stop) CHECK(r.mgr->blank_slate("1").is_ok() && r.snap().queue.empty() && shown_once());
            // The fresh one's session is the harness's default until it is told.
            r.acp_model = c.h == Harness::Antigravity ? "gemini-4-carbon" : "grok-4.7";
            r.acp_effort = "high";
            for (int i = 0; i < 40; ++i) {
                CHECK(r.mgr->poll_session("1", 0, r.now += 100).is_ok());
                // Muse says that it has the model.
                if (c.h != Harness::Muse || r.lines.size() == written) continue;
                JsonValue v;
                if (parse_json(r.lines.back(), v).is_ok() && v.get_str("method") == "session/setModel" && r.count(words) == 0)
                    r.say(muse_answers::result(v.get("id")->dump(), "{}"));
            }
            CHECK(shown_once());
            if (stop) {
                CHECK(r.host.spawned_specs().size() == 1 && r.count(words) == 0 && r.snap().stopped_by_person);
                continue;
            }
            CHECK(r.host.spawned_specs().size() == 2 && r.count(words) == 1 && r.snap().queue.empty());
            CHECK((c.model ? r.snap().config.model : r.snap().config.effort) == c.next);
            bool told = false;
            if (c.h == Harness::Claude) {
                const auto& argv = r.host.spawned_specs().back().argv;
                told = std::any_of(argv.begin(), argv.end(), [&](const std::string& a) {
                    return c.model ? a == c.next : a == std::string("--effort=") + c.next;
                });
            } else {
                for (auto i = written; i < r.lines.size() && r.lines[i].find(words) == std::string::npos; ++i)
                    told = told || r.lines[i].find(c.next) != std::string::npos;
            }
            CHECK(told);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    (void)argv;
    if (argc != 1) return 2;
    test_a_prompt_behind_a_setting_is_kept_when_the_driver_had_died();
    test_a_model_claude_has_not_goes_back();
    test_the_old_drivers_lines_are_not_the_new_ones();
    test_a_running_claude_is_told();
    test_a_refused_model_goes_back();
    test_back_to_the_default_is_a_fresh_driver();
    test_a_failed_turn_gives_it_back();
    test_a_cut_turn_says_so();
    test_a_later_turn_leaves_it_alone();
    test_given_back_then_failed_is_not_queued_twice();
    test_no_write_lacks_them();
    test_written_into_the_turn();
    test_given_back_is_shown_once();
    test_joined_next_turn();
    test_a_tool_call_is_ended_not_the_turn();
    test_claude_reads_it_when_the_call_has_ended();
    test_whose_call_it_is();
    test_a_stop_lifting_prompt_joins_up_to_ranked_replay();
    test_take_queue_exit_keeps_ranked_replay_first();
    test_take_queue_survives_power_loss_without_resuming_old_turn(false);
    test_take_queue_survives_power_loss_without_resuming_old_turn(true);
    test_a_join_past_the_line_limit();
    test_one_shown_already_is_not_shown_again();
    test_a_failed_commit_stops_nothing();
    test_settings_say_nothing();
    test_muse_is_told_as_v1_tells_it();
    test_grok_model_reaches_the_session_as_v1_selects_it();
    test_antigravity_model_and_effort_reach_the_session_as_v1_selects_them();
    test_acp_effort_the_session_does_not_offer_goes_back();
    test_acp_unlisted_effort_goes_back_to_the_effort_in_use();
    test_acp_refused_model_goes_back();
    test_acp_back_to_the_default_is_a_fresh_driver();
    test_acp_change_between_turns_is_told();
    test_acp_resumed_session_is_told();
    test_acp_change_during_load_waits_for_options();
    test_acp_unanswered_setting_gives_up();
    test_acp_unanswered_setting_goes_back_when_the_account_check_fails();
    test_acp_refused_billing_during_the_wait_ends_the_driver();
    test_acp_refused_billing_during_the_wait_with_a_bus_attempt_queues_once();
    test_acp_never_answered_setting_sent_after_groks_own_turn_gives_up();
    test_acp_setting_waits_out_groks_own_turn();
    test_acp_setting_after_an_earlier_one_waits_out_groks_own_turn();
    test_acp_setting_told_for_a_split_batch_gives_up();
    test_acp_a_turn_runs_on_what_was_chosen_as_it_opened();
    test_acp_a_refusal_takes_back_no_later_choice();
    test_a_late_refusal_of_claudes_takes_back_no_later_choice();
    test_acp_model_that_clears_the_effort_waits_out_groks_own_turn();
    test_acp_late_answer_after_give_up_is_ignored();
    test_acp_two_changes_last_wins();
    test_acp_stop_during_the_wait_drops_the_prompt();
    test_acp_clear_during_the_wait_drops_everything();
    test_acp_peer_message_waits_out_driver_death();
    test_acp_notes_do_not_ride_a_held_prompt();
    test_acp_change_during_the_wait_waits_for_the_next_turn();
    test_acp_effort_is_resent_after_a_model_change();
    test_acp_unlisted_effort_under_the_new_model_goes_back();
    test_acp_model_fallback_set_model_is_told();
    test_acp_waiting_person_prompt_is_deferred_and_survives_a_cut();
    test_acp_waiting_peer_mail_is_kept_once();
    test_acp_answer_releases_the_waiting_prompt_at_once();
    test_acp_handover_waits_for_the_setting_answer();
    test_acp_steer_waits_for_the_setting_answer();
    test_acp_driver_not_ready_during_the_wait();
    std::printf("app_drivers_take_queue: %d checks passed\n", g_checks);
    return 0;
}
