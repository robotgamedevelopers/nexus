// Parity proof by running — Item 5:
// [nexus: since you were last here] return summary is missing on person prompts (UnifiedServerEngine::submit_prompt
// never consults build_return_summary), and even on bus wakes where build_return_summary runs (app/bus/presence.cpp),
// it ignores active nexus_own declarations ("What you left running:") and omits "Nothing is in flight." compared to
// v1.0.80 (src/server/supervisor.cpp:2403, src/sync/hub.cpp:5875-5879, 6235-6298, src/sync/ledger.cpp:234-317).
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

    engine::UnifiedServerEngine eng(cfg);
    test::require(eng.open().ok(), "open UnifiedServerEngine");
    test::Desktop desktop(eng, cfg);

    const auto emma_tab = desktop.tab("emma");
    const auto rowan_tab = desktop.tab("rowan");
    const std::uint64_t emma_id = emma_tab.session_id;
    const std::uint64_t rowan_id = rowan_tab.session_id;
    const std::string emma_sid = std::to_string(emma_id);
    const std::string rowan_sid = std::to_string(rowan_id);

    const auto call_tool = [&](const std::string& sid,
                               const std::string& tool,
                               const std::vector<std::pair<std::string, std::string>>& args) {
        return parse_mcp_text(eng.seat_endpoints()->send_virtual_request(sid, false, mcp_call_json(tool, args)));
    };

    // -------------------------------------------------------------------------
    // Step 1: Session `emma` runs Turn 1 at 2026-12-29T08:00:00Z, declares an
    // owned work item via `nexus_own`, and finishes Turn 1 cleanly.
    // -------------------------------------------------------------------------
    desktop.type_and_submit(emma_tab, "Start soak");
    test::require(delivered_prompts["emma"].size() == 1u, "emma received Turn 1 prompt");
    test::require(test::wait_for_stream(desktop, emma_id) != nullptr, "emma Turn 1 streaming started");

    const std::string declared = call_tool(
        emma_sid, "nexus_own",
        {{"action", "declare"}, {"what", "soak run"}, {"how_to_stop", "kill 123"}});
    std::printf("nexus_own declare reply:\n%s\n\n", declared.c_str());
    test::require(has(declared, "Declared own-1: soak run"), "nexus_own declared own-1: soak run");

    enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
    test::require(desktop.pump_until([&] {
        const auto* drv = eng.drivers().session(emma_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 2;
    }), "emma Turn 1 settled");

    // -------------------------------------------------------------------------
    // Case 1: Advance TestClock by 5 hours (5 * 3600 * 1000 ms) and submit a
    // person prompt ("Please continue") through the real window -> server engine.
    // -------------------------------------------------------------------------
    clock.now += 5ULL * 3600ULL * 1000ULL; // 2026-12-29T13:00:00Z
    desktop.type_and_submit(emma_tab, "Please continue");
    test::require(delivered_prompts["emma"].size() == 2u, "emma received Turn 2 person prompt");

    const std::string observed_person_turn2 = delivered_prompts["emma"][1];
    // v1.0.80 exact output (src/server/supervisor.cpp:2403, src/sync/hub.cpp:5875-5879, 6252-6297,
    // src/sync/ledger.cpp:239-317):
    const std::string expected_v1_running_section =
        "What you left running:\n"
        "- own-1: soak run (declared 2026-12-29T08:00:00Z). To stop: kill 123. Its state now: unknown to nexus, which cannot see it; check it before starting it again";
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
    test::require(desktop.pump_until([&] {
        const auto* drv = eng.drivers().session(emma_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 3;
    }), "emma Turn 2 settled");

    // -------------------------------------------------------------------------
    // Case 2: First bus wake on `emma` after 2 completed person turns + 5-hour
    // gap while `own-1: soak run` is STILL active in `nexus_own`. Because
    // BusEngine::mark_session_replied (app/bus/bus.cpp:1077) has zero callers
    // on person-turn completion, `sess->has_replied` is still false and
    // build_return_summary (app/bus/presence.cpp:482) returns ""!
    // -------------------------------------------------------------------------
    desktop.type_and_submit(rowan_tab, "Ready");
    test::require(delivered_prompts["rowan"].size() == 1u, "rowan received Turn 1 prompt");
    enqueue_settled_reply(host, "rowan", "claude-rowan-s1", "done.", "working done.");
    test::require(desktop.pump_until([&] {
        const auto* drv = eng.drivers().session(rowan_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 2;
    }), "rowan Turn 1 settled");

    clock.now += 5ULL * 3600ULL * 1000ULL; // 2026-12-29T18:00:00Z
    (void)call_tool(rowan_sid, "nexus_bus_send",
                    {{"to", "emma"}, {"subject", "soak check"}, {"body", "How is the soak?"}});
    test::require(desktop.pump_until([&] {
        return delivered_prompts["emma"].size() == 3u;
    }), "emma received Turn 3 bus wake");

    const std::string observed_bus_no_restart = delivered_prompts["emma"][2];
    std::printf("=== CASE 2: BUS WAKE AFTER 5h GAP WITH ACTIVE nexus_own (DRIVER STILL UP) ===\n");
    std::printf("--- OBSERVED v2 (Turn 3 bus wake prompt delivered to mock harness) ---\n%s\n",
                observed_bus_no_restart.c_str());
    std::printf("--- EXPECTED v1 PREFIX BEFORE BUS ENVELOPE ---\n"
                "[nexus: since you were last here]\n"
                "What changed while you were away:\n"
                "- It has been 5 hours since your last turn here.\n%s\n"
                "Your presence: on duty.\n\n",
                expected_v1_running_section.c_str());

    enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
    test::require(desktop.pump_until([&] {
        const auto* drv = eng.drivers().session(emma_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 4;
    }), "emma Turn 3 settled");

    // -------------------------------------------------------------------------
    // Case 3: Idle driver exits/restarts + another 5-hour gap while `own-1` is
    // STILL active, then a bus wake forces build_return_summary to emit a
    // `[nexus: since you were last here]` block: even then, `"What you left
    // running:"` (`own-1: soak run`) is completely omitted!
    // -------------------------------------------------------------------------
    host.inject_exit("emma", 0);
    test::require(desktop.pump_until([&] {
        const auto* drv = eng.drivers().session(emma_sid);
        return drv && !drv->driver_alive;
    }), "emma idle driver exit observed");

    clock.now += 5ULL * 3600ULL * 1000ULL; // 2026-12-29T23:00:00Z
    (void)call_tool(rowan_sid, "nexus_bus_send",
                    {{"to", "emma"}, {"subject", "after restart"}, {"body", "Still running?"}});
    test::require(desktop.pump_until([&] {
        return delivered_prompts["emma"].size() == 4u;
    }), "emma received Turn 4 bus wake after driver restart");

    const std::string observed_bus_after_restart = delivered_prompts["emma"][3];
    const std::string observed_bus_header_only =
        observed_bus_after_restart.substr(0, observed_bus_after_restart.find("\n\nNexus message"));
    std::printf("=== CASE 3: BUS WAKE AFTER DRIVER RESTART + 5h GAP WITH ACTIVE nexus_own ===\n");
    std::printf("--- OBSERVED v2 build_return_summary BLOCK ---\n%s\n",
                observed_bus_header_only.c_str());
    std::printf("--- EXPECTED v1 SECTION MISSING FROM build_return_summary ---\n%s\n\n",
                expected_v1_running_section.c_str());

    enqueue_settled_reply(host, "emma", "claude-emma-s1", "done.", "working done.");
    test::require(desktop.pump_until([&] {
        const auto* drv = eng.drivers().session(emma_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 5;
    }), "emma Turn 4 settled");

    // -------------------------------------------------------------------------
    // Case 4: `rowan` (zero nexus_own declarations) completes one bus turn so
    // `sess->has_replied == true`, then after a 5h gap + idle driver exit wakes
    // to a bus message so build_return_summary emits `[nexus: since you were
    // last here]` — proving it omits `"Nothing is in flight."`!
    // -------------------------------------------------------------------------
    (void)call_tool(emma_sid, "nexus_bus_send",
                    {{"to", "rowan"}, {"subject", "establish bus"}, {"body", "First bus turn"}});
    test::require(desktop.pump_until([&] {
        return delivered_prompts["rowan"].size() == 2u;
    }), "rowan received first bus turn");
    enqueue_settled_reply(host, "rowan", "claude-rowan-s1", "done.", "working done.");
    test::require(desktop.pump_until([&] {
        const auto* drv = eng.drivers().session(rowan_sid);
        return drv && drv->open_turn == 0 && drv->next_turn == 3;
    }), "rowan Turn 2 settled (has_replied == true)");

    host.inject_exit("rowan", 0);
    test::require(desktop.pump_until([&] {
        const auto* drv = eng.drivers().session(rowan_sid);
        return drv && !drv->driver_alive;
    }), "rowan idle driver exit observed");

    clock.now += 5ULL * 3600ULL * 1000ULL; // 2026-12-30T04:00:00Z
    (void)call_tool(emma_sid, "nexus_bus_send",
                    {{"to", "rowan"}, {"subject", "ping"}, {"body", "Back?"}});
    test::require(desktop.pump_until([&] {
        return delivered_prompts["rowan"].size() == 3u;
    }), "rowan received Turn 3 bus wake after driver restart");

    const std::string observed_rowan_after_restart = delivered_prompts["rowan"][2];
    const std::string observed_rowan_header_only =
        observed_rowan_after_restart.substr(0, observed_rowan_after_restart.find("\n\nNexus message"));
    std::printf("=== CASE 4: BUS WAKE AFTER DRIVER RESTART + 5h GAP WITH ZERO IN-FLIGHT WORK ===\n");
    std::printf("--- OBSERVED v2 build_return_summary BLOCK ---\n%s\n",
                observed_rowan_header_only.c_str());
    std::printf("--- EXPECTED v1 LINES MISSING FROM build_return_summary ---\n"
                "Nothing is in flight.\n"
                "Your presence: on duty.\n\n");
    std::fflush(stdout);

    // -------------------------------------------------------------------------
    // Parity assertions expecting v1.0.80's behavior:
    // -------------------------------------------------------------------------
    // Case 1: Person prompt after 5h gap with active nexus_own
    CHECK(has(observed_person_turn2, "[nexus: since you were last here]"));
    CHECK(has(observed_person_turn2, "It has been 5 hours since your last turn here."));
    CHECK(has(observed_person_turn2, expected_v1_running_section));
    CHECK(observed_person_turn2 == expected_v1_person_turn2);

    // Case 2: Bus wake after 5h gap with active nexus_own (driver stayed up)
    CHECK(has(observed_bus_no_restart, "[nexus: since you were last here]"));
    CHECK(has(observed_bus_no_restart, expected_v1_running_section));

    // Case 3: Bus wake after driver restart + 5h gap with active nexus_own
    CHECK(has(observed_bus_after_restart, "[nexus: since you were last here]"));
    CHECK(has(observed_bus_after_restart, "It has been 5 hours since your last turn here."));
    CHECK(has(observed_bus_after_restart, expected_v1_running_section));
    CHECK(has(observed_bus_after_restart, "Your presence: on duty."));

    // Case 4: Bus wake after driver restart with zero in-flight work
    CHECK(has(observed_rowan_after_restart, "[nexus: since you were last here]"));
    CHECK(has(observed_rowan_after_restart, "Nothing is in flight."));
    CHECK(has(observed_rowan_after_restart, "Your presence: on duty."));

    eng.close();
}

} // namespace

int main() {
    run_item05_parity_proof();
    return check::finish("app_parity_item05_return_summary_first_prompt_test");
}
