// What a session's transcript holds, as v1.0.80's does (port piece D1): a line for each tool Claude used, another AI's
// message as an entry of its own, an answer to the person's command, an account switch, a compaction.
// The expected tool lines are what v1's toolSummary (drivers/claude/src/driver.ts:517) gives for the same input.
// No process, no real time: a mock host and an in-memory store.
#include "sessions.h"
#include "driver_messages.h"
#include "json.h"
#include "tool_line.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
using Item = SessionSnapshot::TranscriptItem;
using Kind = Item::Kind;

int g_checks = 0;

#define CHECK(expr)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(expr)) {                                                                 \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #expr);    \
            std::abort();                                                              \
        }                                                                              \
    } while (false)

struct Bench {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::vector<std::string> log;

    explicit Bench(Harness harness) {
        CHECK(st::Store::open(mem, "entries", st::OpenOptions{}, store).is_ok());
        open();
        SessionConfig cfg;
        cfg.session_id = "7";
        cfg.ai_name = "emma";
        cfg.harness = harness;
        cfg.binary = "/bin/fixture";
        // Grok's and Antigravity's room is written there at each start (rooms.h), inside the test's own directory.
        const auto home = std::filesystem::current_path() / "transcript-entries-homes" / std::string(harness_name(harness));
        std::filesystem::create_directories(home);
        std::filesystem::permissions(home, std::filesystem::perms::owner_all);
        cfg.account_home = home.string();
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    void open() {
        mgr.reset();
        CHECK(DriverSessionManager::open(*store, host, "guid", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        // The admin seat's Mock driver starts unwalled in the library as shipped.
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_driver_log([this](std::string_view line) { log.emplace_back(line); });
    }
    const SessionSnapshot& snap() const { return *mgr->session("7"); }
    const std::vector<Item>& items() const { return snap().transcript; }
    void raw(const std::string& line) {
        host.enqueue_stdout_all(line);
        CHECK(mgr->poll_session("7", 0, 1000).is_ok());
    }
    void say(const proto::DriverMessage& m) { raw(proto::encode_driver_message(m)); }
    std::uint64_t prompt(const std::string& text) {
        std::uint64_t turn = 0;
        CHECK(mgr->submit_prompt("7", text, &turn).is_ok());
        CHECK(turn != 0);
        return turn;
    }
};

std::string tool_use(const std::string& name, const std::string& input) {
    return R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m1","content":[{"type":"text","text":""},)"
           R"({"type":"tool_use","id":"t1","name":")" + name + R"(","input":)" + input + "}]}}";
}

void test_claude_tool_lines_are_v1s() {
    struct Case { const char* name; const char* input; const char* line; };
    const std::string two_hundred_and_one(201, 'x');
    const std::vector<Case> cases{
        {"Bash", R"({"description":"List files","command":"ls -la"})", "Bash: ls -la"},
        {"Bash", R"({"command":"a\n\tb  c\u2028d "})", "Bash: a b  c d"},
        {"Read", R"({"file_path":"/w/a.cpp","limit":3})", "Read: /w/a.cpp"},
        {"NotebookEdit", R"({"notebook_path":"/w/n.ipynb"})", "NotebookEdit: /w/n.ipynb"},
        {"Grep", R"({"pattern":"x+","path":"src"})", "Grep: src"},
        {"WebFetch", R"({"prompt":"what","url":"https://example.org"})", "WebFetch: https://example.org"},
        {"Task", R"({"prompt":"do it","description":"Run audit"})", "Task: Run audit"},
        // No field that names what it acts on: the input itself, in the order it was written.
        {"TodoWrite", R"({"todos": [ {"status":"done","content":"a b"} ], "all":true})",
         R"(TodoWrite: {"todos":[{"status":"done","content":"a b"}],"all":true})"},
        {"ExitPlanMode", "{}", "ExitPlanMode: ExitPlanMode"},
        {"Bash", R"({"command":""})", R"(Bash: {"command":""})"},
        {"mcp__nexus__nexus_ask_secret", R"({"why":"to sign in","what":"oauth-token","account":"main"})",
         "mcp__nexus__nexus_ask_secret: main oauth-token: to sign in"},
    };
    for (const auto& c : cases) {
        Bench b(Harness::Claude);
        b.prompt("go");
        b.raw(tool_use(c.name, c.input));
        CHECK(b.items().size() == 2);
        if (b.items()[1].text != c.line) std::fprintf(stderr, "got: %s\nwant: %s\n", b.items()[1].text.c_str(), c.line);
        CHECK(b.items()[1].kind == Kind::Tool && b.items()[1].text == c.line && !b.items()[1].peer);
    }
    {
        Bench b(Harness::Claude);
        b.prompt("go");
        b.raw(tool_use("Bash", "{\"command\":\"" + two_hundred_and_one + "\"}"));
        CHECK(b.items()[1].text == "Bash: " + std::string(199, 'x') + "\xE2\x80\xA6");
    }
    // At most 200 UTF-16 units, the last an ellipsis; a character outside the basic plane counts two and is not cut.
    CHECK(cut_units(two_hundred_and_one, 200) == std::string(199, 'x') + "\xE2\x80\xA6");
    CHECK(cut_units(std::string(200, 'x'), 200) == std::string(200, 'x'));
    CHECK(cut_units(std::string(198, 'x') + "\xF0\x9F\x98\x80yy", 200) == std::string(198, 'x') + "\xE2\x80\xA6");
    CHECK(tool_entry_line("Bash", std::string(40000, 'x')).size() == 32768);
    CHECK(tool_entry_line("B", std::string(32764, 'x') + "\xC3\xA9").size() == 32767);  // never half a character
}

// A bus send is no line, and v1's other harnesses write none.
void test_tools_with_no_line() {
    Bench b(Harness::Claude);
    b.prompt("go");
    b.raw(tool_use("mcp__nexus__nexus_bus_send", R"({"to":"rowan","body":"hi"})"));
    CHECK(b.items().size() == 1);

    // Grok is given its first prompt once its session is open (row 2.3).
    Bench g(Harness::Grok);
    g.host.set_reply_handler([](std::string_view line) -> std::vector<std::string> {
        JsonValue v;
        if (!parse_json(line, v).is_ok() || !v.get_u64("id")) return {};
        const std::string id = std::to_string(*v.get_u64("id"));
        const auto method = v.get_str("method").value_or("");
        if (method == "initialize") return {R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})"};
        if (method == "session/new") return {R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"sessionId":"root"}})"};
        return {};
    });
    CHECK(g.mgr->submit_prompt("7", "go").is_ok());
    for (int i = 0; i < 4 && g.snap().open_turn == 0; ++i) CHECK(g.mgr->poll_session("7", 0, 1000).is_ok());
    CHECK(g.snap().open_turn != 0);
    g.raw(R"({"method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"tool_call","toolCallId":"1","kind":"execute","title":"ls"}}})");
    CHECK(g.items().size() == 1);
}

