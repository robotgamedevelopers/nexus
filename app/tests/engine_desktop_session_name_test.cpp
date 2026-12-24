// Swap row t-sp-window-data: a session's own name (v1.0.80 SessionInfo::name, set by /name;
// src/sync/sessions.h) reaches the window through the record kinds the server really exposes
// (engine/window_record_kinds.h), not a test's own list. Before this, the server wrote session_name but
// neither of its window lists named it, so the window never saw a name the person gave.
#include "desktop_test_harness.h"
#include "app/engine/window_record_kinds.h"
#include "app/sync/session_info.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::require;
using nexus::app::test::write_roster_fixtures;

void test_the_lists() {
    using KindList = bool (*)(std::string_view);
    for (const KindList list : {KindList{&engine::local_window_record_kind}, KindList{&engine::remote_window_record_kind}}) {
        require(list(sync::kKindSessionName), "both windows read session_name");
        for (std::string_view kind : {"roster", "sprint", sync::kKindSessionCursor, sync::kKindSessionMeter,
                                      sync::kKindSessionAgents, sync::kKindSessionStatus,
                                      sync::kKindSessionTranscript, sync::kKindSessionPromptQueue,
                                      sync::kKindSessionInfo, sync::kKindSessionCredits,
                                      sync::kKindSessionGoal, sync::kKindSessionCompacting,
                                      sync::kKindModelCatalog, sync::kKindArchivedSession}) {
            require(list(kind), "both windows read every projected session kind");
        }
        // Raw driver, bus and outbox records never reach a window.
        for (std::string_view kind : {std::string_view(sync::kKindPromptOutbox), std::string_view(sync::kKindSessionWaits),
                                      drivers::DriverSessionManager::kSessionKind,
                                      std::string_view(engine::ui_layer_store::kHistoryKind)}) {
            require(!list(kind), "no window reads raw driver, wait, outbox or layer-history records");
        }
    }
    require(engine::local_window_record_kind(engine::ui_layer_store::kLayerKind) &&
                !engine::remote_window_record_kind(engine::ui_layer_store::kLayerKind),
            "only the local window reads the person's window layer");
    require(engine::remote_window_record_kind("fleet_machine") && !engine::local_window_record_kind("fleet_machine"),
            "only the remote window reads the fleet's machines, as before");
}

void submit(Desktop& desktop, std::uint64_t sid, const std::string& text) {
    std::uint64_t seq = 0;
    const auto payload = sync::encode_submit_prompt_payload({std::to_string(sid), text});
    require(desktop.window_sync()->send_command(sync::kCmdSessionSubmitPrompt, payload, &seq).is_ok(),
            "the window sent the command");
    require(desktop.pump_until([&] { return desktop.window_sync()->take_command_result(seq).has_value(); }),
            "the server answered the command");
}

void test_name_reaches_the_window(const char* repo_root) {
    Scratch state("nexus-session-name");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f2";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        Desktop desktop(server, config, nullptr, engine::local_window_record_kind);
        alpha_id = desktop.tab("alpha").session_id;
        beta_id = desktop.tab("beta").session_id;
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id, "alpha and beta have distinct sessions");

        // The person names alpha's session: the server's own record, through the server's own list.
        submit(desktop, alpha_id, "/name Store survey");
        require(desktop.pump_until([&] {
                    return sync::read_replicated_session_name(*desktop.window_sync(), alpha_id) == "Store survey";
                }),
                "the session's name reached the window");
        require(desktop.shell().session_menu_label(*desktop.window_sync(), alpha_id, "unnamed") == "Store survey",
                "the session menu shows the name");
        require(sync::read_replicated_session_name(*desktop.window_sync(), beta_id) != "Store survey",
                "alpha's name did not reach beta");

        // A rename replaces it; clear takes it away.
        submit(desktop, alpha_id, "/name Sync survey");
        require(desktop.pump_until([&] {
                    return sync::read_replicated_session_name(*desktop.window_sync(), alpha_id) == "Sync survey";
                }),
                "a rename reached the window");
        submit(desktop, alpha_id, "/name clear");
        require(desktop.pump_until([&] {
                    return !desktop.window_sync()->get(sync::kKindSessionName, std::to_string(alpha_id)).has_value();
                }),
                "a cleared name left the window");
        // The person types /name in the composer and presses Enter: the same name reaches the window.
        desktop.type_and_submit(desktop.tab("alpha"), "/name Typed survey");
        require(desktop.pump_until([&] {
                    return sync::read_replicated_session_name(*desktop.window_sync(), alpha_id) == "Typed survey";
                }),
                "a /name typed in the window's composer reached the window");
        submit(desktop, alpha_id, "/name Store survey");
        // /name alone: the server's answer in the conversation, where it stays (v1.0.80 conversation.star:205).
        desktop.type_and_submit(desktop.tab("alpha"), "/name");
        const auto answered = [&](Desktop& in) {
            const auto* t = in.transcript(alpha_id);
            if (t == nullptr) return false;
            for (const auto& e : t->committed_entries())
                if (e.text == "**Name**\nStore survey") return true;
            return false;
        };
        require(desktop.pump_until([&] { return answered(desktop); }), "/name is answered with the name");
        submit(desktop, alpha_id, "/usage");
        desktop.pump();
        require(answered(desktop), "and the answer stays");
    }

    // A window that connects afresh reads the name.
    {
        Desktop again(server, config, nullptr, engine::local_window_record_kind);
        require(again.pump_until([&] {
                    return sync::read_replicated_session_name(*again.window_sync(), alpha_id) == "Store survey";
                }),
                "a new window reads the session's name");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_the_lists();
        test_name_reaches_the_window(argv[1]);
        std::cout << "desktop session name: the server's window lists carry it: 2/2 parts passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
