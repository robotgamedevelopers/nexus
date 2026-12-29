// The nexus tools an AI calls from its own session, through the whole engine: its seat endpoint, the broker, the bus and
// the running server's own facts. What each would catch: a plain send refused or sent as somebody else, health or
// version answered from nothing (or from another AI's tab), a source call run on the loop, a fixed rough edge never
// told, or told twice.
//
// Unit test: no real time (the bus clock is the test's), no sockets (synthetic seat endpoints), no processes.
#include "app/sync/prompt_outbox.h"
#include "app/tests/claude_token_fixture.h"
#include "app/tests/v1_tool_fields.h"
#include "app/broker/house.h"
#include "app/broker/json.h"
#include "app/drivers/startup_text.h"
#include "app/engine/engine.h"
#include "app/engine/secret_service.h"
#include "core/platform/platform.h"
#include "app/store/fs.h"
#include "tests/check.h"
#include "../../core/tests/cases.h"

#include <cstdint>
#include <cstdio>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <map>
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
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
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
                   R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
        nexus::app::test::store_claude_fixture_tokens(conf);
        cfg.state_dir = (root / "state").string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.store_fs_override = &disk;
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
    // A shell Claude runs in the background is a program, not a sub-agent (v1 driver.ts:887-891).
    rig.host.enqueue_stdout_all(
        R"({"type":"system","subtype":"task_started","task_type":"local_bash","task_id":"b1","is_backgrounded":true,"description":"make"})");
    CHECK(eng.drivers().poll_session(std::to_string(rig.rowan), 0, rig.clock.now).is_ok());
    CHECK(has(rig.call(eng, rig.rowan, "nexus_health", {}),
              "Sub-agents: none running, and 1 background program; at most 1024 at once.\nMeter: "));
    const std::string child = rig.call(eng, rig.rowan, "nexus_health", {}, true);
    CHECK(has(child, "\nBus: delivering; "));  // its AI's
    const std::string outside = text_of(eng.handle_rpc("rowan", request("nexus_health", {})));
    CHECK(has(outside, "Sub-agents: not known (this call names no session of yours)."));

    const std::string version = rig.call(eng, rig.emma, "nexus_version", {});
    CHECK(has(version, "server: ") && has(version, "(build build-7") && has(version, "\nclient: none connected"));
    for (const bool tells : {true, false}) {  // a window of this build, and one from before a window told its version
        nexus::app::sync::MemoryChannelPair link;
        CHECK(eng.start_sync_channel(link.server_side()).ok());
        nexus::app::sync::WindowOptions options;
        options.client_id = tells ? "win-new" : "win-old";
        if (tells) options.app_version = "2.0.1";
        else options.version.wire_minor = 3;
        nexus::app::sync::WindowSync window(link.window_side(), options);
        for (int i = 0; i < 8; ++i) {
            CHECK(window.tick().is_ok());
            eng.pump_sync();
        }
        const std::string said = rig.call(eng, rig.emma, "nexus_version", {});
        CHECK(said.substr(said.find('\n')) == (tells ? "\nclient: 2.0.1 (win-new)" : "\nclient: version not reported (win-old)"));
        eng.stop_sync_channel();
    }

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