void test_tool_line_stands_between_the_texts_around_it() {
    Bench b(Harness::Mock);
    const auto turn = b.prompt("go");
    b.say(proto::Text{turn, "Looking."});
    b.say(proto::Tool{turn, "Read", "a.cpp"});
    b.say(proto::Text{turn, "Found it."});
    b.say(proto::Done{turn, proto::Outcome::Ok, {}, {}});
    CHECK(b.items().size() == 4);
    CHECK(b.items()[1].kind == Kind::AiText && b.items()[1].text == "Looking.");
    CHECK(b.items()[2].kind == Kind::Tool && b.items()[2].text == "Read: a.cpp" && b.items()[2].turn == turn);
    // The driver ended the block for the tool: what follows is a block of its own.
    CHECK(b.items()[3].text == "Found it." && !b.items()[3].continues);
}

void test_bus_message_opens_a_turn_as_its_own_entry() {
    Bench b(Harness::Mock);
    std::uint64_t turn = 0;
    CHECK(b.mgr->submit_prompt("7", "ENVELOPE", &turn, true, 0,
                               std::vector<std::string>{"nexus/rowan\nhello\n\nare you there", "nexus/stella\nx\n\ny"})
              .is_ok());
    CHECK(turn != 0);
    CHECK(b.items().size() == 2);
    CHECK(b.items()[0].kind == Kind::Bus && b.items()[0].peer && b.items()[0].text == "nexus/rowan\nhello\n\nare you there");
    CHECK(b.items()[1].kind == Kind::Bus && b.items()[1].text == "nexus/stella\nx\n\ny");
    b.say(proto::Tool{turn, "Read", "a"});
    CHECK(b.items()[2].kind == Kind::Tool && b.items()[2].peer);
}

