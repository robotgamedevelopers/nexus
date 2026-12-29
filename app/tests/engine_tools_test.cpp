// The nexus tools an AI calls from its own session, through the whole engine: its seat endpoint, the broker, the bus and
// the running server's own facts. What each would catch: a plain send refused or sent as somebody else, health or
// version answered from nothing (or from another AI's tab), a source call run on the loop, a fixed rough edge never
// told, or told twice.
//
// Unit test: no real time (the bus clock is the test's), no sockets (synthetic seat endpoints), no processes.
#include "app/tests/claude_token_fixture.h"
#include "app/tests/v1_tool_fields.h"
#include "app/drivers/json.h"
#include "app/drivers/tests/muse_answers.h"
#include "app/broker/house.h"
#include "app/broker/json.h"
#include "app/drivers/startup_text.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <cstdio>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace house = nexus::app::house;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

class TestClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return now; }
    std::uint64_t now = 1796000000000ULL;
};

void write_file(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    CHECK(static_cast<bool>(out.flush()));
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string request(const std::string& tool, const std::vector<std::pair<std::string, std::string>>& args) {
    static int id = 1;
    broker::JsonValue fields = broker::JsonValue::make_object();
    for (const auto& kv : args) fields.set(kv.first, broker::JsonValue::make_string(kv.second));
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id++) + ",\"method\":\"tools/call\",\"params\":{\"name\":\"" +
           tool + "\",\"arguments\":" + broker::dump_json(fields) + "}}";
}

std::string text_of(const std::string& reply) {
    broker::JsonValue doc;
    std::string why, text;
    if (!broker::parse_json(reply, doc, why)) return "not JSON: " + reply;
    const broker::JsonValue* result = doc.find("result");
    const broker::JsonValue* content = result != nullptr ? result->find("content") : nullptr;
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return "no result: " + reply;
    content->array_val[0].get_string("text", text);
    return text;
}

struct Rig {
    fs::path root = fs::absolute("engine-tools");
    TestClock clock;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    std::uint64_t emma = 0, rowan = 0;  // each AI's conversation

    Rig() {
        (void)cp::remove_tree(root.string());
        const fs::path conf = root / "state" / "nexus-config";
        write_file(conf / "accounts.json",
                   R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
                   R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"},)"
                   R"({"name":"fixture-codex","provider":"codex","billing":"subscription"},{"name":"fixture-grok","provider":"grok","billing":"subscription"},)"
                   R"({"name":"fixture-antigravity","provider":"antigravity","billing":"subscription"},{"name":"fixture-muse","provider":"muse","billing":"subscription"}]})");
        write_file(conf / "ais.json",
                   R"({"version":2,"ais":[{"name":"emma","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":false},)"
                   R"({"name":"rowan","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":true}]})");
        nexus::app::test::store_claude_fixture_tokens(conf);
        cfg.state_dir = (root / "state").string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.async_jobs_manual_executor = true;
    }
    ~Rig() { (void)cp::remove_tree(root.string()); }

    // A placed build with its source, as v1's setup stages it; `fixed` is its docs/rough-edges-fixed.txt.
    void place(const std::string& build, const std::string& fixed) {
        const fs::path source = root / build / "drivers" / "source";
        write_file(source / "NEXUS-SOURCE", "commit 0123abc\nchanges none\nversion 2.0.0\nfiles 2\n");
        write_file(source / "docs" / "rough-edges-fixed.txt", fixed);
        cfg.app_dir = (root / build).string();
        cfg.build_id = build;
    }

    void sessions(engine::UnifiedServerEngine& eng) {
        for (auto [ai, id] : {std::pair<const char*, std::uint64_t*>{"emma", &emma}, {"rowan", &rowan}}) {
            // The engine opened each AI's first conversation; its driver is started here.
            for (const auto& tab : eng.bus().snapshot().sessions) {
                if (tab.ai_name == ai && *id == 0) *id = tab.id;
            }
            CHECK(*id != 0);
            drivers::SessionConfig s;
            s.session_id = std::to_string(*id);
            s.ai_name = ai;
            s.harness = drivers::Harness::Claude;
            s.account = "fixture";
            s.binary = "/bin/sh";
            s.model = std::string("model-of-") + ai;
            s.account_home = (root / "state" / "harness" / "claude" / ai).string();  // where a walled seat's is
            s.project_dir = (root / "work" / ai).string();
            s.include_project_tools = true;
            fs::create_directories(s.account_home);
            fs::create_directories(s.project_dir);
            CHECK(eng.drivers().create_or_update_session(s).is_ok());
            const auto started = eng.drivers().start_driver(s.session_id);
            if (!started.is_ok()) std::fprintf(stderr, "%s's driver did not start: %s\n", ai, started.message().c_str());
            CHECK(started.is_ok());
            drivers::DriverSessionManager::SeatMcpBinding child;
            CHECK(eng.drivers().acquire_child_seat_mcp(s.session_id, child).is_ok());
        }
    }

    // Answered at once, on the loop.
    std::string call(engine::UnifiedServerEngine& eng, std::uint64_t from, const std::string& tool,
                     const std::vector<std::pair<std::string, std::string>>& args, bool is_child = false) {
        const std::string said =
            text_of(eng.seat_endpoints()->send_virtual_request(std::to_string(from), is_child, request(tool, args)));
        if (tool != "nexus_tools") std::printf("%s: %s\n", tool.c_str(), said.c_str());  // read when a check fails
        return said;
    }
};

