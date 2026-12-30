// Muse's nexus tools after a call that passed Muse's own limit (tool_link.h), through the real session manager: told to
// reconnect, or a new host at the next turn, and the AI's one line, whose words are v1's (tests/driver/tool_link_cases.json).
// A mock process stands in for Muse; no real time, sockets or network.
#include "json.h"
#include "muse_answers.h"
#include "rpc_rig.h"
#include "sessions.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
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

constexpr const char* kForfeit = R"({"jsonrpc":"2.0","method":"mcpServer/forfeited","params":{"sessionId":"root","server":"nexus","reason":"operationTimeout","consecutiveFailedReconnects":0}})";

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<JsonValue> written;
    bool answers = true;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1765000000000ULL;
    int turns = 0;

    Rig() {
        host.set_reply_handler([this](std::string_view line) {
            JsonValue v;
            CHECK(parse_json(line, v).is_ok());
            written.push_back(v);
            return answers ? muse_answers::at_start(line, "root") : std::vector<std::string>{};
        });
        CHECK(st::Store::open(mem, "tool-link", st::OpenOptions{}, store).is_ok());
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
        cfg.harness = Harness::Muse;
        cfg.binary = "/bin/driver";
        static int made = 0;
        const fs::path home = fs::current_path() / "tool-link-homes" / std::to_string(++made);
        fs::create_directories(home);
        cfg.account_home = home.string();
        cfg.project_dir = home.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    void polls(int n) {
        for (int i = 0; i < n; ++i) CHECK(mgr->poll_session("s", 0, now += 10).is_ok());
    }
    void say(const std::string& line) {
        host.enqueue_stdout_all(line);
        polls(1);
    }
    std::size_t count(const std::string& method) const {
        std::size_t n = 0;
        for (const auto& w : written) n += w.get_str("method") == method ? 1 : 0;
        return n;
    }
    const JsonValue& last(const std::string& method) const {
        for (auto it = written.rbegin(); it != written.rend(); ++it) {
            if (it->get_str("method") == method) return *it;
        }
        std::fprintf(stderr, "%s was never written\n", method.c_str());
        std::exit(1);
    }
    void turn(const char* text) {
        CHECK(mgr->submit_prompt("s", text, nullptr, false, now += 10).is_ok());
        polls(muse_answers::kStartPolls);
        CHECK(snap().open_turn != 0);
        const std::string id = "t" + std::to_string(++turns);
        say(muse_answers::result(last("turn/start").get("id")->dump(), R"({"status":"accepted","turnId":")" + id + R"("})"));
    }
    void ends() {
        say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t)" + std::to_string(turns) +
            R"(","terminal":"completed"}})");
        CHECK(snap().open_turn == 0);
    }
    // The note as the AI's next tool result would give it.
    std::string told() {
        const auto note = mgr->tool_note("s");
        if (!note) return "";
        note->given = true;
        return note->text;
    }
    void answer(const std::string& body) {
        say(R"({"jsonrpc":"2.0","id":)" + last("mcpServer/reconnect").get("id")->dump() + "," + body + "}");
    }
};

