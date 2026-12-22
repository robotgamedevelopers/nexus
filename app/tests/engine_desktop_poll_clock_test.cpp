// The engine's driver-poll slice is timed by the engine's injected clock (EngineConfig::clock_override), never by
// real time. Three live drivers; the test reads each tick's slice from the engine itself:
//   held clock      - every tick visits the whole roster and never reaches the time budget, tick after tick;
//   moved clock     - a driver read that moves the clock past the budget ends the slice after that one driver,
//                     and the next tick goes on with the next driver, round the roster in order.
// Before the engine read its injected clock here, the "moved" phase visited all three drivers in one slice (the
// real clock had not moved 2 ms), and how many a slice visited on a loaded machine was left to chance.
#include "desktop_test_harness.h"

#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr const char* kSeats[] = {"alpha", "beta", "gamma"};

std::string prompt_for(std::string_view seat) { return "Poll clock turn for " + std::string(seat) + "."; }

std::size_t roster_size(engine::UnifiedServerEngine& server) {
    std::set<std::string> seen;
    std::string id = server.drivers().next_session_id("");
    while (!id.empty() && seen.insert(id).second) id = server.drivers().next_session_id(id);
    return seen.size();
}

void test_poll_budget_follows_injected_clock(const char* repo_root) {
    Scratch state("nexus-poll-clock");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":true}]})");

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (line.find(prompt_for(seat)) == std::string_view::npos) return {};
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"poll-)" +
                seat + R"("}}})",
            make_text_delta("streaming "),
        };
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8a1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    Desktop desktop(server, config);

    for (const char* seat : kSeats) {
        const auto tab = desktop.tab(seat);
        desktop.type_and_submit(tab, prompt_for(seat));
        require(wait_for_stream(desktop, tab.session_id) != nullptr, "each seat's driver streams its turn");
    }
    require(host.spawned_specs().size() == 3 && host.seat_alive("alpha") && host.seat_alive("beta") &&
                host.seat_alive("gamma"),
            "three live mock drivers");

    const std::size_t sessions = roster_size(server);
    require(sessions >= 3 && sessions <= engine::DriverPolling::kSessionsPerTick,
            "the roster fits one slice, so only the budget can cut a slice short");
    const auto budget_ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(engine::DriverPolling::kTimePerTick).count());

    // Held clock: never cut by the budget, however long the machine takes.
    std::vector<std::string> reads;
    host.set_on_read([&](const std::string& seat) { reads.push_back(seat); });
    for (int tick = 0; tick < 40; ++tick) {
        reads.clear();
        (void)server.tick_bus();
        const auto slice = server.last_driver_poll_slice();
        require(!slice.time_budget_reached, "a held injected clock never reaches the poll budget");
        require(slice.visited == sessions, "a held injected clock visits the whole roster every tick");
        require(std::set<std::string>(reads.begin(), reads.end()).size() == 3,
                "every live driver is read in each held-clock tick");
    }

    // Moved clock: the driver read that passes the budget ends the slice; the next tick takes the next driver.
    host.set_on_read([&](const std::string& seat) {
        reads.push_back(seat);
        clock.advance(budget_ms + 1);
    });
    std::vector<std::string> order;
    for (int tick = 0; tick < 6; ++tick) {
        reads.clear();
        (void)server.tick_bus();
        const auto slice = server.last_driver_poll_slice();
        require(slice.time_budget_reached, "moving the injected clock past the budget ends the slice");
        require(reads.size() == 1, "the slice ends after the one driver whose read spent the budget");
        require(slice.visited >= 1 && slice.visited < sessions, "a slice cut by the budget visits less than the roster");
        order.push_back(reads.front());
    }
    for (std::size_t i = 3; i < order.size(); ++i) {
        require(order[i] == order[i - 3], "budget-cut slices go round the three drivers in a fixed order");
    }
    require(std::set<std::string>(order.begin(), order.begin() + 3).size() == 3,
            "budget-cut slices reach every driver in turn");

    // Held again: whole slices again.
    host.set_on_read({});
    (void)server.tick_bus();
    require(!server.last_driver_poll_slice().time_budget_reached &&
                server.last_driver_poll_slice().visited == sessions,
            "holding the clock again restores whole slices");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_poll_budget_follows_injected_clock(argv[1]);
        std::cout << "desktop poll clock: the driver-poll budget follows the injected clock: passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