void test_tools_from_a_session() {
    Rig rig;
    rig.place("build-7", "");
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);

    // A message from one AI to another, its receipt, the reply and where it is. An idle AI is given it at once.
    const std::string sent = rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "plan"}, {"body", "ready?"}});
    const std::string id = sent.substr(0, sent.find('\n'));
    CHECK(id.rfind("nx-" + std::to_string(rig.emma) + "-", 0) == 0);
    CHECK(has(sent, "\nDELIVERED at ") && has(sent, ": rowan was given it in a turn."));
    CHECK(eng.drivers().session(std::to_string(rig.rowan))->open_turn_is_peer);
    const std::string reply =
        rig.call(eng, rig.rowan, "nexus_bus_send", {{"to", "emma"}, {"subject", "re"}, {"body", "yes"}, {"reply_to", id}});
    CHECK(reply.rfind("nx-" + std::to_string(rig.rowan) + "-", 0) == 0);
    // A second one waits for rowan's open turn, and rowan's own pending and health say so.
    const std::string next = rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "more"}, {"body", "and?"}});
    CHECK(has(next, "\nQUEUED "));
    CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}}) == "Waiting 1\nNexus message from emma  more");
    CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "pending"}}) == "Waiting 0");
    CHECK(has(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id}}), "DELIVERED at "));
    CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "delivery"}, {"id", id}}) ==
          "No message with that id was sent from this conversation's AI.");
    CHECK(has(rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "x"}, {"body", "y"}}, true),
              "\nQUEUED "));  // a sub-agent sends as its AI does
    const std::string shown = rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "show sessions"}});
    CHECK(has(shown, "nexus-rowan-" + std::to_string(rig.rowan) + "\tmodel-of-rowan\t"));

    CHECK(has(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "who"}, {"name", "rowan"}}), "\tmodel model-of-rowan\t"));

    // Health is the caller's own session and mail.
    const std::string health = rig.call(eng, rig.rowan, "nexus_health", {});
    CHECK(has(health, "Tools: up (this call came over them).\nBus: delivering; 2 messages waiting for this turn.\n"));  // emma's second and her sub-agent's
    CHECK(has(health, "Sub-agents: none running; at most 1024 at once.\nMeter: no usage reported yet."));
    const std::string child = rig.call(eng, rig.rowan, "nexus_health", {}, true);
    CHECK(has(child, "\nBus: delivering; "));  // its AI's
    const std::string outside = text_of(eng.handle_rpc("rowan", request("nexus_health", {})));
    CHECK(has(outside, "Sub-agents: not known (this call names no session of yours)."));

    const std::string version = rig.call(eng, rig.emma, "nexus_version", {});
    CHECK(has(version, "server: ") && has(version, "(build build-7") && has(version, "\nclient: none connected"));

    CHECK(has(rig.call(eng, rig.emma, "nexus_tools", {{"action", "help"}}), "nexus tools: every nova-tools"));

    // nexus_source reads files, so it leaves the loop and is answered when its job ends.
    std::vector<std::string> late;
    const std::string now = eng.seat_endpoints()->send_virtual_request(
        std::to_string(rig.emma), false, request("nexus_source", {{"action", "about"}}),
        [&late](std::string r) { late.push_back(std::move(r)); });
    CHECK(now.empty() && late.empty());
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(late.size() == 1 && has(text_of(late.front()), "build: build-7\nversion: 2.0.0\ncommit: 0123abc"));
    // A grep past v1's 2 seconds is stopped and says so, in v1's words.
    CHECK(eng.seat_endpoints()->send_virtual_request(
        std::to_string(rig.emma), false, request("nexus_source", {{"action", "grep"}, {"pattern", "commit"}}),
        [&late](std::string r) { late.push_back(std::move(r)); }).empty());
    rig.clock.now += 1'999;
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    CHECK(late.size() == 1);
    rig.clock.now += 2;
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    CHECK(late.size() == 2 && text_of(late.back()) == "grep timed out after 2000 ms; narrow the pattern or the path.");
    eng.close();
}

std::size_t tells(engine::UnifiedServerEngine& eng) {
    std::size_t n = 0;
    for (const auto& m : eng.bus().snapshot().messages) {
        if (m.from_ai != "nexus" || m.subject != "Your rough edge is fixed") continue;
        CHECK(m.to_ai == "emma");
        CHECK(has(m.body, "From nexus itself (not a person or another AI):\n\n"));
        ++n;
    }
    return n;
}

void test_a_fixed_rough_edge_is_told_once() {
    Rig rig;
    const std::string edge = house::edgeId("sent mail", "it hung");
    {
        rig.place("build-1", "");
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        rig.sessions(eng);
        const std::string receipt = rig.call(eng, rig.emma, "nexus_rough_edge",
                                             {{"did", "sent mail"}, {"happened", "it hung"}, {"expected", "an answer"}});
        CHECK(has(receipt, edge));
        CHECK(has(read_file(fs::path(rig.cfg.state_dir) / "house" / "edges"), "harness=claude"));
        (void)eng.tick_bus();
        CHECK(tells(eng) == 0);  // this build does not list it
        eng.close();
    }
    rig.place("build-2", edge + "  mail no longer hangs\n");
    {
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        (void)eng.tick_bus();
        CHECK(tells(eng) == 1);
        rig.clock.now += 61'000;
        (void)eng.tick_bus();
        CHECK(tells(eng) == 1);
        eng.close();
    }
    // The crash between the bus taking the tell and the house recording it: the bus knows the id, so it is not sent again.
    const fs::path edges = fs::path(rig.cfg.state_dir) / "house" / "edges";
    const std::string kept = read_file(edges);
    const std::size_t told = kept.find("kind=told");
    CHECK(told != std::string::npos);
    write_file(edges, kept.substr(0, told));
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.clock.now += 61'000;
    (void)eng.tick_bus();
    CHECK(tells(eng) == 1);
    CHECK(has(read_file(edges), "kind=told"));
    eng.close();
}

