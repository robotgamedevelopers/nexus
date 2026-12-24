// Swap row t-sp-window-data, part 7: the dashboards a server offers (v1.0.80 src/sync/dashboards.h; the sprint
// tab is one of them) reach the window from the server's config, through the real UnifiedServerEngine, ServerSync
// and WindowSync. (The window's Starlark reads them with sync_facts("dashboards"), app/sync/sync_facts.cpp.)
#include "desktop_test_harness.h"
#include "app/engine/dashboard_tabs.h"
#include "app/engine/window_state.h"
#include "app/sync/dashboards.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::require;
using nexus::app::test::write_fixture;
using nexus::app::test::write_roster_fixtures;

std::vector<sync::Dashboard> window_dashboards(Desktop& desktop) {
    return sync::read_replicated_dashboards(*desktop.window_sync()).value_or(std::vector<sync::Dashboard>{});
}

void test_dashboards_reach_the_window(const char* repo_root) {
    Scratch state("nexus-dashboards");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f4";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    const std::vector<sync::Dashboard> two = {
        {"Sprint", "https://sprint.example.test/board", "sprint"},
        {"Fleet", "http://fleet.example.test:8080/", ""},
    };

    // 1. No config: no dashboards, as v1's default.
    {
        engine::UnifiedServerEngine server(config);
        if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
        Desktop desktop(server, config);
        require(window_dashboards(desktop).empty(), "no config, no dashboards");
    }

    // 2. The config names two (and one a window cannot show): the window holds the two, in order.
    write_fixture(state.path / "config",
                  "machine studio\n"
                  "dashboard id=sprint https://sprint.example.test/board Sprint\n"
                  "dashboard file:///etc/passwd Bad\n"
                  "dashboard http://fleet.example.test:8080/ Fleet\n");
    {
        engine::UnifiedServerEngine server(config);
        if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
        Desktop desktop(server, config);
        require(desktop.pump_until([&] { return window_dashboards(desktop) == two; }),
                "the window holds the config's dashboards in order, without the one it cannot show");
        // Their tabs stand at the head of the strip, each with its page's address and profile, and the first shows.
        const auto titles = [&] {
            std::string out;
            for (const auto& tab : desktop.shell().tab_strip().tabs()) out += tab.title + " ";
            return out;
        };
        require(desktop.pump_until([&] { return titles() == "Sprint Fleet alpha "; }), ("a tab for each: " + titles()).c_str());
        const std::string shown =
            engine::window_state_json(engine::WindowStateInput{desktop.shell(), desktop.window_sync(), 1000.0f, 700.0f});
        require(shown.find(R"("title":"Sprint","url":"https://sprint.example.test/board","profile":"sprint")") != std::string::npos &&
                    shown.find(R"("title":"Fleet","url":"http://fleet.example.test:8080/","profile":"Fleet")") != std::string::npos,
                ("the game reads each one's address and profile: " + shown).c_str());
        // The one that showed when the window closed shows when it opens again, on a server that still lists it.
        auto kept = config;
        kept.roster_selection_path = (state.path / "l6-roster-selection.bin").string();
        const auto showing = [](Desktop& window) {
            const auto* tab = window.shell().tab_strip().active_tab();
            return tab != nullptr ? tab->title : std::string();
        };
        const auto choose = [&](const char* title) {
            Desktop window(server, kept);
            const std::string began = showing(window);
            for (const auto& tab : window.shell().tab_strip().tabs()) {
                if (tab.title == title) require(window.shell().select_tab(tab.tab_id, 1.0).is_ok(), "a tab is chosen");
            }
            nexus::core::interface::Input passing;   // the window keeps what shows at the next input
            passing.kind = nexus::core::interface::InputKind::pointer_move;
            window.window().route_input(passing);
            require(showing(window) == title, "and shows");
            return began;
        };
        require(choose("Fleet") == "alpha", "the first AI shows at first, not a dashboard");
        require(choose("alpha") == "Fleet", "the second dashboard, chosen, is the one that shows again");
        require(choose("Sprint") == "alpha", "and so is an AI's tab after it");
        require(choose("Sprint") == "Sprint", "and the first dashboard after that");
    }

    // 3. A config that is there but cannot be read leaves the stored list alone (v1 stopped the server).
#if !defined(_WIN32)
    if (::geteuid() != 0) {
        namespace fs = std::filesystem;
        fs::permissions(state.path / "config", fs::perms::none);
        {
            engine::UnifiedServerEngine server(config);
            if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
            std::vector<sync::Dashboard> stored;
            const auto rec = server.store().get(sync::kKindDashboards, sync::kDashboardsKey);
            require(rec && sync::decode_dashboards_record(rec->value, stored) && stored == two,
                    "an unreadable config keeps the stored dashboards");
        }
        fs::permissions(state.path / "config", fs::perms::owner_read | fs::perms::owner_write);
    }
    // The same for a config whose read fails after it opened (a directory in its place).
    {
        namespace fs = std::filesystem;
        fs::remove(state.path / "config");
        fs::create_directory(state.path / "config");
        {
            engine::UnifiedServerEngine server(config);
            if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
            std::vector<sync::Dashboard> stored;
            const auto rec = server.store().get(sync::kKindDashboards, sync::kDashboardsKey);
            require(rec && sync::decode_dashboards_record(rec->value, stored) && stored == two,
                    "a config whose read fails keeps the stored dashboards");
        }
        fs::remove(state.path / "config");
    }
#endif

    // 4. The config no longer names any: the record goes.
    write_fixture(state.path / "config", "machine studio\n");
    {
        engine::UnifiedServerEngine server(config);
        if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
        require(!server.store().get(sync::kKindDashboards, sync::kDashboardsKey).has_value(),
                "a config with no dashboards clears the record");
        Desktop desktop(server, config);
        require(window_dashboards(desktop).empty(), "the window holds no dashboards");
        const auto& tabs = desktop.shell().tab_strip().tabs();
        require(tabs.size() == 1 && tabs.front().title == "alpha" && desktop.shell().tab_strip().active_tab_id() == tabs.front().tab_id,
                "nor a tab for one: the first AI's stands first, and shows");
    }
}

// The AIs stand in the order ais.json has them, not in their names'.
void test_ais_stand_as_the_server_lists_them(const char* repo_root) {
    Scratch state("nexus-ai-order");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"zed","accounts":["fixture"],"admin":true},)"
                                      R"({"name":"alpha","accounts":["fixture"]},{"name":"mid","accounts":["fixture"]}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f5";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
    const auto order = [](Desktop& window) {
        std::string out;
        for (const auto& tab : window.shell().tab_strip().tabs()) out += tab.title + " ";
        return out;
    };
    std::vector<std::uint8_t> handed;
    {
        Desktop desktop(server, config);
        require(order(desktop) == "zed alpha mid ", ("as ais.json has them: " + order(desktop)).c_str());
        require(desktop.shell().tab_strip().active_tab()->title == "zed", "and the first shows");
        // As an older window had them, in the order of their names, replaced live by this one.
        require(desktop.shell().tab_strip().move_tab(desktop.tab("zed").tab_id, 2).is_ok() && order(desktop) == "alpha mid zed ",
                "by name");
        require(desktop.window().save_handover(handed).ok(), "handed over");
    }
    Desktop next(server, config, &handed);
    require(order(next) == "zed alpha mid ", ("put in the server's order: " + order(next)).c_str());
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_dashboards_reach_the_window(argv[1]);
        test_ais_stand_as_the_server_lists_them(argv[1]);
        std::cout << "desktop dashboards: the server config's dashboards reach the window: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