// v1 tools/secrets/mcp.go names: the AI's own secrets by name, never a value, never another AI's, and never the login or
// the keys that lie beside them; an empty vault reads as empty.
void test_an_ai_is_told_the_names_of_its_own_secrets() {
    Rig rig;
    rig.place("build-7", "");
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    const auto names = [&](std::uint64_t from) { return rig.call(eng, from, "nexus_secrets", {{"action", "names"}}); };
    CHECK(names(rig.emma).rfind("None. The vault this session reads, AI emma's, holds no secret.", 0) == 0);
    for (const char* name : {"FIRST_KEY", "SECOND_KEY"}) {
        nexus::app::signin::PrivateAction set;
        set.kind = nexus::app::signin::PrivateActionKind::VaultSet;
        set.session = rig.emma;
        set.ai = "emma";
        set.account = "fixture";
        set.name = name;
        set.secret = nexus::app::signin::SecretValue("a-made-up-value");
        nexus::app::signin::SecretValue reply;
        CHECK(eng.secrets()->vault_page(set, reply).empty());
    }
    CHECK(names(rig.emma) == "FIRST_KEY\nSECOND_KEY");
    CHECK(names(rig.rowan).rfind("None. The vault this session reads, AI rowan's, holds no secret.", 0) == 0);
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
            // {default} stands for the tool's own bound in that file, and v1 never published it (served.py).
            std::string shape = broker::dump_json(*old->find("inputSchema"));
            if (const auto at = shape.find("{default}"); at != std::string::npos) shape.replace(at, 9, "10800");
            const bool same = broker::dump_json(*tool.find("inputSchema")) == shape;
            CHECK(!has(broker::dump_json(tool), "{default}"));
            if (!same && name != "nexus_ssh") {
                std::fprintf(stderr, "%s has another schema than v1's; missing: %s\n", name.c_str(),
                             nexus::app::test::fields_missing(*tool.find("inputSchema"), *old->find("inputSchema")).c_str());
                CHECK(false);
            }
        }
    }
    // Not a Claude AI's: v1's shell and the Grok batch and board (test_each_harness_is_offered_v1s_tools), and
    // tools.json's form for a peer, which was never a tool.
    const std::set<std::string> absent = {"project_shell", "nexus_child_batch", "nexus_bus_send.peer",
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
        CHECK(has(said, "Declared own-2: bench on another machine. It stays on your ledger, across restarts, until you release it "
                        "(nexus_own release own-2); at "));
        CHECK(has(said, " your next turn asks you about it."));
        CHECK(has(rig.call(eng, rig.emma, "nexus_own", {{"action", "declare"}, {"what", "too far"}, {"until", "+169h"}}),
                  "Give until as +<n>m or +<n>h from now"));
        first = rig.call(eng, rig.emma, "nexus_own", {{"action", "list"}});
        CHECK(has(first, "own-1: a run v1 knew of") && has(first, "own-2: bench") && has(first, "To stop: kill 77. Its state now: unknown to nexus") &&
              has(first, "[nexus: your ledger]\nWhat you left running:\n- own-1") && !has(first, "Nothing is in flight"));
        CHECK(!has(rig.call(eng, rig.rowan, "nexus_own", {{"action", "list"}}), "own-2"));
        eng.close();
    }
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    const std::string again = rig.call(eng, rig.emma, "nexus_own", {{"action", "list"}});
    CHECK(has(again, "own-1: a run v1 knew of") && has(again, "own-2: bench") && has(again, "To stop: kill 77."));
    CHECK(has(rig.call(eng, rig.rowan, "nexus_own", {{"action", "release"}, {"id", "own-2"}}), "No declaration own-2 of yours"));
    CHECK(has(rig.call(eng, rig.emma, "nexus_own", {{"action", "release"}, {"id", "own-2"}}), "Released own-2: bench on another machine."));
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

// nexus_own list names the AI's other conversations: one at work as what it left running, one idle with its state (v1
// src/sync/hub.cpp:6120-6143, 6158-6174); an AI is never told of another's.
void test_the_ledger_names_the_ais_other_conversations() {
    Rig rig;
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    drivers::SessionConfig second = eng.drivers().session(std::to_string(rig.emma))->config;
    second.session_id = "71";
    CHECK(eng.drivers().create_or_update_session(second).is_ok());
    const auto ledger = [&](std::uint64_t from) { return rig.call(eng, from, "nexus_own", {{"action", "list"}}); };
    CHECK(ledger(rig.emma) == "[nexus: your ledger]\nNothing is in flight.\nYour presence: on duty.");  // it never had a turn
    CHECK(eng.drivers().submit_prompt("71", "build it").is_ok());
    CHECK(has(ledger(rig.emma), "\nWhat you left running:\n- your conversation 71 is working\nYour presence: on duty."));
    CHECK(!has(ledger(rig.rowan), "conversation 71"));
    rig.host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"built","session_id":"v-71"})");
    CHECK(eng.drivers().poll_session("71", 0, rig.clock.now).is_ok());
    CHECK(eng.drivers().session("71")->open_turn == 0);
    const std::string idle = ledger(rig.emma);
    CHECK(has(idle, "\nYour other conversations, not working now:\n- your conversation 71"));
    CHECK(has(idle, ": idle, no turn open. nexus started nothing there for you\nNothing is in flight."));
    eng.close();
}