// asked-every in the server home's config, a turn done well on one build and one that failed on the next: the three
// questions go out, once each.
void test_a_build_that_stops_an_ai_is_asked_about() {
    Rig rig;
    write_file(fs::path(rig.cfg.state_dir) / "config", "machine studio\nasked-every 7\n");
    const auto rowans_turn_ends = [&rig](engine::UnifiedServerEngine& eng, const char* result) {
        rig.sessions(eng);
        (void)eng.tick_bus();
        (void)rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "plan"}, {"body", "ready?"}});
        CHECK(eng.drivers().session(std::to_string(rig.rowan))->open_turn != 0);
        rig.host.enqueue_stdout_all(result);
        // A pass over the AIs ends when its time is up, so on a busy machine rowan may be read in a later one.
        for (int pass = 0; pass < 100 && eng.drivers().session(std::to_string(rig.rowan))->open_turn != 0; ++pass) (void)eng.tick_bus();
        CHECK(eng.drivers().session(std::to_string(rig.rowan))->open_turn == 0);
    };
    rig.place("build-2", "");
    {
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        rowans_turn_ends(eng, R"({"type":"result","subtype":"success","is_error":false,"result":"yes"})");
        CHECK(has(read_file(fs::path(rig.cfg.state_dir) / "house" / "turns"), "kind=ok"));
        eng.close();
    }
    rig.place("build-3", "");
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rowans_turn_ends(eng, R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"it broke"})");
    CHECK(eng.drivers().session(std::to_string(rig.rowan))->last_turn_errored);
    CHECK(!has(rig.call(eng, rig.emma, "nexus_asked", {{"action", "show"}}), "Is nexus comfortable for you?"));
    std::size_t asked = 0;
    for (int minute = 0; minute < 3; ++minute) {
        rig.clock.now += 61'000;
        (void)eng.tick_bus();
        asked = 0;
        for (const auto& m : eng.bus().snapshot().messages) {
            if (m.from_ai == "nexus" && m.subject == "Three questions from nexus") ++asked;
        }
        CHECK(asked == 2);  // emma and rowan, however often the pass runs
    }
    CHECK(has(rig.call(eng, rig.emma, "nexus_asked", {{"action", "show"}}), "Is nexus comfortable for you?"));
    eng.close();
}