// v1's line for a way back (muse, forfeited).
std::string words(const std::string& outcome) {
    std::ifstream in(NEXUS_TOOL_LINK_CASES, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    JsonValue doc;
    CHECK(parse_json(text.str(), doc).is_ok());
    for (const auto& c : *doc.get("cases")->as_array()) {
        if (c.get_str("harness") == "muse" && c.get_str("outcome") == outcome &&
            c.get_str("cause")->find("operationTimeout") != std::string::npos)
            return *c.get_str("line");
    }
    std::fprintf(stderr, "no case for %s\n", outcome.c_str());
    std::exit(1);
}

constexpr const char* kUp = R"("result":{"reconnected":true})";
constexpr const char* kRefused = R"("error":{"code":-32000,"message":"server failed to start"})";

// In a turn, and between turns: told at once, the turn untouched, the AI told once.
void a_forfeit_is_answered_with_a_reconnect() {
    for (const bool in_turn : {true, false}) {
        Rig r;
        r.turn("work");
        if (!in_turn) r.ends();
        const std::uint64_t open = r.snap().open_turn;
        const std::size_t hosts = r.host.spawned_specs().size();
        r.say(kForfeit);
        CHECK(r.count("mcpServer/reconnect") == 1);
        const JsonValue ask = r.last("mcpServer/reconnect");
        CHECK(ask.get_str("id") == "nexus-reconnect-1" && ask.get("params")->as_object()->size() == 2);
        CHECK(ask.get("params")->get_str("sessionId") == "root" && ask.get("params")->get_str("server") == "nexus");
        CHECK(r.told().empty());
        r.answer(kUp);
        CHECK(r.snap().open_turn == open && !r.snap().last_turn_errored);
        CHECK(r.told() == words("reconnected"));
        CHECK(r.told().empty());
        if (in_turn) r.ends();
        r.turn("more");
        CHECK(r.host.spawned_specs().size() == hosts);
    }
}

// Refused three times: the turn that runs goes on, and the next has a new host, which the AI is told of once.
void a_host_that_cannot_reconnect_is_replaced() {
    Rig r;
    r.turn("work");
    const std::size_t hosts = r.host.spawned_specs().size();
    r.say(kForfeit);
    for (std::size_t asked = 1; asked <= 3; ++asked) {
        CHECK(r.count("mcpServer/reconnect") == asked);
        r.answer(kRefused);
    }
    CHECK(r.count("mcpServer/reconnect") == 3 && r.snap().open_turn != 0);
    r.ends();
    CHECK(r.host.spawned_specs().size() == hosts && r.told().empty());
    r.turn("more");
    CHECK(r.host.spawned_specs().size() == hosts + 1 && r.count("session/resume") == 1);
    CHECK(r.last("turn/start").get("params")->get_str("displayText") == "more" && r.snap().return_owed == 0);
    CHECK(r.told() == words("new-host"));
    CHECK(r.told().empty());
    r.ends();
    r.turn("and more");
    CHECK(r.host.spawned_specs().size() == hosts + 1);
}

// Codex, Grok and Antigravity say nothing when their connection goes: the server's end of it does. The turn at work goes on,
// the next has a new host, and its AI is told once. One that ends with its driver, or Claude's, is none of this.
void a_connection_that_ends_with_no_notice() {
    rpc_rig::Rig r(Harness::Codex, "tool-link-silent");
    CHECK(r.ok);
    std::vector<std::string> log;
    r.mgr->set_driver_log([&](std::string_view line) { log.emplace_back(line); });
    const auto logged = [&](std::string_view what) {
        return std::count_if(log.begin(), log.end(), [&](const auto& l) { return l.find(what) != std::string::npos; });
    };
    CHECK(r.submit("work", false) && r.starts.size() == 1);
    CHECK(r.say(r.start_answer(r.starts[0].id, "t1")) && r.say(r.started("t1")));
    const std::size_t hosts = r.host.spawned_specs().size();
    r.mgr->tools_connection_ended("s", "the harness closed its end of it", false);
    r.mgr->tools_connection_ended("s", "the harness closed its end of it", false);
    CHECK(logged("codex: the AI's nexus tools are down (the connection ended: the harness closed its end of it)") == 1);
    CHECK(r.snap().open_turn != 0 && r.say(r.says("t1", "Done")) && r.say(r.completed("t1")));
    CHECK(r.snap().open_turn == 0 && r.ai_text() == "Done|" && !r.mgr->tool_note("s"));
    CHECK(r.host.spawned_specs().size() == hosts);
    CHECK(r.submit("more", false));
    for (int i = 0; i < 40 && r.starts.size() < 2; ++i) CHECK(r.poll());
    CHECK(r.starts.size() == 2 && r.host.spawned_specs().size() == hosts + 1 && logged("starting a new host for this turn") == 1);
    const auto note = r.mgr->tool_note("s");
    CHECK(note && note->text == ToolLink::new_host_note("the connection ended: the harness closed its end of it"));
    CHECK(r.say(r.start_answer(r.starts[1].id, "t2")) && r.say(r.started("t2")) && r.say(r.completed("t2")));
    CHECK(r.submit("and more", false) && r.starts.size() == 3 && r.host.spawned_specs().size() == hosts + 1);
    // Mail that opens the turn on the new host keeps its attempt through the boot.
    CHECK(r.say(r.start_answer(r.starts[2].id, "t3")) && r.say(r.started("t3")) && r.say(r.completed("t3")));
    r.mgr->tools_connection_ended("s", "the harness closed its end of it", false);
    CHECK(r.mgr->submit_bus_prompt("s", "a letter", BusGive{1, 42}).is_ok());
    for (int i = 0; i < 40 && r.starts.size() < 4; ++i) CHECK(r.poll());
    CHECK(r.starts.size() == 4 && r.host.spawned_specs().size() == hosts + 2 && r.snap().opening_give == 42);

    Rig muse;
    muse.turn("work");
    muse.mgr->tools_connection_ended("s", "the harness closed its end of it", false);
    CHECK(!muse.mgr->adapter("s")->tool_link().down());
}

// A forfeit after the first was answered overtakes it: the older answer says nothing.
void only_the_latest_answer_counts() {
    Rig r;
    r.turn("work");
    r.say(kForfeit);
    const std::string first = r.last("mcpServer/reconnect").get("id")->dump();
    r.say(kForfeit);
    CHECK(r.count("mcpServer/reconnect") == 2);
    r.say(R"({"jsonrpc":"2.0","id":)" + first + "," + kUp + "}");
    CHECK(r.told().empty());
    r.answer(kUp);
    CHECK(!r.told().empty() && r.snap().open_turn != 0);
}

// While a resumed session opens, its notifications are a replay and dropped; this one is news.
void a_forfeit_while_a_conversation_is_resumed_is_heard() {
    Rig r;
    r.turn("work");
    r.ends();
    r.host.exit_all(0);
    r.polls(3);
    r.answers = false;
    CHECK(r.mgr->submit_prompt("s", "again", nullptr, false, r.now += 10).is_ok());
    while (r.written.back().get_str("method") != "session/resume") {
        for (const auto& l : muse_answers::at_start(r.written.back().dump(), "root")) r.host.enqueue_stdout_all(l);
        r.polls(1);
    }
    // A sub-agent's meanwhile is not the AI's own.
    r.say(R"({"jsonrpc":"2.0","method":"mcpServer/forfeited","params":{"sessionId":"child","server":"nexus"}})");
    CHECK(r.count("mcpServer/reconnect") == 1);
    CHECK(r.last("mcpServer/reconnect").get_str("id") != "nexus-reconnect-1");
    r.say(kForfeit);
    CHECK(r.count("mcpServer/reconnect") == 2 && r.last("mcpServer/reconnect").get_str("id") == "nexus-reconnect-1");
}

// Two prompts wait while the host that lost its tools ends its turn: the new one is given them in their order.
void what_waits_keeps_its_order_on_the_new_host() {
    Rig r;
    r.turn("work");
    const std::size_t hosts = r.host.spawned_specs().size();
    r.say(kForfeit);
    for (int i = 0; i < 3; ++i) r.answer(kRefused);
    for (const char* text : {"first", "second"}) {
        CHECK(r.mgr->submit_prompt("s", text, nullptr, /*is_peer=*/true, r.now += 10).is_ok());
    }
    CHECK(r.snap().queue.size() == 2 && r.snap().open_turn != 0);
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    r.polls(muse_answers::kStartPolls);
    CHECK(r.host.spawned_specs().size() == hosts + 1 && r.snap().open_turn != 0);
    CHECK(r.last("turn/start").get("params")->get_str("displayText")->find("first") != std::string::npos);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "second");
}

