#include "desktop_test_harness.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

void test_clear_while_signed_out(const char* repo_root) {
    constexpr std::string_view first_prompt = "Prompt before signing out";
    constexpr std::string_view queued_prompt = "Prompt queued before signing out";
    Scratch state("nexus-clear");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned prompt_sends = 0;
    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find(first_prompt) != std::string_view::npos ||
            line.find(queued_prompt) != std::string_view::npos ||
            line.find("/clear") != std::string_view::npos) {
            ++prompt_sends;
        }
        return {};
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b842";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.login_reaches_drivers = false;   // no secret is asked for here: its dialog, over the composer, has its own tests

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

    const auto session_id = [&] {
        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        const auto id = alpha.session_id;
        const auto sid = std::to_string(id);
        const auto* initial = server.drivers().session(sid);
        require(initial != nullptr, "alpha driver session exists");
        auto driver_config = initial->config;
        driver_config.harness = drivers::Harness::Mock;
        require(server.drivers().create_or_update_session(std::move(driver_config)).is_ok(),
                "switch alpha session harness to Mock");

        desktop.type_and_submit(alpha, first_prompt);
        desktop.type_and_submit(alpha, queued_prompt);
        require(desktop.pump_until([&] {
                    const auto* snap = server.drivers().session(sid);
                    return snap && snap->open_turn == 1 && snap->queue.size() == 1 &&
                           prompt_sends == 1;
                }),
                "one prompt is open and another is waiting");

        drivers::proto::Error error;
        error.turn = 1;
        error.code = drivers::proto::ErrorCode::NoCredential;
        error.cause = "Account expired";
        host.enqueue_stdout("alpha", drivers::proto::encode_driver_message(error));
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* snap = server.drivers().session(sid);
                    const auto* status = desktop.shell().session_status_for(id);
                    const auto* view = desktop.transcript(id);
                    return snap && snap->open_turn == 0 && snap->queue.size() == 1 &&
                           snap->sign_in_held && status && status->sign_in_held &&
                           view && !view->committed_entries().empty();
                }),
                "signed-out window still shows history and the server holds the queued prompt");

        desktop.type_and_submit(alpha, "/clear");
        require(desktop.pump_until([&] {
                    const auto* snap = server.drivers().session(sid);
                    const auto* status = desktop.shell().session_status_for(id);
                    const auto* view = desktop.transcript(id);
                    return snap && snap->sign_in_held && snap->open_turn == 0 &&
                           snap->queue.empty() && snap->transcript.empty() &&
                           status && status->sign_in_held &&
                           (!view || (view->committed_entries().empty() && view->streaming_text().empty()));
                }),
                "/clear removed the server history and queued prompt while sign-in remained held");
        return id;
    }();

    Desktop reconnected(server, config);
    const auto alpha = reconnected.tab("alpha");
    require(alpha.session_id == session_id, "/clear kept the session identity");
    reconnected.select(alpha);
    const auto* status = reconnected.shell().session_status_for(session_id);
    const auto* view = reconnected.transcript(session_id);
    require(status && status->sign_in_held &&
                (!view || (view->committed_entries().empty() && view->streaming_text().empty())) &&
                prompt_sends == 1 && host.spawned_specs().size() == 1,
            "reconnect sees the cleared conversation without signing in or sending to the driver");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_clear_while_signed_out(argv[1]);
        std::cout << "desktop /clear while signed out passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