// Queued behind the person's turn, through a restart of the server: shown once, when its turn opens.
void test_queued_bus_message_is_shown_when_its_turn_opens() {
    Bench b(Harness::Mock);
    const auto turn = b.prompt("go");
    std::uint64_t queued = 9;
    CHECK(b.mgr->submit_prompt("7", "ENVELOPE", &queued, true, 0, std::vector<std::string>{"nexus/rowan\nhello\n\nhi"}).is_ok());
    CHECK(queued == 0 && b.items().size() == 1);
    CHECK(b.snap().queue.size() == 1 && b.snap().queue[0].bus_shown->size() == 1);
    {
        std::unique_ptr<DriverSessionManager> again;    // what a restarted server reads
        CHECK(DriverSessionManager::open(*b.store, b.host, "guid", "/srv", again).is_ok());
        const auto& queue = again->session("7")->queue;
        // Behind the "go on" that the turn cut by the restart is owed (v1 supervisor.cpp:171-192).
        CHECK(queue.size() == 2 && queue[0].is_wake);
        CHECK(queue[1].bus_shown == std::vector<std::string>{"nexus/rowan\nhello\n\nhi"});
    }
    b.say(proto::Done{turn, proto::Outcome::Ok, {}, {}});
    CHECK(b.items().size() == 2 && b.items()[1].kind == Kind::Bus && b.items()[1].text == "nexus/rowan\nhello\n\nhi");
}

// A message Claude never took is given back as the other AI's, and its entry is not made a second time.
void test_untaken_bus_steer_is_not_shown_twice() {
    Bench b(Harness::Claude);
    b.prompt("go");
    CHECK(b.mgr->steer_open_turn("7", "ENVELOPE", false, nullptr, 1000,
                                 std::vector<std::string>{"nexus/rowan\nhello\n\nhi"}).is_ok());
    CHECK(b.items().size() == 2 && b.items()[1].kind == Kind::Bus);
    const std::string result = R"({"type":"result","subtype":"success","is_error":false,"result":"ok"})";
    b.raw(result);
    b.raw(result);
    CHECK(b.snap().open_turn == 2 && b.snap().open_turn_is_peer);
    CHECK(b.items().size() == 2);
}

// Mail given again after a cut turn: an entry the transcript has is left out, one that was never made stays, and of two
// messages with the same words each needs its own.
void test_mail_given_again_is_not_shown_twice() {
    Bench b(Harness::Mock);
    const std::string hi = "nexus/rowan\nhello\n\nhi", other = "nexus/rowan\nhello\n\nthe other";
    CHECK(b.mgr->submit_prompt("7", "ENVELOPE", nullptr, true, 0, std::vector<std::string>{hi, "nexus/stella\nx\n\ny"}).is_ok());
    b.open();
    std::vector<std::string> shown{hi, other, hi};
    b.mgr->leave_out_shown("7", {0, 1, 2}, shown);
    CHECK(shown == (std::vector<std::string>{hi, other}));
    shown = {hi, hi};
    b.mgr->leave_out_shown("7", {0}, shown);    // the second is new, not given before
    CHECK(shown == std::vector<std::string>{hi});
    shown = {hi};
    b.mgr->leave_out_shown("7", {}, shown);
    CHECK(shown == std::vector<std::string>{hi});
}