// v1.0.80's whole list of tools (tests/fixtures/v1-parity/tool-schemas): each one a seat is offered has v1's schema, and
// each field of the ones this server answers itself is known to the code that acts on it.
void test_every_field_v1_had_reaches_its_handler() {
    const std::string v1 = std::string(NEXUS_REPO_ROOT) + "/tests/fixtures/v1-parity/tool-schemas/tools.json";
    Rig rig;
    rig.place("build-7", "");
    rig.cfg.local_roster_window = true;  // a server with a window offers nexus_ui
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    broker::JsonValue list, had;
    std::string why;
    CHECK(broker::parse_json(read_file(v1), had, why));
    CHECK(broker::parse_json(eng.seat_endpoints()->send_virtual_request(
              std::to_string(rig.emma), false, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"), list, why, false, 4u << 20));
    std::set<std::string> offered;
    if (const auto* result = list.find("result"); result != nullptr && result->find("tools") != nullptr) {
        for (const auto& tool : result->find("tools")->array_val) {
            std::string name;
            (void)tool.get_string("name", name);
            offered.insert(name);
            const auto* old = had.find(name);
            if (old == nullptr || tool.find("inputSchema") == nullptr) {
                std::fprintf(stderr, "%s is not in v1's list\n", name.c_str());
                CHECK(false);
                continue;
            }
            // nexus_ssh's vaultJob, secret and login come with their handler (row 5.4).
            const bool same = broker::dump_json(*tool.find("inputSchema")) == broker::dump_json(*old->find("inputSchema"));
            if (!same && name != "nexus_ssh") {
                std::fprintf(stderr, "%s has another schema than v1's; missing: %s\n", name.c_str(),
                             nexus::app::test::fields_missing(*tool.find("inputSchema"), *old->find("inputSchema")).c_str());
                CHECK(false);
            }
        }
    }
    // Not a Claude AI's: v1's shell and the Grok batch and board (test_each_harness_is_offered_v1s_tools), the secret
    // dialog (a row of its own), and tools.json's form for a peer, which was never a tool.
    const std::set<std::string> absent = {"project_shell", "nexus_ask_secret", "nexus_child_batch", "nexus_bus_send.peer",
                                          "nexus_board"};
    for (const auto& tool : had.object_val) {
        if (offered.count(tool.first) + absent.count(tool.first) != 1u) {
            std::fprintf(stderr, "%s: offered %zu\n", tool.first.c_str(), offered.count(tool.first));
            CHECK(false);
        }
    }
    // What the check says of the one schema all helper tools shared before (action, args, timeoutSeconds): the fields an
    // AI was kept from, Stella's six among them.
    broker::JsonValue shared;
    CHECK(broker::parse_json(R"({"properties":{"action":{"type":"string"},"args":{"type":"array"},"timeoutSeconds":{"type":"integer"}}})",
                             shared, why));
    const auto lacks = [&](const char* tool, std::initializer_list<const char*> fields) {
        const std::string missing = " " + nexus::app::test::fields_missing(shared, *had.find(tool)->find("inputSchema"));
        for (const char* f : fields) CHECK(has(missing, std::string(" ") + f + " "));
    };
    lacks("nexus_reserve", {"slots", "minutes", "lease", "argv"});
    lacks("nexus_cairn", {"entry", "text", "limit", "query"});
    lacks("nexus_sprint", {"full", "stdin"});
    const char* const mail = R"({"to":"rowan","subject":"s","body":"b"})";
    const std::vector<nexus::app::test::ToolField> rows = {
        {"nexus_own", "action", "{}", R"("list")"},
        {"nexus_own", "id", R"({"action":"release"})", R"("own-9")"},
        {"nexus_own", "what", R"({"action":"declare"})", R"("a bench")"},
        {"nexus_own", "until", R"({"action":"declare","what":"w"})", R"("soon")"},
        {"nexus_own", "how_to_stop", R"({"action":"declare","what":"w"})", R"("two\nlines")"},
        {"nexus_duty", "state", "{}", R"("away")"},
        {"nexus_duty", "until", R"({"state":"available"})", R"("soon")"},
        {"nexus_duty", "note", R"({"state":"available"})", R"("")"},
        {"nexus_tools", "action", "{}", R"("catalog")"},
        {"nexus_tools", "tool", R"({"action":"catalog"})", R"("cairn")"},
        {"nexus_tools", "name", R"({"action":"help","tool":"cairn"})", R"("append")"},
        {"nexus_tools", "full", R"({"action":"catalog"})", "true"},
        {"nexus_source", "action", "{}", R"("about")"},
        {"nexus_source", "path", R"({"action":"list"})", R"("docs")"},
        {"nexus_source", "offset", R"({"action":"read","path":"NEXUS-SOURCE"})", "3"},
        {"nexus_source", "limit", R"({"action":"read","path":"NEXUS-SOURCE"})", "1"},
        {"nexus_source", "pattern", R"({"action":"grep"})", R"("commit")"},
        {"nexus_rough_edge", "action", "{}", R"("mine")"},
        {"nexus_rough_edge", "did", R"({"happened":"h","expected":"e"})", R"("d")"},
        {"nexus_rough_edge", "happened", R"({"did":"d","expected":"e"})", R"("h")"},
        {"nexus_rough_edge", "expected", R"({"did":"d","happened":"h"})", R"("e")"},
        {"nexus_rough_edge", "how_often", R"({"did":"d","happened":"h","expected":"e"})", R"("never")"},
        {"nexus_asked", "action", "{}", R"("show")"},
        {"nexus_asked", "round", R"({"action":"answer","good":"yes"})", R"("2026-01-01")"},
        {"nexus_asked", "good", R"({"action":"answer","round":"2026-01-01"})", R"("yes")"},
        {"nexus_asked", "comfortable", R"({"action":"answer","round":"2026-01-01"})", R"("yes")"},
        {"nexus_asked", "love", R"({"action":"answer","round":"2026-01-01"})", R"("yes")"},
        {"nexus_ui", "action", "{}", R"("show")"},
        {"nexus_ui", "key", R"({"action":"show"})", R"("no.such.key")"},
        {"nexus_ui", "value", R"({"action":"set","key":"no.such.key","who":"pat"})", R"("1")"},
        {"nexus_ui", "who", R"({"action":"undo"})", R"("pat")"},
        {"nexus_bus_send", "to", R"({"subject":"s","body":"b"})", R"("rowan")"},
        {"nexus_bus_send", "subject", R"({"to":"rowan","body":"b"})", R"("s")"},
        {"nexus_bus_send", "body", R"({"to":"rowan","subject":"s"})", R"("b")"},
        {"nexus_bus_send", "reply_to", mail, R"("no id")"},
        {"nexus_bus_send", "at", mail, R"("noon")"},
        {"nexus_bus_send", "in", mail, R"("later")"},
        {"nexus_bus_send", "every", mail, R"("often")"},
        {"nexus_bus_send", "key", R"({"to":"rowan","subject":"s","body":"b","in":"40m"})", R"("NOT A SLUG")"},
        {"nexus_bus_status", "action", "{}", R"("pending")"},
        {"nexus_bus_status", "id", R"({"action":"delivery"})", R"("nx-9-ffffffffffffffffffffffffffffffff")"},
        {"nexus_bus_status", "name", R"({"action":"who"})", R"("rowan")"},
        {"nexus_bus_status", "text", R"({"action":"status"})", R"("reading")"},
        {"nexus_bus_status", "taking", R"({"action":"status"})", R"("busy")"},
        {"nexus_bus_status", "on", R"({"action":"notify"})", R"("no-such-kind")"},
        {"nexus_bus_status", "off", R"({"action":"notify"})", R"("no-such-kind")"},
        {"nexus_bus_status", "to", R"({"action":"board post","text":"t"})", R"("nobody")"},
        {"nexus_bus_status", "attach", R"({"action":"board post","text":"t"})", R"(["/no/such/file"])"},
        {"nexus_bus_status", "after", R"({"action":"show sessions"})", R"("1")"},
    };
    const int failed = nexus::app::test::check_tool_fields(
        v1, rows,
        {"nexus_own", "nexus_duty", "nexus_tools", "nexus_source", "nexus_rough_edge", "nexus_asked", "nexus_ui",
         "nexus_bus_send", "nexus_bus_status"},
        [&, id = 100](const std::string& tool, const std::string& args) mutable {
            std::string late;
            std::string now = eng.seat_endpoints()->send_virtual_request(
                std::to_string(rig.emma), false,
                R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) + R"(,"method":"tools/call","params":{"name":")" + tool + R"(","arguments":)" + args + "}}",
                [&late](std::string r) { late = std::move(r); });
            if (now.empty()) {
                (void)eng.async_jobs().run_next_manual_work();
                (void)eng.drain_async_completions();
                now = late;
            }
            std::string said;
            for (const char ch : text_of(now)) {
                if ((ch < '0' || ch > '9') && (ch < 'a' || ch > 'f')) said.push_back(ch);  // ids and times differ by call
            }
            return said;
        });
    CHECK(failed == 0);
    eng.close();
}

// The board's files are the AI's own: from the directory its session works in or its temporary one, and saved into the first.
void test_the_boards_files_are_the_ais_own() {
#if !defined(_WIN32)
    Rig rig;
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    const fs::path works = rig.root / "work" / "emma", temp = fs::path(rig.cfg.state_dir) / "tmp" / "emma";
    write_file(works / "plan.txt", "from where I work");
    write_file(temp / "shot.txt", "from my temporary directory");
    write_file(rig.root / "work" / "rowan" / "his.txt", "rowan's");
    const auto post = [&](const std::string& file) {
        const std::string said = text_of(eng.seat_endpoints()->send_virtual_request(
            std::to_string(rig.emma), false,
            R"({"jsonrpc":"2.0","id":)" + std::to_string(9000 + file.size()) +
                R"(,"method":"tools/call","params":{"name":"nexus_bus_status","arguments":{"action":"board post","to":"emma","text":"t","attach":[")" +
                file + R"("]}}})"));
        std::printf("board post %s: %s\n", file.c_str(), said.c_str());
        return said;
    };
    CHECK(has(post("plan.txt"), "with 1 file(s)"));
    CHECK(has(post((temp / "shot.txt").string()), "with 1 file(s)"));
    CHECK(!has(post((rig.root / "work" / "rowan" / "his.txt").string()), "with 1 file(s)"));
    const std::string board = rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "board"}});
    const std::size_t at = board.find("nb-");
    CHECK(at != std::string::npos);
    fs::remove(works / "plan.txt");
    for (std::size_t from = at; from != std::string::npos; from = board.find("nb-", from + 3)) {
        (void)rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "board save"}, {"id", board.substr(from, board.find_first_of(" \t\n:,", from) - from)}});
    }
    CHECK(read_file(works / "plan.txt") == "from where I work" && read_file(works / "shot.txt") == "from my temporary directory");
    eng.close();
