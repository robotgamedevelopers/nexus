// Swap row t-sp-window-data: a driver session's usage and its child agents reach the window as facts,
// through the real UnifiedServerEngine projection, ServerSync and WindowSync, with no record written by
// the test. v1.0.80 keeps both per session (src/sync/hub.h Hub::setSessionUsage, Hub::setChildren) and the
// window shows them (the /usage card, the working bar's pips and /agents).
#include "desktop_test_harness.h"
#include "app/sync/session_info.h"
#include "app/sync/sync_facts.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::write_roster_fixtures;

constexpr char kPrompt[] = "Fan the survey out to two workers.";
constexpr char kPartial[] = "Starting two workers ";
constexpr char kAnswer[] = "Starting two workers now.";

std::string tool_use(std::string_view id, std::string_view name, std::string_view description) {
    return std::string(R"({"type":"assistant","message":{"id":"sf-tools-)") + std::string(id) +
           R"(","content":[{"type":"tool_use","id":")" + std::string(id) + R"(","name":")" + std::string(name) +
           R"(","input":{"description":")" + std::string(description) + R"("}}]}})";
}

std::string tool_result(std::string_view id) {
    return std::string(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":")") +
           std::string(id) + R"(","content":"done"}]}})";
}

void enqueue_result_with_usage(PerSessionMockHost& host, const std::string& seat) {
    host.enqueue_stdout(seat, make_text_delta("now."));
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout(seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout(
        seat, std::string(R"({"type":"result","subtype":"success","is_error":false,"total_cost_usd":0.01254,)") +
                  R"("context_used":41000,"context_window":200000,"usage":{"input_tokens":1200,"output_tokens":340,)" +
                  R"("cache_read_input_tokens":900,"cache_creation_input_tokens":60},"result":")" + kAnswer + R"("})");
}

bool no_children(const sync::SessionAgentsRecord* ag) {
    return ag == nullptr || (ag->child_count == 0 && ag->children.empty());
}

void test_usage_and_child_agents_reach_the_window(const char* repo_root) {
    Scratch state("nexus-session-facts");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha" || line.find(kPrompt) == std::string_view::npos) return {};
        ++alpha_sends;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sf-1"}}})",
            make_text_delta(kPartial),
        };
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id, "alpha and beta have distinct sessions");
        require(desktop.shell().meter_for_session(alpha_id) == nullptr, "no usage before any turn");
        require(desktop.shell().agents_for_session(alpha_id) == nullptr, "no agents at work before any turn");

        // 1. A turn opens and starts two child agents: the count, the labels in start order, and the parent's
        //    turn among the agents at work (v1 Supervisor::activeAgents).
        desktop.type_and_submit(alpha, kPrompt);
        require(alpha_sends == 1, "the prompt reached alpha's driver");
        host.enqueue_stdout("alpha", tool_use("tu-1", "Task", "survey the store"));
        host.enqueue_stdout("alpha", tool_use("tu-2", "Agent", "survey the sync"));
        require(desktop.pump_until([&] {
                    const auto* ag = desktop.shell().agents_for_session(alpha_id);
                    return ag && ag->child_count == 2 && ag->total_agents == 3 && ag->children.size() == 2;
                }),
                "the window holds alpha's two child agents and its open turn");
        const auto* two = desktop.shell().agents_for_session(alpha_id);
        require(two->children[0].label == "survey the store" && two->children[1].label == "survey the sync",
                "each child's label reached the window, in start order");
        require(two->harness == "claude", "the agents record names the harness");
        require(two->parent_model == server.drivers().session(std::to_string(alpha_id))->config.model &&
                    two->parent_effort == server.drivers().session(std::to_string(alpha_id))->config.effort,
                "the parent's model and effort are the session's own");
        require(no_children(desktop.shell().agents_for_session(beta_id)), "alpha's children did not reach beta");

        // What the session is (v1 SessionInfo): its AI, harness, account, model and effort, as the driver's own.
        const auto& cfg = server.drivers().session(std::to_string(alpha_id))->config;
        require(desktop.pump_until([&] {
                    return sync::read_replicated_session_info(*desktop.window_sync(), alpha_id).has_value();
                }),
                "alpha's session info reached the window");
        const auto info = *sync::read_replicated_session_info(*desktop.window_sync(), alpha_id);
        require(info.ai == "alpha" && info.harness == "claude" && info.account == cfg.account &&
                    info.model == cfg.model && info.effort == cfg.effort,
                "the session info is the driver's own AI, harness, account, model and effort");
        // Ticks that change nothing write nothing: the record's version stays.
        const auto info_version = [&] {
            const auto rec = server.store().get(sync::kKindSessionInfo, std::to_string(alpha_id));
            return rec ? rec->version : 0u;
        };
        const auto before_idle = info_version();
        desktop.pump(16);
        require(before_idle != 0 && info_version() == before_idle, "idle ticks do not rewrite the session info");

        // 2. One child ends: the window follows.
        host.enqueue_stdout("alpha", tool_result("tu-1"));
        require(desktop.pump_until([&] {
                    const auto* ag = desktop.shell().agents_for_session(alpha_id);
                    return ag && ag->child_count == 1 && ag->total_agents == 2 && ag->children.size() == 1 &&
                           ag->children[0].label == "survey the sync";
                }),
                "the window follows a child's end");

        // 3. The turn ends with usage: tokens, context and cost reach the window as numbers.
        enqueue_result_with_usage(host, "alpha");
        require(desktop.pump_until([&] {
                    const auto* m = desktop.shell().meter_for_session(alpha_id);
                    return m && m->input_tokens == 1200 && m->output_tokens == 340;
                }),
                "alpha's usage reached the window");
        const auto* meter = desktop.shell().meter_for_session(alpha_id);
        require(meter->cached_read_tokens == 900 && meter->cached_write_tokens == 60 &&
                    meter->context_used == 41000 && meter->context_size == 200000,
                "cache tokens and context reached the window exactly");
        require(meter->has_cost && meter->cost_ten_thousandths == 125,
                "the cost reached the window in ten-thousandths of a dollar, rounded as v1 rounds it");
        require(meter->harness == "claude" &&
                    meter->account == server.drivers().session(std::to_string(alpha_id))->config.account,
                "the meter names the session's harness and account");
        require(desktop.shell().meter_for_session(beta_id) == nullptr, "alpha's usage did not reach beta");
        require(desktop.pump_until([&] {
                    const auto* ag = desktop.shell().agents_for_session(alpha_id);
                    return ag && ag->child_count == 1 && ag->total_agents == 1;
                }),
                "with the turn closed, the one child still at work is the only agent");

        // 4. The last child ends: no agents at work.
        host.enqueue_stdout("alpha", tool_result("tu-2"));
        require(desktop.pump_until([&] { return desktop.shell().agents_for_session(alpha_id) == nullptr; }),
                "the window holds no agents at work once the last child ended");

        // The goal its harness says it holds reaches the window and its scripts, and goes when it is met (v1
        // SessionInfo::goal). The harness holding none, there is no record.
        const auto shown_goal = [&](std::uint64_t sid) {
            const auto g = sync::read_replicated_session_goal(*desktop.window_sync(), sid);
            return g ? g->goal : std::string();
        };
        const auto goal_record = [&] { return server.store().get(sync::kKindSessionGoal, std::to_string(alpha_id)); };
        require(!goal_record().has_value(), "no goal, no record");
        host.enqueue_stdout(
            "alpha", R"({"type":"system","subtype":"local_command_output","content":"Goal set: every test passes"})");
        require(desktop.pump_until([&] { return shown_goal(alpha_id) == "every test passes"; }),
                "the goal the harness holds reached the window");
        require(shown_goal(beta_id).empty(), "alpha's goal did not reach beta");
        require(sync::record_facts_json(sync::kKindSessionGoal, *goal_record()).value_or("").find(
                    R"("goal":"every test passes")") != std::string::npos,
                "a script reads the goal");
        const auto goal_version = goal_record()->version;
        desktop.pump(16);
        require(goal_record()->version == goal_version, "idle ticks do not rewrite the goal");
        host.enqueue_stdout("alpha", R"({"type":"active_goal","value":null})");
        require(desktop.pump_until([&] { return shown_goal(alpha_id).empty(); }), "a goal that is met leaves the window");
        require(!goal_record().has_value(), "and its record goes");

        // /model changes what the session is: the info record is rewritten and the window follows.
        const auto before_model = info_version();
        desktop.type_and_submit(alpha, "/model m2 high");
        require(desktop.pump_until([&] {
                    const auto i = sync::read_replicated_session_info(*desktop.window_sync(), alpha_id);
                    return i && i->model == "m2" && i->effort == "high";
                }),
                "/model reached the window's session info");
        require(info_version() > before_model, "/model rewrote the session info");
    }

    // 5. A window that connects afresh gets the same facts from the server's records.
    {
        Desktop again(server, config);
        require(again.pump_until([&] {
                    const auto* m = again.shell().meter_for_session(alpha_id);
                    return m && m->input_tokens == 1200 && m->has_cost && m->cost_ten_thousandths == 125;
                }),
                "a new window reads alpha's usage");
        require(again.shell().agents_for_session(alpha_id) == nullptr, "a new window reads no agents at work");
    }
    require(alpha_sends == 1, "no prompt was sent twice");

    // 6. A meter record that goes leaves the window too (as an agents record does).
    {
        Desktop third(server, config);
        require(third.pump_until([&] { return third.shell().meter_for_session(alpha_id) != nullptr; }),
                "the window holds alpha's usage");
        auto tx = server.store().begin();
        require(tx->erase(sync::kKindSessionMeter, std::to_string(alpha_id)).is_ok(), "erase the meter record");
        require(tx->commit().is_ok(), "commit the erase");
        require(third.pump_until([&] { return third.shell().meter_for_session(alpha_id) == nullptr; }),
                "the window dropped alpha's usage once its record went");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_usage_and_child_agents_reach_the_window(argv[1]);
        std::cout << "desktop session facts: usage and child agents reach the window: 6/6 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