// An entry says which message it shows, stored, queued or steered: one that has it is not shown again, whenever it is given,
// and one with the same words and another id is.
void test_an_entry_says_which_message_it_shows() {
    Bench b(Harness::Mock);
    const std::string hi = "nexus/rowan\nhello\n\nhi";
    BusGive give{7, 3};
    give.ids = {"nx-1-aa"};
    const auto turn = b.prompt("go");
    CHECK(b.mgr->submit_bus_prompt("7", "ENVELOPE", give, nullptr, true, std::vector<std::string>{hi}).is_ok());
    {
        std::unique_ptr<DriverSessionManager> again;    // through a restart, queued
        CHECK(DriverSessionManager::open(*b.store, b.host, "guid", "/srv", again).is_ok());
        CHECK(again->session("7")->queue.back().bus_ids == give.ids);
    }
    b.say(proto::Done{turn, proto::Outcome::Ok, {}, {}});
    CHECK(b.items().size() == 2 && b.items()[1].source == "nx-1-aa");
    BusGive steered{7, 4};
    steered.ids = {"nx-1-bb"};
    CHECK(b.mgr->steer_bus_turn("7", "ENVELOPE", steered, std::vector<std::string>{hi}).is_ok());
    CHECK(b.items().size() == 3 && b.items()[2].source == "nx-1-bb");
    SessionSnapshot::TranscriptItem read;
    CHECK(decode_transcript_item(encode_transcript_item(b.items()[2]), read).is_ok() && read.source == "nx-1-bb");
    std::vector<std::string> shown{hi, hi, hi}, ids{"nx-1-bb", "nx-1-cc", ""};
    b.mgr->leave_out_shown("7", {}, shown, &ids);
    CHECK(shown.size() == 2 && ids == (std::vector<std::string>{"nx-1-cc", ""}));
    b.mgr->leave_out_shown("7", {0}, shown, &ids);     // given before, and never shown: the same words are another's
    CHECK(shown.size() == 2);
}

// Nothing to show (an outside AI's own broadcast come back): the envelope is not shown in its place.
void test_nothing_to_show_shows_nothing() {
    Bench b(Harness::Mock);
    std::uint64_t turn = 0;
    CHECK(b.mgr->submit_prompt("7", "ENVELOPE", &turn, true, 0, std::vector<std::string>{}).is_ok());
    CHECK(turn != 0 && b.items().empty());
    CHECK(b.mgr->steer_open_turn("7", "ENVELOPE 2", false, nullptr, 0, std::vector<std::string>{}).is_ok());
    CHECK(b.items().empty());
}

// Taken into the person's running turn: below the words shown so far, and the reply goes on under it.
void test_bus_message_steered_into_a_turn() {
    Bench b(Harness::Mock);
    const auto turn = b.prompt("go");
    b.say(proto::Text{turn, "First half"});
    CHECK(b.mgr->steer_open_turn("7", "ENVELOPE", false, nullptr, 0,
                                 std::vector<std::string>{"nexus/rowan\nhello\n\nhi"}).is_ok());
    b.say(proto::Text{turn, ", second half."});
    b.say(proto::Done{turn, proto::Outcome::Ok, {}, {}});
    CHECK(b.items().size() == 4);
    CHECK(b.items()[1].text == "First half" && !b.items()[1].continues);
    CHECK(b.items()[2].kind == Kind::Bus && !b.items()[2].peer);
    CHECK(b.items()[3].text == ", second half." && b.items()[3].continues);
}

void test_answers_and_the_account_switch_are_marked_and_kept() {
    Bench b(Harness::Mock);
    CHECK(b.mgr->append_mid_turn_notice("7", "A note.").is_ok());
    CHECK(b.mgr->submit_user_command("7", "/info").is_ok());
    CHECK(b.mgr->apply_model_effort_command("7", true, "opus", "").is_ok());
    const std::string text = "Switched to account pat@example.org (work)";
    CHECK(b.mgr->append_account_switch("7", text, 35).is_ok());
    CHECK(!b.mgr->append_account_switch("7", text, text.size() + 1).is_ok());
    const auto check = [&](const std::vector<Item>& items) {
        CHECK(items.size() == 4);
        CHECK(!items[0].answer && items[1].answer && items[2].answer && !items[3].answer);
        CHECK(items[3].text == text && items[3].account_email_end == 35);
        CHECK(items[3].text.substr(0, items[3].account_email_end) == "Switched to account pat@example.org");
    };
    check(b.items());
    b.open();   // read again from the store
    check(b.items());
}

