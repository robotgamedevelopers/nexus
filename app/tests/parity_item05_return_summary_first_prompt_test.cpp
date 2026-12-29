// Item 5 of the daily parity list, by running: the return summary, "[nexus: since you were last here]", as v1.0.80 gives it
// (src/sync/hub.cpp:6235-6298 returnSummary; src/server/supervisor.cpp:2403; src/sync/ledger.cpp:234-317 renderLedger):
// before the first prompt the person sends after an absence as before a message, with what the AI left running, named whole
// once and counted after, over a restart of the server too; with "Nothing is in flight." when nothing is; and not at all
// when only time has passed and nothing is in flight.
//
// Real UnifiedServerEngine + UnifiedWindowEngine (Desktop) + TestClock + PerSessionMockHost + real seat MCP endpoints.
#include "app/tests/desktop_test_harness.h"
#include "app/broker/json.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace test = nexus::app::test;
namespace fs = std::filesystem;

namespace {

class TestClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return now; }
    // 2026-12-29T08:00:00Z
    std::uint64_t now = 1798531200000ULL;
};

bool has(std::string_view text, std::string_view needle) {
    return text.find(needle) != std::string_view::npos;
}

std::string mcp_call_json(const std::string& tool,
                          const std::vector<std::pair<std::string, std::string>>& args) {
    static int next_id = 1;
    broker::JsonValue fields = broker::JsonValue::make_object();
    for (const auto& kv : args) {
        fields.set(kv.first, broker::JsonValue::make_string(kv.second));
    }
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) +
           ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
           "\",\"arguments\":" + broker::dump_json(fields) + "}}";
}

std::string parse_mcp_text(const std::string& raw) {
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(raw, doc, why)) return "not JSON: " + raw;
    const broker::JsonValue* result = doc.find("result");
    const broker::JsonValue* content = result ? result->find("content") : nullptr;
    std::string text;
    if (content && content->is_array() && !content->array_val.empty()) {
        (void)content->array_val[0].get_string("text", text);
    }
    return text;
}

bool extract_claude_user_prompt(std::string_view line, std::string& prompt_out) {
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(std::string(line), doc, why)) return false;
    std::string type;
    if (!doc.get_string("type", type) || type != "user") return false;
    const broker::JsonValue* msg = doc.find("message");
    if (!msg) return false;
    return msg->get_string("content", prompt_out);
}

void enqueue_settled_reply(test::PerSessionMockHost& host,
                           const std::string& seat,
                           std::string_view session_id,
                           std::string_view tail_delta,
                           std::string_view full_answer) {
    if (!tail_delta.empty()) {
        host.enqueue_stdout(seat, test::make_text_delta(tail_delta));
    }
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout(
        seat, std::string(R"({"type":"result","subtype":"success","is_error":false,"session_id":")") +
                  std::string(session_id) + R"(","result":")" + std::string(full_answer) + R"("})");
}