// The AI's next turn asks about what it declared once its until time has passed, once (v1 src/sync/hub.cpp:6259-6266).
void test_a_declaration_past_its_time_is_asked_about() {
    Rig rig;
    std::vector<std::string> given;
    rig.host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        given.emplace_back(line);
        return {};
    });
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    const std::string sid = std::to_string(rig.emma);
    const auto answered = [&] {
        rig.host.enqueue_stdout_all(R"({"type":"assistant","message":{"id":"m1","content":[{"type":"text","text":"done"}]}})");
        rig.host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"done","session_id":"v-1"})");
        for (int i = 0; i < 3; ++i) (void)eng.tick_bus();
        CHECK(eng.drivers().session(sid)->open_turn == 0);
    };
    const auto asked = [&] {
        std::size_t n = 0;
        for (const auto& line : given) n += has(line, "own-1 (a run) is past its until time, ") ? 1u : 0u;
        return n;
    };
    CHECK(eng.drivers().submit_prompt(sid, "hello").is_ok());
    answered();
    const auto send = [&](const char* subject) {
        (void)rig.call(eng, rig.rowan, "nexus_bus_send", {{"to", "emma"}, {"subject", subject}, {"body", "b"}});
        (void)eng.tick_bus();
    };
    send("early");
    CHECK(asked() == 0u);
    answered();
    // The ledger's clock is the machine's: a declaration as the store has one whose time has passed.
    nexus::app::jobs::OwnedEntry run;
    run.id = "own-1";
    run.owner = "emma";
    run.what = "a run";
    run.declared_unix = 1'600'000'000;
    run.until_unix = 1'600'000'060;
    CHECK(engine::A2OwnedStore(eng.store()).upsert(run).ok() && eng.owned_ledger().load().ok());
    send("late");
    CHECK(asked() == 1u);
    answered();
    send("later");
    CHECK(asked() == 1u);
    eng.close();
}

// The name an AI gives its session is the one the window's menu shows (sync kKindSessionName), and is there after a restart; a
// session with none is listed by the first words of its first prompt (v1 src/sync/hub.cpp:943-955, tab_sessions.cpp:86-103).
void test_a_sessions_name_is_kept() {
    Rig rig;
    const auto shown = [&](engine::UnifiedServerEngine& eng) { return rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "show sessions"}}); };
    {
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        rig.sessions(eng);
        CHECK(has(shown(eng), "\temma\tnew session\t"));
        CHECK(rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "name"}, {"text", "Night Build"}}) ==
              "This session is named \"night build\": its AI's session menu shows it.");
        CHECK(nexus::app::sync::read_session_name(eng.store(), std::to_string(rig.emma)) == "night build");
        CHECK(has(shown(eng), "\temma\tnight build\tnexus-emma-"));
        eng.close();
    }
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);
    CHECK(has(shown(eng), "\temma\tnight build\tnexus-emma-"));
    eng.close();
}