void test_compaction() {
    Bench b(Harness::Mock);
    const auto turn = b.prompt("go");
    b.say(proto::Text{turn, "Before."});
    b.say(proto::Compaction{true, false});
    CHECK(b.snap().compacting && b.items().size() == 1);
    b.say(proto::Compaction{true, false});
    b.say(proto::Compaction{false, true});
    CHECK(!b.snap().compacting && b.items().size() == 3);
    CHECK(b.items()[1].text == "Before." && b.items()[2].compaction && b.items()[2].text == "Context compacted.");
    // A failed one shows nothing and is logged.
    b.say(proto::Compaction{true, false});
    b.log.clear();
    b.say(proto::Compaction{false, false});
    CHECK(!b.snap().compacting && b.items().size() == 3 && b.log.size() == 1);
    // One the turn's end leaves open is cleared, with a line in the log.
    b.say(proto::Compaction{true, false});
    b.log.clear();
    b.say(proto::Done{turn, proto::Outcome::Ok, {}, {}});
    CHECK(!b.snap().compacting && b.items().size() == 3 && b.log.size() == 1);
}

std::string compactions(HarnessAdapter& a, const std::vector<std::string>& lines) {
    std::string out;
    for (const auto& line : lines) {
        std::vector<proto::DriverMessage> events;
        CHECK(a.feed_vendor_line(line, 1, events, 1).is_ok());
        for (const auto& e : events) {
            if (const auto* c = std::get_if<proto::Compaction>(&e)) out += c->start ? "s" : c->ok ? "o" : "f";
        }
    }
    return out;
}

void test_compaction_as_claude_and_codex_report_it() {
    const auto status = [](const std::string& rest) { return R"({"type":"system","subtype":"status",)" + rest + "}"; };
    const std::string begin = status(R"("status":"compacting")"), none = status(R"("status":null)");
    const std::string boundary = R"({"type":"system","subtype":"compact_boundary","compact_metadata":{}})";
    HarnessAdapter a(Harness::Claude);
    CHECK(compactions(a, {none, boundary}) == "");
    CHECK(compactions(a, {begin, begin, status(R"("status":"requesting")"),
                          status(R"("status":null,"compact_result":"success")"), none}) == "so");
    CHECK(compactions(a, {begin, status(R"("status":null,"compact_result":"failed")")}) == "sf");
    CHECK(compactions(a, {begin, boundary, none}) == "so");
    CHECK(compactions(a, {begin, none}) == "sf");

    HarnessAdapter c(Harness::Codex);
    c.bind_codex_thread("root");
    const auto item = [](const char* method, const char* thread) {
        return std::string(R"({"method":")") + method + R"(","params":{"threadId":")" + thread +
               R"(","turnId":"t","item":{"type":"contextCompaction","id":"c"}}})";
    };
    CHECK(compactions(c, {item("item/started", "root"), item("item/started", "root"), item("item/completed", "root")}) == "so");
    CHECK(compactions(c, {item("item/completed", "root")}) == "o");
    CHECK(compactions(c, {item("item/started", "child"), item("item/completed", "child")}) == "");
}

void test_compaction_message_round_trip() {
    proto::DriverMessage m;
    CHECK(proto::encode_driver_message(proto::Compaction{true, false}).find("\"ok\"") == std::string::npos);
    CHECK(proto::decode_driver_message(R"({"kind":"compaction","phase":"end","ok":true})", m).is_ok());
    CHECK(std::holds_alternative<proto::Compaction>(m) && std::get<proto::Compaction>(m).ok);
    CHECK(!proto::decode_driver_message(R"({"kind":"compaction","phase":"end"})", m).is_ok());
    CHECK(!proto::decode_driver_message(R"({"kind":"compaction","phase":"middle"})", m).is_ok());
}