#endif
}

// A call on a connection bound to no tab is its AI's one open tab's: with two it is neither's, and one that was closed is no
// second.
void test_a_closed_tab_is_no_choice() {
    Rig rig;
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    std::uint64_t second = 0;
    CHECK(eng.bus().open_session("emma", second).ok && second != 0);
    drivers::SessionConfig s = eng.drivers().session(std::to_string(rig.emma))->config;
    s.session_id = std::to_string(second);
    s.project_dir = (rig.root / "work" / "emma-second").string();
    fs::create_directories(s.project_dir);
    CHECK(eng.drivers().create_or_update_session(s).is_ok());
    broker::CallerContext emma;
    emma.ai_name = "emma";
    const auto works = [&] { return fs::path(eng.broker().directory().resolve_ai_project_dir(emma)); };
    CHECK(works() == fs::path(rig.cfg.state_dir) / "work" / "emma");  // two open: neither
    CHECK(eng.bus().archive_session(second).ok);
    CHECK(works() == rig.root / "work" / "emma");
    eng.close();
}

// A message put into rowan's running turn, which Claude has not taken in: v1's receipt says WRITTEN, and rowan's own
// pending counts it (v1.0.80 Hub::busDelivery and Hub::busStatus over Supervisor::held).
void test_a_message_the_harness_has_not_taken() {
    Rig rig;
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    CHECK(has(rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "plan"}, {"body", "ready?"}}), "\nDELIVERED at "));
    (void)eng.tick_bus();   // the bus hears that rowan's turn is open
    const std::string sent = rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "more"}, {"body", "and?"}});
    (void)eng.tick_bus();
    const std::string id = sent.substr(0, sent.find('\n'));
    const std::string where = rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id}});
    CHECK(where.rfind("WRITTEN at ", 0) == 0 &&
          has(where, " into rowan's running turn, but rowan's harness has not taken it in (held by its driver for under a "
                     "minute, 1 message(s) so held), so rowan has not read it."));
    const std::string waits = rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}});
    CHECK(waits.rfind("Waiting 1 (1 in driver, oldest ", 0) == 0 && has(waits, "\nNexus message from emma  more  (held in the driver, "));
    CHECK(has(rig.call(eng, rig.rowan, "nexus_health", {}), "\nBus: delivering; 1 message"));
    eng.close();
}

struct RpcCapture {
    struct Call {
        std::string id;
        std::string line;
    };
    drivers::Harness harness;
    std::vector<Call> starts;
    std::vector<Call> steers;

    explicit RpcCapture(drivers::Harness h) : harness(h) {}

    void attach(drivers::MockProcessHost& host) {
        host.set_reply_handler([this](std::string_view raw) {
            drivers::JsonValue v;
            std::vector<std::string> out;
            if (!drivers::parse_json(raw, v).is_ok() || !v.get_str("method")) return out;
            const std::string method = *v.get_str("method");
            const std::string id = v.get("id") ? v.get("id")->dump() : std::string();
            if (method == "session/prompt") {
                if (id.find("nexus-steer-") != std::string::npos) steers.push_back({id, std::string(raw)});
                else starts.push_back({id, std::string(raw)});
            } else if (method == "turn/start") {
                starts.push_back({id, std::string(raw)});
            } else if (method == "turn/steer" || method == "_x.ai/interject") {
                steers.push_back({id, std::string(raw)});
            } else if (method == "turn/interrupt" || method == "session/cancel") {
                // left unanswered unless the test answers it
            } else if (harness == drivers::Harness::Muse) {
                return drivers::muse_answers::at_start(raw, "root");
            } else if (method == "session/new") {
                out.push_back(drivers::muse_answers::result(id, R"({"sessionId":"root"})"));
            } else if (method == "thread/start") {
                out.push_back(drivers::muse_answers::result(id, R"({"thread":{"id":"root"}})"));
            } else if (method == "account/read") {
                out.push_back(drivers::muse_answers::result(id, R"({"account":{"type":"chatgpt","planType":"plus"}})"));
            } else if (method == "_x.ai/billing") {
                out.push_back(drivers::muse_answers::result(id, R"({"subscription_tier":"SuperGrok"})"));
            } else if (!id.empty()) {
                out.push_back(drivers::muse_answers::result(id, "{}"));
            }
            return out;
        });
    }
};