// Its sub-agents end with the host, and the AI is told why in the turn that opens.
void sub_agents_of_the_old_host_are_returned() {
    Rig r;
    r.turn("work");
    r.say(R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"itemId":"c1","kind":"subagent","status":"inProgress","controlStatus":"running","agentPath":"main/spark/1","turnId":"t1"}}})");
    r.say(kForfeit);
    for (int i = 0; i < 3; ++i) r.answer(kRefused);
    r.ends();
    CHECK(r.snap().child_count == 1);
    const std::size_t hosts = r.host.spawned_specs().size();
    r.turn("more");
    CHECK(r.host.spawned_specs().size() == hosts + 1 && r.snap().child_count == 0);
    const std::string sent = r.last("turn/start").dump();
    CHECK(sent.find("RETURNED: your driver was restarted because its connection to the nexus tools") != std::string::npos);
    CHECK(sent.find("more") != std::string::npos);
}

// The link goes down while the host starts: it has had no turn, so its turn runs on it, and only the next has a new one.
void a_host_that_starts_without_its_tools_still_runs_the_prompt() {
    Rig r;
    CHECK(r.mgr->start_driver("s").is_ok());
    const std::size_t hosts = r.host.spawned_specs().size();
    r.polls(5);
    CHECK(r.mgr->codex_boot_state("s") != "ready");
    r.say(R"({"jsonrpc":"2.0","method":"mcpServer/forfeited","params":{}})");  // names nothing to ask back: down at once
    r.turn("work");
    CHECK(r.host.spawned_specs().size() == hosts && r.count("turn/start") == 1);
    r.ends();
    r.turn("more");
    CHECK(r.host.spawned_specs().size() == hosts + 1 && r.count("turn/start") == 2);
}