// A failure is told only where v1 tells it (src/server/driver_messages.cpp driverMessageShown), in plain words with the
// technical text after them; the rest are logged, and the turn is still an errored one.
void test_failures_as_v1_tells_them() {
    struct Case { proto::ErrorCode code; const char* cause; const char* id; MessageShown shown; };
    using E = proto::ErrorCode;
    const std::vector<Case> cases{
        {E::Harness, "could not load the nexus toolbox: RPC failed", "toolbox_failed", MessageShown::Shown},
        {E::Other, "Claude did not take the model opus-9", "model_unavailable", MessageShown::Shown},
        {E::SessionNotFound, "", "conversation_not_resumed", MessageShown::Shown},
        {E::NoCredential, "sign in", "sign_in_needed", MessageShown::Broken},
        {E::UsageLimit, "limit", "usage_limit", MessageShown::Broken},
        {E::Harness, "The harness sent an RPC line longer than 5 bytes", "harness_unresponsive", MessageShown::Broken},
        {E::Harness, "The driver failed the turn: x", "turn_failed", MessageShown::Broken},
        {E::Other, "Emma is now using paid extra usage", "extra_usage", MessageShown::Quiet},
        {E::Other, "something new", "unrecognized", MessageShown::Broken},
    };
    for (const auto& c : cases) {
        const auto id = driver_message_id(driver_error_code_name(c.code), c.cause);
        if (id != c.id) std::fprintf(stderr, "%s: %s\n", c.cause, std::string(id).c_str());
        CHECK(id == c.id && driver_message_shown(id) == c.shown);
    }

    Bench b(Harness::Mock);
    std::vector<std::string> asked;
    b.mgr->set_failure_words([&](const DriverSessionManager::FailureFacts& f) {
        asked.push_back(f.id + "/" + f.ai + "/" + f.harness + "/" + f.cause);
        return std::string("Plain words.");
    });
    auto turn = b.prompt("one");
    proto::Error e;
    e.turn = turn;
    e.code = E::Harness;
    e.cause = "refused the nexus tool nexus_mail";
    e.fix = "Restart it.";
    b.say(e);
    CHECK(asked.size() == 1 && asked[0] == "toolbox_failed/emma/mock/Refused the nexus tool nexus_mail");
    const Item told = b.items().back();
    CHECK(told.kind == Kind::Notice && told.text == "Plain words.\n\nemma's driver reports: refused the nexus tool nexus_mail. Restart it.");
    CHECK(told.text.substr(told.detail_start).rfind("emma's driver reports:", 0) == 0);
    const auto before = b.items().size();
    turn = b.prompt("two");
    e.turn = turn;
    e.cause = "The driver failed the turn: broken";
    b.log.clear();
    b.say(e);
    CHECK(b.items().size() == before + 1);      // the prompt alone
    CHECK(b.log.size() == 1 && b.log[0].find("The driver failed the turn: broken") != std::string::npos);
    CHECK(b.snap().last_turn_errored && b.snap().last_error_message == "The driver failed the turn: broken");

    // Of no turn: told too. And the deciding words may stand past where the kept message is cut.
    e.turn.reset();
    e.cause = std::string(700, 'x') + " refused the nexus tool nexus_mail";
    const auto count = b.items().size();
    b.say(e);
    CHECK(b.items().size() == count + 1 && b.items().back().turn == 0 && b.items().back().detail_start == 14);
    // With no words for it, v1's technical text alone.
    b.mgr->set_failure_words([](const DriverSessionManager::FailureFacts&) { return std::string(); });
    e.cause = "refused the nexus tool nexus_mail";
    b.say(e);
    CHECK(b.items().back().detail_start == 0);
    CHECK(b.items().back().text == "emma's driver reports: refused the nexus tool nexus_mail. Restart it.");
}

}  // namespace

int main() {
    test_failures_as_v1_tells_them();
    test_claude_tool_lines_are_v1s();
    test_tools_with_no_line();
    test_tool_line_stands_between_the_texts_around_it();
    test_bus_message_opens_a_turn_as_its_own_entry();
    test_queued_bus_message_is_shown_when_its_turn_opens();
    test_bus_message_steered_into_a_turn();
    test_untaken_bus_steer_is_not_shown_twice();
    test_mail_given_again_is_not_shown_twice();
    test_an_entry_says_which_message_it_shows();
    test_nothing_to_show_shows_nothing();
    test_answers_and_the_account_switch_are_marked_and_kept();
    test_compaction();
    test_compaction_as_claude_and_codex_report_it();
    test_compaction_message_round_trip();
    std::printf("transcript entries: %d checks passed\n", g_checks);
    return 0;
}