// Whether a listed tool is v1.0.80's, word for word and field for field, but for what is agreed here. The comparison is
// Stella's (app/tests/days/tool_day.py).
bool says_and_takes_v1s(const broker::JsonValue& tool, const broker::JsonValue* v1) {
    // What v2 does not do yet, said after v1's words.
    static const std::map<std::string, std::string> less = {
        {"nexus_sprint", " In v2 show and queue are not summed up yet, with full or without, and --repo takes no directory."},
        {"nexus_reserve", " Not served in v2 yet: every call is refused."},
        {"nexus_config", " Not served in v2 yet: use nexus_registry."},
        {"nexus_sandbox", " In v2 only the admin AI can use it so far. Your own shell is already held by your wall; for code you do not trust, ask the admin AI."},
        {"nexus_tools", " The catalog and manuals are v1's; in v2 nexus_reserve and nexus_config are not served yet."},
        {"nexus_secrets", " In v2 exec is for the admin AI and its children alone."},
        {"nexus_bus_send", " In v2 an AI outside nexus, and all of an AI's tabs at once, are not reached yet."},
        {"nexus_bus_status", " In v2 no AI outside nexus is listed."},
    };
    std::string name, said, was;
    if (v1 == nullptr || !tool.get_string("name", name) || !tool.get_string("description", said) ||
        !v1->get_string("description", was) || tool.find("inputSchema") == nullptr) {
        return false;
    }
    if (const auto more = less.find(name); more != less.end()) was += more->second;
    if (name == "nexus_ui") {  // v2 keeps the person's layer in its store: there is no file to delete
        const std::string end = "undo, or deleting ~/.nexus/client/ui-layer.json, restores the defaults.";
        const auto at = was.find(end);
        if (at == std::string::npos) return false;
        was.replace(at, end.size(), "Use unset to restore a setting to its default, or undo to revert the last change.");
    }
    std::string shape = broker::dump_json(*v1->find("inputSchema"));  // v1's served.py fills {default} in
    if (const auto at = shape.find("{default}"); at != std::string::npos) shape.replace(at, 9, "10800");
    if (name == "nexus_child_batch") {  // v2 takes a submit of any length (v1 #2128)
        const std::string most = "\"maxItems\":256,";
        const auto at = shape.find(most);
        if (at == std::string::npos) return false;
        shape.erase(at, most.size());
    }
    // nexus_ssh's vaultJob and secret come with their handler (row 5.4).
    return said == was && (name == "nexus_ssh" || broker::dump_json(*tool.find("inputSchema")) == shape);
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
        const std::string said = eng.seat_endpoints()->send_virtual_request("71", false, R"({"jsonrpc":"2.0","id":9001,"method":"tools/list"})");
        broker::JsonValue list;
        CHECK(broker::parse_json(said, list, why, false, 4u << 20));
        std::set<std::string> offered;
        if (const auto* result = list.find("result"); result != nullptr && result->find("tools") != nullptr) {
            for (const auto& tool : result->find("tools")->array_val) {
                std::string tool_name;
                (void)tool.get_string("name", tool_name);
                CHECK(offered.insert(tool_name).second);
                if (!says_and_takes_v1s(tool, had.find(tool_name))) {
                    std::fprintf(stderr, "%s: %s differs from v1's\n", name.c_str(), tool_name.c_str());
                    CHECK(false);
                }
            }
        }
        if (harness == H::Grok) {
            // Its batch, from the tool call to a worker and back (v1 driver.py grok_batch).
            CHECK(has(rig.call(eng, 71, "nexus_child_batch", {{"action", "status"}}), "Tasks: none"));
            const std::string submit = R"({"jsonrpc":"2.0","id":9002,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"submit","tasks":[{"id":"one","prompt":"work"}]}}})";
            CHECK(has(text_of(eng.seat_endpoints()->send_virtual_request("71", false, submit)), "1 accepted, 0 refused"));
            CHECK(rig.host.spawned_specs().size() == 2);
            CHECK(has(rig.call(eng, 71, "nexus_health", {}), "\nGrok batch: depth 1; batch 1/1024 active"));
            CHECK(has(rig.call(eng, 71, "nexus_board", {{"action", "board"}}), "No board action ran. Use nexus_project__nexus_bus_status"));
            CHECK(!has(eng.seat_endpoints()->send_virtual_request("71", true, R"({"jsonrpc":"2.0","id":9003,"method":"tools/list"})"),
                       "nexus_child_batch"));  // depth 1: a worker is not offered it
        }
        std::set<std::string> v1;
        for (const auto& tool : had.object_val) v1.insert(tool.first);
        v1.erase("nexus_bus_send.peer");  // a form of nexus_bus_send in that file, never a tool
        if (!drivers::uses_project_shell(harness)) v1.erase("project_shell");
        if (harness != H::Grok) v1.erase("nexus_child_batch");
        if (harness != H::Grok) v1.erase("nexus_board");  // v1's words for a Grok that misspells nexus_bus_status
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

int main(int argc, char** argv) {
    const int asked = cases::run(argc, argv, {
        {"a_closed_tab_is_no_choice", test_a_closed_tab_is_no_choice},
        {"the_boards_files_are_the_ais_own", test_the_boards_files_are_the_ais_own},
        {"what_an_ai_declared_is_there_after_a_restart", test_what_an_ai_declared_is_there_after_a_restart},
        {"the_ledger_names_the_ais_other_conversations", test_the_ledger_names_the_ais_other_conversations},
        {"a_sessions_name_is_kept", test_a_sessions_name_is_kept},
        {"a_declaration_past_its_time_is_asked_about", test_a_declaration_past_its_time_is_asked_about},
        {"each_harness_is_offered_v1s_tools", test_each_harness_is_offered_v1s_tools},
        {"every_field_v1_had_reaches_its_handler", test_every_field_v1_had_reaches_its_handler},
        {"tools_from_a_session", test_tools_from_a_session},
        {"an_ai_is_told_the_names_of_its_own_secrets", test_an_ai_is_told_the_names_of_its_own_secrets},
        {"a_fixed_rough_edge_is_told_once", test_a_fixed_rough_edge_is_told_once},
        {"a_build_that_stops_an_ai_is_asked_about", test_a_build_that_stops_an_ai_is_asked_about},
    });
    if (asked != 0) return asked;
    return check::finish("app_engine_tools_test");
}