void run_item05_parity_proof() {
    test::Scratch state("nexus-parity-item05");
    const fs::path config_dir = state.path / "nexus-config";
    fs::create_directories(config_dir);
    fs::create_directories(state.path / "login");

    test::write_fixture(
        config_dir / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    test::write_fixture(
        config_dir / "ais.json",
        R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":true},{"name":"rowan","accounts":["fixture"],"admin":true}]})");
    test::write_fixture(
        config_dir / "driver-launch.json",
        R"({"version":1,"binaries":{"claude":"/bin/sh"}})");
    test::store_claude_fixture_tokens(config_dir);

    std::map<std::string, std::vector<std::string>> delivered_prompts;
    unsigned msg_seq = 0;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        std::string prompt;
        if (!extract_claude_user_prompt(line, prompt)) return {};
        delivered_prompts[seat].push_back(prompt);
        ++msg_seq;
        return {
            std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-)") +
                std::to_string(msg_seq) + R"("}}})",
            test::make_text_delta("working "),
        };
    });

    TestClock clock;
    engine::EngineConfig cfg;
    cfg.state_dir = state.path.string();
    cfg.login_home = (state.path / "login").string();
    cfg.roster_selection_path = (state.path / "desktop-selection.bin").string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.game_dir = NEXUS_REPO_ROOT;
    cfg.day1_bridge_nova_clis = false;
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b705";
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.local_roster_window = true;

    auto eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
    test::require(eng->open().ok(), "open UnifiedServerEngine");
    auto desktop = std::make_unique<test::Desktop>(*eng, cfg);

    const auto emma_tab = desktop->tab("emma");
    const auto rowan_tab = desktop->tab("rowan");
    const std::uint64_t emma_id = emma_tab.session_id;
    const std::uint64_t rowan_id = rowan_tab.session_id;
    const std::string emma_sid = std::to_string(emma_id);
    const std::string rowan_sid = std::to_string(rowan_id);

    const auto call_tool = [&](const std::string& sid,
                               const std::string& tool,
                               const std::vector<std::pair<std::string, std::string>>& args) {
        return parse_mcp_text(eng->seat_endpoints()->send_virtual_request(sid, false, mcp_call_json(tool, args)));
    };

    // -------------------------------------------------------------------------
    // Step 1: Session `emma` runs Turn 1 at 2026-12-29T08:00:00Z, declares an
    // owned work item via `nexus_own`, and finishes Turn 1 cleanly.
    // -------------------------------------------------------------------------
    desktop->type_and_submit(emma_tab, "Start soak");
    test::require(delivered_prompts["emma"].size() == 1u, "emma received Turn 1 prompt");
    test::require(test::wait_for_stream(*desktop, emma_id) != nullptr, "emma Turn 1 streaming started");

    const std::string declared = call_tool(
        emma_sid, "nexus_own",
        {{"action", "declare"}, {"what", "soak run"}, {"how_to_stop", "kill 123"}});
    std::printf("nexus_own declare reply:\n%s\n\n", declared.c_str());
    test::require(has(declared, "Declared own-1: soak run"), "nexus_own declared own-1: soak run");

    enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(emma_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 2;
    }), "emma Turn 1 settled");

    // -------------------------------------------------------------------------
    // Case 1: Advance TestClock by 5 hours (5 * 3600 * 1000 ms) and submit a
    // person prompt ("Please continue") through the real window -> server engine.
    // -------------------------------------------------------------------------
    clock.now += 5ULL * 3600ULL * 1000ULL; // 2026-12-29T13:00:00Z
    desktop->type_and_submit(emma_tab, "Please continue");
    test::require(delivered_prompts["emma"].size() == 2u, "emma received Turn 2 person prompt");

    const std::string observed_person_turn2 = delivered_prompts["emma"][1];
    // v1.0.80 exact output (src/server/supervisor.cpp:2403, src/sync/hub.cpp:5875-5879, 6252-6297,
    // src/sync/ledger.cpp:239-317):
    // The declaration's time is the jobs' clock's, which is not the test's.
    const std::string before_time = "(declared ";
    const auto time_at = observed_person_turn2.find(before_time);
    const std::string declared_at = time_at == std::string::npos ? "" : observed_person_turn2.substr(time_at + before_time.size(), 20);
    CHECK(declared_at.size() == 20 && declared_at[10] == 'T' && declared_at.back() == 'Z');
    const std::string expected_v1_running_section =
        "What you left running:\n"
        "- own-1: soak run (declared " + declared_at + "). To stop: kill 123. Its state now: unknown to nexus, which cannot see it; check it before starting it again";
    const std::string expected_v1_person_turn2 =
        "[nexus: since you were last here]\n"
        "What changed while you were away:\n"
        "- It has been 5 hours since your last turn here.\n" +
        expected_v1_running_section + "\n"
        "Your presence: on duty.\n\n"
        "Please continue";

    std::printf("=== CASE 1: PERSON PROMPT AFTER 5h GAP WITH ACTIVE nexus_own ===\n");
    std::printf("--- OBSERVED v2 (Turn 2 person prompt delivered to mock harness) ---\n%s\n",
                observed_person_turn2.c_str());
    std::printf("--- EXPECTED v1 (v1.0.80 Supervisor::send + Hub::returnSummary) ---\n%s\n\n",
                expected_v1_person_turn2.c_str());

    enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(emma_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 3;
    }), "emma Turn 2 settled");

    // -------------------------------------------------------------------------
    // Case 2: a message after another 5 hours, with `own-1` still declared: named in the summary before, it is counted (v1
    // hub.cpp:6276-6295).
    // -------------------------------------------------------------------------
    desktop->type_and_submit(rowan_tab, "Ready");
    test::require(delivered_prompts["rowan"].size() == 1u, "rowan received Turn 1 prompt");
    enqueue_settled_reply(host, "rowan", "claude-rowan-s1", "done.", "working done.");
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(rowan_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 2;
    }), "rowan Turn 1 settled");

    clock.now += 5ULL * 3600ULL * 1000ULL; // 2026-12-29T18:00:00Z
    (void)call_tool(rowan_sid, "nexus_bus_send",
                    {{"to", "emma"}, {"subject", "soak check"}, {"body", "How is the soak?"}});
    test::require(desktop->pump_until([&] {
        return delivered_prompts["emma"].size() == 3u;
    }), "emma received Turn 3 bus wake");

    const std::string observed_bus_no_restart = delivered_prompts["emma"][2];
    std::printf("=== CASE 2: BUS WAKE AFTER 5h GAP WITH ACTIVE nexus_own (DRIVER STILL UP) ===\n");
    std::printf("--- OBSERVED v2 (Turn 3 bus wake prompt delivered to mock harness) ---\n%s\n",
                observed_bus_no_restart.c_str());
    enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(emma_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 4;
    }), "emma Turn 3 settled");

    // -------------------------------------------------------------------------
    // Case 3: the idle driver ends, and 5 hours later a message starts another.
    // -------------------------------------------------------------------------
    host.inject_exit("emma", 0);
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(emma_sid);
        return drv && !drv->driver_alive;
    }), "emma idle driver exit observed");

    clock.now += 5ULL * 3600ULL * 1000ULL; // 2026-12-29T23:00:00Z
    (void)call_tool(rowan_sid, "nexus_bus_send",
                    {{"to", "emma"}, {"subject", "after restart"}, {"body", "Still running?"}});
    test::require(desktop->pump_until([&] {
        return delivered_prompts["emma"].size() == 4u;
    }), "emma received Turn 4 bus wake after driver restart");

    const std::string observed_bus_after_restart = delivered_prompts["emma"][3];
    const std::string observed_bus_header_only =
        observed_bus_after_restart.substr(0, observed_bus_after_restart.find("\n\nNexus message"));
    std::printf("=== CASE 3: BUS WAKE AFTER DRIVER RESTART + 5h GAP WITH ACTIVE nexus_own ===\n");
    std::printf("--- OBSERVED v2 build_return_summary BLOCK ---\n%s\n",
                observed_bus_header_only.c_str());
    enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(emma_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 5;
    }), "emma Turn 4 settled");

    // -------------------------------------------------------------------------
    // Case 4: `rowan` has nothing in flight. Its driver ends and 5 hours pass: v1 says nothing of that alone
    // (hub.cpp:6273). Then the server starts again, and the person's prompt says so, and that nothing is in flight.
    // -------------------------------------------------------------------------
    (void)call_tool(emma_sid, "nexus_bus_send",
                    {{"to", "rowan"}, {"subject", "establish bus"}, {"body", "First bus turn"}});
    test::require(desktop->pump_until([&] {
        return delivered_prompts["rowan"].size() == 2u;
    }), "rowan received first bus turn");
    enqueue_settled_reply(host, "rowan", "claude-rowan-s1", "done.", "working done.");
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(rowan_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 3;
    }), "rowan Turn 2 settled (has_replied == true)");

    host.inject_exit("rowan", 0);
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(rowan_sid);
        return drv && !drv->driver_alive;
    }), "rowan idle driver exit observed");

    clock.now += 5ULL * 3600ULL * 1000ULL; // 2026-12-30T04:00:00Z
    (void)call_tool(emma_sid, "nexus_bus_send",
                    {{"to", "rowan"}, {"subject", "ping"}, {"body", "Back?"}});
    test::require(desktop->pump_until([&] {
        return delivered_prompts["rowan"].size() == 3u;
    }), "rowan received Turn 3 bus wake after driver restart");

    const std::string observed_rowan_after_restart = delivered_prompts["rowan"][2];
    enqueue_settled_reply(host, "rowan", "claude-rowan-s1", "done.", "working done.");
    test::require(desktop->pump_until([&] {
        const auto* drv = eng->drivers().session(rowan_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 4;
    }), "rowan Turn 3 settled");

    desktop.reset();
    eng->close();
    eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
    test::require(eng->open().ok(), "the server starts again");
    desktop = std::make_unique<test::Desktop>(*eng, cfg);
    desktop->type_and_submit(desktop->tab("rowan"), "Good morning");
    test::require(delivered_prompts["rowan"].size() == 4u, "rowan received the person's prompt after the restart");
    const std::string observed_rowan_morning = delivered_prompts["rowan"][3];
    desktop->type_and_submit(desktop->tab("emma"), "And you");
    test::require(delivered_prompts["emma"].size() == 5u, "emma received the person's prompt after the restart");
    const std::string observed_emma_morning = delivered_prompts["emma"][4];
    std::printf("=== CASE 4: THE PERSON'S FIRST PROMPTS AFTER A RESTART ===\n%s\n---\n%s\n", observed_rowan_morning.c_str(),
                observed_emma_morning.c_str());
    std::fflush(stdout);

    // -------------------------------------------------------------------------
    // Case 5: a prompt that waits behind the one that had the summary has none. Case 6: the server starts again in a turn: its
    // own word to go on has the summary, with what was left running, and the person's next prompt does not repeat it.
    // -------------------------------------------------------------------------
    const auto settle = [&](const char* what) {
        enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
        test::require(desktop->pump_until([&] {
            const auto* drv = eng->drivers().session(emma_sid);
            return drv && drv->open_turn == 0;
        }), what);
    };
    settle("emma's morning turn settled");
    clock.now += 5ULL * 3600ULL * 1000ULL;
    desktop->type_and_submit(desktop->tab("emma"), "First of two");
    test::require(delivered_prompts["emma"].size() == 6u, "emma received the first of two");
    desktop->type_and_submit(desktop->tab("emma"), "Second of two");
    if (delivered_prompts["emma"].size() == 6u) {
        enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
        test::require(desktop->pump_until([&] { return delivered_prompts["emma"].size() == 7u; }), "emma received the second of two");
    }
    const std::string observed_first = delivered_prompts["emma"][5], observed_second = delivered_prompts["emma"][6];
    (void)call_tool(emma_sid, "nexus_own", {{"action", "declare"}, {"what", "night run"}, {"how_to_stop", "kill 456"}});
    desktop.reset();
    eng->close();
    eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
    test::require(eng->open().ok(), "the server starts again in a turn");
    desktop = std::make_unique<test::Desktop>(*eng, cfg);
    test::require(desktop->pump_until([&] { return delivered_prompts["emma"].size() == 8u; }), "emma is told to go on");
    const std::string observed_go_on = delivered_prompts["emma"][7];
    settle("emma went on");
    desktop->type_and_submit(desktop->tab("emma"), "And now");
    test::require(delivered_prompts["emma"].size() == 9u, "emma received the next prompt");
    const std::string observed_next = delivered_prompts["emma"][8];
    std::printf("=== CASE 5 ===\n%s\n---\n%s\n=== CASE 6 ===\n%s\n---\n%s\n", observed_first.c_str(), observed_second.c_str(),
                observed_go_on.c_str(), observed_next.c_str());
    std::fflush(stdout);

    // -------------------------------------------------------------------------
    // What v1.0.80 says.
    // -------------------------------------------------------------------------
    CHECK(observed_person_turn2 == expected_v1_person_turn2);

    const std::string counted =
        "What you left running:\n- and 1 more you declared, named in an earlier summary and unchanged since; nexus_own list names "
        "every one\n";
    const std::string five_hours =
        "[nexus: since you were last here]\nWhat changed while you were away:\n- It has been 5 hours since your last turn here.\n";
    CHECK(observed_bus_no_restart.rfind(five_hours + counted + "Your presence: on duty.\n\nNexus message from rowan", 0) == 0);
    CHECK(observed_bus_after_restart.rfind(five_hours + counted, 0) == 0);
    CHECK(has(observed_bus_after_restart, "\nYour presence: on duty.\n\nNexus message"));

    CHECK(!has(observed_rowan_after_restart, "since you were last here"));
    const std::string started =
        "[nexus: since you were last here]\nWhat changed while you were away:\n- The nexus server started again at "
        "2026-12-30T04:00:00Z (a restart, a crash or a swap to a new build). Your harness starts fresh from its saved "
        "conversation. nexus restarted none of your background work; what it knows of each piece (ended by nexus, finished, or "
        "unknown) is said just above this, when any ran.\n";
    CHECK(has(observed_rowan_morning, started + "Nothing is in flight.\nYour presence: on duty.\n\n"));
    CHECK(observed_first.rfind(five_hours, 0) == 0 && has(observed_second, "Second of two") && !has(observed_second, "since you were last here"));
    CHECK(has(observed_go_on, "- The nexus server started again at ") && has(observed_go_on, "What you left running:\n- own-2: night run (declared "));
    CHECK(has(observed_next, "And now") && !has(observed_next, "since you were last here"));
    CHECK(has(observed_emma_morning, started + counted + "Your presence: on duty.\n\n"));

    eng->close();
}

} // namespace

int main() {
    run_item05_parity_proof();
    return check::finish("app_parity_item05_return_summary_first_prompt_test");
}