// Another server of Muse's, or a sub-agent's session: asked back too, and the AI's own link is not touched by either.
void anothers_forfeit_costs_the_host_nothing() {
    for (const char* whose : {R"("sessionId":"root","server":"other")", R"("sessionId":"child","server":"nexus")"}) {
        Rig r;
        r.turn("work");
        const std::size_t hosts = r.host.spawned_specs().size();
        r.say(R"({"jsonrpc":"2.0","method":"mcpServer/forfeited","params":{)" + std::string(whose) + "}}");
        const std::string theirs = r.last("mcpServer/reconnect").get("id")->dump();
        r.say(kForfeit);  // the AI's own at the same time: neither overtakes the other
        CHECK(r.count("mcpServer/reconnect") == 2);
        r.answer(kUp);
        CHECK(r.told() == words("reconnected"));
        r.say(R"({"jsonrpc":"2.0","id":)" + theirs + "," + kRefused + "}");
        for (int i = 0; i < 2; ++i) r.answer(kRefused);
        CHECK(r.count("mcpServer/reconnect") == 4 && r.told().empty());
        r.ends();
        r.turn("more");
        CHECK(r.host.spawned_specs().size() == hosts);
    }
}

// JSON-RPC allows an error of null beside a result; and a request with no answer in 45 s is no way back.
void a_null_error_is_none_and_silence_is_down() {
    Rig r;
    r.turn("work");
    const std::size_t hosts = r.host.spawned_specs().size();
    r.say(kForfeit);
    r.answer(R"("error":null,"result":{"reconnected":true})");
    CHECK(!r.told().empty() && r.count("mcpServer/reconnect") == 1);
    r.say(kForfeit);
    r.ends();
    r.now += ToolLink::kAnswerMs - 1'000;
    r.turn("in time");
    CHECK(r.host.spawned_specs().size() == hosts);
    r.now += 1'000;
    r.ends();
    r.turn("late");
    CHECK(r.host.spawned_specs().size() == hosts + 1 && r.told() == words("new-host"));
}

// The note joins what the tool said; an error's words have it too; anything else is left as it is, the note not given.
void the_note_goes_with_a_tools_answer() {
    std::string ok = R"({"jsonrpc":"2.0","id":7,"result":{"content":[{"type":"text","text":"done"}],"isError":false}})";
    JsonValue v;
    CHECK(join_tool_note(ok, "N") && parse_json(ok, v).is_ok());
    CHECK(v.get_u64("id") == 7u && v.get("result")->get_bool("isError") == false);
    const auto& content = *v.get("result")->get("content")->as_array();
    CHECK(content.size() == 2 && content[0].get_str("text") == "done" && content[1].get_str("text") == "N");
    std::string refused = R"({"jsonrpc":"2.0","id":"a","error":{"code":-32000,"message":"REFUSED"}})";
    CHECK(join_tool_note(refused, "N") && parse_json(refused, v).is_ok());
    CHECK(v.get("error")->get_str("message") == "REFUSED\nN" && v.get("error")->get_i64("code") == -32000);
    for (const char* other : {"", "not json", R"({"jsonrpc":"2.0","id":1,"result":{}})"}) {
        std::string same = other;
        CHECK(!join_tool_note(same, "N") && same == other);
    }
}

}  // namespace

int main() {
#define RUN(call)                       \
    do {                                \
        std::printf("RUN %s\n", #call); \
        std::fflush(stdout);            \
        call;                           \
    } while (0)
    RUN(a_forfeit_is_answered_with_a_reconnect());
    RUN(a_host_that_cannot_reconnect_is_replaced());
    RUN(a_connection_that_ends_with_no_notice());
    RUN(only_the_latest_answer_counts());
    RUN(a_forfeit_while_a_conversation_is_resumed_is_heard());
    RUN(what_waits_keeps_its_order_on_the_new_host());
    RUN(sub_agents_of_the_old_host_are_returned());
    RUN(a_host_that_starts_without_its_tools_still_runs_the_prompt());
    RUN(anothers_forfeit_costs_the_host_nothing());
    RUN(a_null_error_is_none_and_silence_is_down());
    RUN(the_note_goes_with_a_tools_answer());
    std::printf("PASS tool_link_test\n");
    return 0;
}