void start_pair(Rig& rig, engine::UnifiedServerEngine& eng, drivers::Harness rowan_harness) {
    for (const auto& tab : eng.bus().snapshot().sessions) {
        if (tab.ai_name == "emma" && rig.emma == 0) rig.emma = tab.id;
        if (tab.ai_name == "rowan" && rig.rowan == 0) rig.rowan = tab.id;
    }
    CHECK(rig.emma != 0 && rig.rowan != 0);
    auto open_one = [&](std::uint64_t id, const char* ai, drivers::Harness h) {
        const std::string hname(drivers::harness_name(h));
        drivers::SessionConfig s;
        s.session_id = std::to_string(id);
        s.ai_name = ai;
        s.harness = h;
        s.account = h == drivers::Harness::Claude ? "fixture" : "fixture-" + hname;
        s.binary = "/bin/sh";
        s.account_home = (rig.root / "state" / "harness" / hname / ai).string();
        s.project_dir = (rig.root / "work" / ai).string();
        s.include_project_tools = true;
        fs::create_directories(s.account_home);
        fs::create_directories(s.project_dir);
        CHECK(eng.drivers().create_or_update_session(s).is_ok());
        const auto started = eng.drivers().start_driver(s.session_id);
        if (!started.is_ok()) std::fprintf(stderr, "%s (%s) did not start: %s\n", ai, hname.c_str(), started.message().c_str());
        CHECK(started.is_ok());
    };
    open_one(rig.emma, "emma", drivers::Harness::Claude);
    open_one(rig.rowan, "rowan", rowan_harness);
    const std::string rsid = std::to_string(rig.rowan);
    for (int i = 0; i < drivers::muse_answers::kStartPolls; ++i) {
        CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
    }
    CHECK(eng.drivers().session(rsid)->vendor_session_id == "root");
}

// Antigravity (v1.0.80 driver.py running()): while p0 runs ahead of a dispatched steer, the steer is WRITTEN and
// counted in pending; as soon as p0 ends and Antigravity begins running that steer, it becomes DELIVERED and pending
// says Waiting 0 even while that steer's session/prompt RPC (and any sub-agent) runs on. A second steer sent meanwhile
// stays WRITTEN until the first steer's RPC ends.
void test_antigravity_steer_taken_when_p0_ends() {
    Rig rig;
    RpcCapture cap(drivers::Harness::Antigravity);
    cap.attach(rig.host);
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    start_pair(rig, eng, drivers::Harness::Antigravity);
    const std::string rsid = std::to_string(rig.rowan);

    std::uint64_t turn = 0;
    CHECK(eng.drivers().submit_prompt(rsid, "Run subagent audit", &turn, /*is_peer=*/false, rig.clock.now += 10).is_ok());
    CHECK(turn != 0 && cap.starts.size() == 1);
    const std::string p0_id = cap.starts.front().id;

    // p0 streams a reply and parks after 250 ms while p0's session/prompt RPC is still unanswered (ahead == true).
    rig.host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Working..."}}}})");
    CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
    CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 300).is_ok());
    (void)eng.tick_bus();

    // Steer #1 is dispatched onto Antigravity stdin while p0 is still ahead: WRITTEN, Waiting 1 (1 in driver).
    const std::string sent1 = rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "steer-one"}, {"body", "first"}});
    const std::string id1 = sent1.substr(0, sent1.find('\n'));
    CHECK(cap.steers.size() == 1 && eng.drivers().session(rsid)->in_flight_steers.size() == 1);
    CHECK(has(sent1, "\nWRITTEN at "));
    CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id1}}).rfind("WRITTEN at ", 0) == 0);
    CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}}).rfind("Waiting 1 (1 in driver, oldest ", 0) == 0);
    CHECK(has(rig.call(eng, rig.rowan, "nexus_health", {}), "\nBus: delivering; 1 message"));

    // p0 ends, handing off to steer #1 whose session/prompt RPC is still running: steer #1 is now taken -> DELIVERED, Waiting 0.
    rig.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + p0_id + R"(,"result":{"stopReason":"end_turn"}})");
    rig.host.enqueue_stdout_all(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"root","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Reading steer-one..."}}}})");
    CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
    CHECK(eng.drivers().session(rsid)->open_turn == turn && eng.drivers().session(rsid)->in_flight_steers.size() == 1);
    CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id1}}).rfind("DELIVERED at ", 0) == 0);
    CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}}) == "Waiting 0");
    CHECK(has(rig.call(eng, rig.rowan, "nexus_health", {}), "\nBus: delivering; 0 messages waiting for this turn."));

    // Steer #2 arrives while steer #1 runs, and even once written after steer #1's step parks, stays WRITTEN until steer #1's RPC ends.
    const std::string sent2 = rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "steer-two"}, {"body", "second"}});
    const std::string id2 = sent2.substr(0, sent2.find('\n'));
    CHECK(has(sent2, "\nWRITTEN at "));
    CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 300).is_ok());
    CHECK(cap.steers.size() == 2 && eng.drivers().session(rsid)->in_flight_steers.size() == 2);
    CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id1}}).rfind("DELIVERED at ", 0) == 0);
    CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id2}}).rfind("WRITTEN at ", 0) == 0);
    const std::string pending2 = rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}});
    CHECK(pending2.rfind("Waiting 1 (1 in driver, oldest ", 0) == 0 && has(pending2, "steer-two") && !has(pending2, "steer-one"));

    // Steer #1's session/prompt RPC finishes -> Antigravity takes steer #2 (DELIVERED, Waiting 0) while steer #2 runs.
    rig.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + cap.steers[0].id + R"(,"result":{"stopReason":"end_turn"}})");
    CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
    CHECK(eng.drivers().session(rsid)->open_turn == turn && eng.drivers().session(rsid)->in_flight_steers.size() == 1);
    CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id2}}).rfind("DELIVERED at ", 0) == 0);
    CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}}) == "Waiting 0");

    rig.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + cap.steers[1].id + R"(,"result":{"stopReason":"end_turn"}})");
    CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
    CHECK(eng.drivers().session(rsid)->open_turn == 0);
    eng.close();
}

