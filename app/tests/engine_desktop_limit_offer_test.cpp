// The limit choice's facts reach the window's state, through the real engine, ServerSync and WindowSync (port piece D1;
// v1.0.80 src/sync/hub.cpp offerLimitChoice, src/frame_host.cpp currentLimit): Claude says Fable's week is used up, and
// the state names the next account that may take the work and the model to fall back to; what may be offered changes with
// the accounts, the policy changes while nexus runs, and a choice made takes the offer away.
#include "desktop_test_harness.h"

#include "app/drivers/credits.h"
#include "app/engine/window_state.h"
#include "app/sync/session_info.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;
using test::Desktop;
using test::PerSessionMockHost;
using test::Scratch;
using test::require;

constexpr char kPolicy[] = "scripts/policy/after_limit.star";

bool has(const std::string& json, std::string_view needle) { return json.find(needle) != std::string::npos; }

void run(const char* repo_root) {
    Scratch state("nexus-limit-offer");
    test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["one","metered","two","three","other"],"default":"one","limit":true},{"name":"boss","accounts":["one"],"admin":true}]})");
    test::write_fixture(state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"one","provider":"claude","billing":"subscription"},)"
        R"({"name":"metered","provider":"claude","billing":"api"},{"name":"two","provider":"claude","billing":"subscription"},)"
        R"({"name":"three","provider":"claude","billing":"subscription"},{"name":"other","provider":"codex","billing":"subscription"}]})");
    const fs::path game = state.path / "game-copy";
    fs::create_directories(game);
    fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);

    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d9";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("server: " + opened.what);
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    desktop.select(alpha);
    const auto session = [&] {
        return engine::window_sections::session({desktop.shell(), desktop.window_sync()});
    };
    const auto shows = [&](std::string_view offer) { return desktop.pump_until([&] { return has(session(), offer); }); };
    require(!has(session(), "limit_offer"), "nothing is offered of a session at no limit");

    // 1. At Fable's limit: the next subscription of Claude's in link order, and opus on this one.
    desktop.type_and_submit(alpha, "go");
    host.enqueue_stdout("alpha",
        R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"seven_day_fable"}})");
    host.enqueue_stdout("alpha", R"({"type":"result","subtype":"success","is_error":true,"result":"limit reached"})");
    require(shows(R"("owner":"one","account":"two","model":"opus","waiting":false,"connected":true})"),
            "the state offers account two and opus");
    const auto version = [&] {
        const auto rec = server.store().get(sync::kKindSessionLimit, std::to_string(alpha.session_id));
        return rec ? rec->version : 0u;
    };
    const auto before = version();
    desktop.pump(16);
    require(before != 0 && version() == before, "idle ticks write nothing");

    // 2. Account two is known to be out: the one after it. Out itself: no account.
    const auto now_s = clock.now_ms() / 1000;
    require(drivers::CreditsBook::record_out(server.store(), "two", now_s + 600).is_ok(), "two is out");
    require(shows(R"("account":"three","model":"opus")"), "three is offered");
    require(drivers::CreditsBook::record_out(server.store(), "three", now_s + 600).is_ok(), "three is out");
    require(shows(R"("account":"","model":"opus")"), "and no account when none is left");

    // 3. The policy changes while nexus runs; one that names what cannot be offered offers nothing.
    const auto policy = [&](const std::string& body, int seconds) {
        const fs::path path = game / kPolicy;
        const auto stamp = fs::last_write_time(path);
        test::write_fixture(path, body);
        fs::last_write_time(path, stamp + std::chrono::seconds(seconds));
        bool changed = false;
        const auto reload = server.reload_starlark_if_changed(&changed);
        require(changed && reload.ok, "the edited policy loaded with no restart");
    };
    policy("def account_after_limit(context):\n    return \"other\"\ndef model_after_limit(context):\n    return \"sonnet\"\n", 2);
    require(shows(R"("account":"","model":"sonnet")"), "the new policy's model, and not the account it may not name");
    policy("def account_after_limit(context):\n    return None\ndef model_after_limit(context):\n    return None\n", 4);
    require(shows(R"("account":"","model":"")"), "a pause with nothing to choose is still shown");

    // 4. Another model is the person's choice: the offer goes, from the store too.
    desktop.type_and_submit(alpha, "/model opus");
    require(desktop.pump_until([&] { return !has(session(), "limit_offer"); }), "the offer is gone");
    require(!server.store().get(sync::kKindSessionLimit, std::to_string(alpha.session_id)), "and its record");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop limit offer: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