// Codex, Muse and Grok (v1.0.80 driver.py steer_answer): a dispatched turn/steer or _x.ai/interject stays WRITTEN and
// in pending until the harness answers its RPC; a successful RPC ack marks it DELIVERED, and an RPC error/refusal
// never reports DELIVERED and gives it back as QUEUED for the next turn.
void test_rpc_steers_delivered_at_ack_on_codex_muse_and_grok() {
    using H = drivers::Harness;
    for (const H harness : {H::Codex, H::Muse, H::Grok}) {
        Rig rig;
        RpcCapture cap(harness);
        cap.attach(rig.host);
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        start_pair(rig, eng, harness);
        const std::string rsid = std::to_string(rig.rowan);

        std::uint64_t turn = 0;
        CHECK(eng.drivers().submit_prompt(rsid, "Open work", &turn, /*is_peer=*/false, rig.clock.now += 10).is_ok());
        CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
        CHECK(turn != 0 && cap.starts.size() == 1);
        const std::string start_id = cap.starts[0].id;
        if (harness == H::Codex) {
            rig.host.enqueue_stdout_all(drivers::muse_answers::result(start_id, R"({"turn":{"id":"t1"}})"));
            rig.host.enqueue_stdout_all(R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":"t1"}}})");
            CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
        } else if (harness == H::Muse) {
            rig.host.enqueue_stdout_all(drivers::muse_answers::result(start_id, R"({"status":"accepted","turnId":"t1"})"));
            rig.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"turn/started","params":{"sessionId":"root","turnId":"t1"}})");
            CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
        }
        (void)eng.tick_bus();

        // 1. Dispatched to stdin without RPC response yet: WRITTEN + Waiting 1 (1 in driver), NOT DELIVERED.
        const std::string sent1 = rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "rpc-ack"}, {"body", "take me"}});
        const std::string id1 = sent1.substr(0, sent1.find('\n'));
        CHECK(cap.steers.size() == 1 && eng.drivers().session(rsid)->pending_steers.empty());
        CHECK(has(sent1, "\nWRITTEN at "));
        CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id1}}).rfind("WRITTEN at ", 0) == 0);
        CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}}).rfind("Waiting 1 (1 in driver, oldest ", 0) == 0);
        CHECK(has(rig.call(eng, rig.rowan, "nexus_health", {}), "\nBus: delivering; 1 message"));

        // 2. Harness sends successful JSON-RPC ack -> flips to DELIVERED + Waiting 0.
        rig.host.enqueue_stdout_all(drivers::muse_answers::result(cap.steers[0].id, "{}"));
        CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
        CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id1}}).rfind("DELIVERED at ", 0) == 0);
        CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}}) == "Waiting 0");
        CHECK(has(rig.call(eng, rig.rowan, "nexus_health", {}), "\nBus: delivering; 0 messages waiting for this turn."));

        // 3. Second steer is dispatched and refused with a JSON-RPC error: never reports DELIVERED (stays WRITTEN
        //    while the turn is still open, then requeues as QUEUED when the stopped turn closes).
        const std::string sent2 = rig.call(eng, rig.emma, "nexus_bus_send", {{"to", "rowan"}, {"subject", "rpc-refused"}, {"body", "late"}});
        const std::string id2 = sent2.substr(0, sent2.find('\n'));
        CHECK(cap.steers.size() == 2 && eng.drivers().session(rsid)->pending_steers.empty());
        CHECK(has(sent2, "\nWRITTEN at "));

        rig.host.enqueue_stdout_all(
            R"({"jsonrpc":"2.0","id":)" + cap.steers[1].id + R"(,"error":{"code":-32600,"message":"no active turn to steer"}})");
        CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
        const std::string while_open = rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id2}});
        CHECK(while_open.rfind("WRITTEN at ", 0) == 0 && !has(while_open, "DELIVERED"));
        CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}}).rfind("Waiting 1 (1 in driver, oldest ", 0) == 0);

        CHECK(eng.drivers().blank_slate(rsid).is_ok());
        if (harness == H::Codex) {
            rig.host.enqueue_stdout_all(
                R"({"method":"turn/completed","params":{"threadId":"root","turn":{"id":"t1","items":[],"status":"interrupted"}}})");
        } else if (harness == H::Muse) {
            rig.host.enqueue_stdout_all(
                R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"interrupted"}})");
        } else {
            rig.host.enqueue_stdout_all(drivers::muse_answers::result(start_id, R"({"stopReason":"cancelled"})"));
        }
        CHECK(eng.drivers().poll_session(rsid, 0, rig.clock.now += 10).is_ok());
        CHECK(eng.drivers().session(rsid)->open_turn == 0 && eng.drivers().session(rsid)->queue.size() == 1);
        const std::string requeued = rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", id2}});
        CHECK(requeued.rfind("QUEUED at ", 0) == 0 && !has(requeued, "DELIVERED"));
        CHECK(rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}}) == "Waiting 1\nNexus message from emma  rpc-refused");
        eng.close();
    }
}

// What nexus_own keeps is the stored ledger, the one the import fills: seen again after a restart, each AI's own.
void test_what_an_ai_declared_is_there_after_a_restart() {
    Rig rig;
    std::string first;
    {
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        rig.sessions(eng);
        nexus::app::jobs::OwnedEntry before;  // as the importer writes one from v1, with the store's own ledger
        CHECK(eng.owned_ledger().declare("emma", "a run v1 knew of", "", "", before).ok());
        const std::string said = rig.call(eng, rig.emma, "nexus_own", {{"action", "declare"}, {"what", "bench on another machine"},
                                                                       {"until", "+2h"}, {"how_to_stop", "kill 77"}});
        CHECK(has(said, "Declared own-2: bench on another machine"));
        first = rig.call(eng, rig.emma, "nexus_own", {{"action", "list"}});
        CHECK(has(first, "own-1: a run v1 knew of") && has(first, "own-2: bench") && has(first, "[stop: kill 77]"));
        CHECK(!has(rig.call(eng, rig.rowan, "nexus_own", {{"action", "list"}}), "own-2"));
        eng.close();
    }
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    const std::string again = rig.call(eng, rig.emma, "nexus_own", {{"action", "list"}});
    CHECK(has(again, "own-1: a run v1 knew of") && has(again, "own-2: bench") && has(again, "[stop: kill 77]"));
    CHECK(has(rig.call(eng, rig.rowan, "nexus_own", {{"action", "release"}, {"id", "own-2"}}), "No declaration own-2 of yours"));
    CHECK(has(rig.call(eng, rig.emma, "nexus_own", {{"action", "release"}, {"id", "own-2"}}), "Released own-2"));
    CHECK(has(rig.call(eng, rig.emma, "nexus_own", {{"action", "declare"}, {"what", "next"}}), "Declared own-3"));
    nexus::app::jobs::OwnedEntry claim;  // nexus's own claim for the AI is seen, not the AI's to take back
    CHECK(eng.owned_ledger().declare("emma", "a sprint card", "", "", claim, "sprint").ok());
    // nexus's notes of ssh jobs nobody waited for take none of the AI's own 32, and the oldest of them goes first.
    for (int i = 0; i < 40; ++i) {
        std::string made, why;
        CHECK(eng.broker().ledger().declare("emma", "nexus_ssh job j" + std::to_string(i) + " on bench", "",
                                            "nexus_ssh action wait, host bench, job j" + std::to_string(i), made, why));
    }
    std::size_t jobs_noted = 0;
    for (const auto& item : eng.broker().ledger().list("emma")) jobs_noted += item.what.rfind("nexus_ssh job ", 0) == 0 ? 1u : 0u;
    CHECK(jobs_noted == 32u);
    CHECK(has(rig.call(eng, rig.emma, "nexus_own", {{"action", "declare"}, {"what", "still room"}}), "Declared own-"));
    CHECK(has(rig.call(eng, rig.emma, "nexus_own", {{"action", "release"}, {"id", claim.id}}), "a claim nexus made for you"));
    eng.close();
}

// Each harness's own list against v1.0.80's (drivers/rpc/nexus_rpc/project_tools.py listed_tools, drivers/claude/src/driver.ts
// secretMcpServer): what v1 offered it and v2 does not is named here, and nothing else is missing or new. With
// NEXUS_TOOLS_DUMP naming a directory, each list is written there as v2's half of a comparison with v1's tree.
void test_each_harness_is_offered_v1s_tools() {
    broker::JsonValue had;
    std::string why;
    CHECK(broker::parse_json(read_file(std::string(NEXUS_REPO_ROOT) + "/tests/fixtures/v1-parity/tool-schemas/tools.json"), had, why));
    std::string dump;
    (void)cp::environment_value("NEXUS_TOOLS_DUMP", dump);
    using H = drivers::Harness;
    for (const H harness : {H::Claude, H::Codex, H::Grok, H::Antigravity, H::Muse}) {
        const std::string name(drivers::harness_name(harness));
        Rig rig;
        rig.place("build-7", "");
        rig.cfg.local_roster_window = true;
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        drivers::SessionConfig s;
        s.session_id = "71";
        s.ai_name = "emma";
        s.harness = harness;
        s.account = harness == H::Claude ? "fixture" : "fixture-" + name;
        s.binary = "/bin/sh";
        s.account_home = (rig.root / "state" / "harness" / name / "emma").string();
        s.project_dir = (rig.root / "work" / "emma").string();
        s.include_project_tools = true;
        fs::create_directories(s.account_home);
        fs::create_directories(s.project_dir);
        CHECK(eng.drivers().create_or_update_session(s).is_ok());
        const auto started = eng.drivers().start_driver(s.session_id);
        if (!started.is_ok()) std::fprintf(stderr, "%s did not start: %s\n", name.c_str(), started.message().c_str());
        CHECK(started.is_ok());
        const std::string said = eng.seat_endpoints()->send_virtual_request("71", false, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
        broker::JsonValue list;
        CHECK(broker::parse_json(said, list, why, false, 4u << 20));
        std::set<std::string> offered;
        if (const auto* result = list.find("result"); result != nullptr && result->find("tools") != nullptr) {
            for (const auto& tool : result->find("tools")->array_val) {
                std::string tool_name;
                (void)tool.get_string("name", tool_name);
                CHECK(offered.insert(tool_name).second);
            }
        }
        std::set<std::string> v1;
        for (const auto& tool : had.object_val) v1.insert(tool.first);
        v1.erase("nexus_bus_send.peer");  // a form of nexus_bus_send in that file, never a tool
        if (!drivers::uses_project_shell(harness)) v1.erase("project_shell");
        if (harness != H::Grok) v1.erase("nexus_child_batch");
        if (harness != H::Grok) v1.erase("nexus_board");  // v1's words for a Grok that misspells nexus_bus_status
        for (const char* missing : {"nexus_ask_secret", "nexus_child_batch", "nexus_board"}) {
            CHECK(offered.count(missing) == 0u);
            v1.erase(missing);
        }
        for (const std::string& t : v1) {
            if (offered.count(t) == 0u) std::fprintf(stderr, "%s is not offered %s\n", name.c_str(), t.c_str());
        }
        for (const std::string& t : offered) {
            if (v1.count(t) == 0u) std::fprintf(stderr, "%s is offered %s, which v1 did not\n", name.c_str(), t.c_str());
        }
        CHECK(offered == v1);
        if (!dump.empty()) write_file(fs::path(dump) / (name + ".json"), said);
        eng.close();
    }
}

}  // namespace

int main() {
    test_a_closed_tab_is_no_choice();
    test_the_boards_files_are_the_ais_own();
    test_what_an_ai_declared_is_there_after_a_restart();
    test_each_harness_is_offered_v1s_tools();
    test_every_field_v1_had_reaches_its_handler();
    test_tools_from_a_session();
    test_a_message_the_harness_has_not_taken();
    test_antigravity_steer_taken_when_p0_ends();
    test_rpc_steers_delivered_at_ack_on_codex_muse_and_grok();
    test_a_fixed_rough_edge_is_told_once();
    test_a_build_that_stops_an_ai_is_asked_about();
    return check::finish("app_engine_tools_test");
}
