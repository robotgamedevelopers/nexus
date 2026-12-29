// A long conversation in the real window over the real server: 30 MB of it, 60,000 entries, as an AI's tab a person has kept
// for months. How long the first picture takes, what the longest turn of the window's loop is while the older entries come
// (the window's process is ended when one takes 5 s: app/engine/application_pair.cpp), how long until all are there, and the
// same while it is scrolled to its top. Prints the figures; fails only where something does not come at all, for a figure
// is worth nothing on a busy machine.
#include "desktop_test_harness.h"

#include "app/drivers/session_record.h"
#include "app/window_prax/prax_painter.h"

#include <chrono>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
using Clock = std::chrono::steady_clock;

constexpr int kEntries = 60'000;
constexpr std::size_t kText = 500;
constexpr std::uint32_t kW = 1280, kH = 800;

double ms_since(Clock::time_point at) { return std::chrono::duration<double, std::milli>(Clock::now() - at).count(); }

void run(const char* repo_root) {
    Scratch state("nexus-long-session");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8e1";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.window_painter = window_prax::make_prax_painter();
    std::string sid;
    {
        engine::UnifiedServerEngine server(config);
        require(server.open().ok(), "a server");
        Desktop desktop(server, config);
        sid = std::to_string(desktop.tab("alpha").session_id);
    }
    {
        const auto files = store::make_os_fs();
        std::unique_ptr<store::Store> held;
        require(store::Store::open(*files, (state.path / "store").string(), store::OpenOptions{}, held).is_ok(), "its store");
        const auto record = drivers::whole_session_record(*held, sid);
        drivers::SessionSnapshot snap;
        require(record && drivers::decode_session_record(store::ByteSpan(record->value), snap).is_ok(), "its session");
        using Item = drivers::SessionSnapshot::TranscriptItem;
        for (int i = 0; i < kEntries; ++i) {
            const bool mine = i % 2 == 0;
            std::string text = (mine ? "Question " : "Answer ") + std::to_string(i) + ": ";
            while (text.size() < kText) text += "a sentence of the usual length about nothing much. ";
            snap.transcript.push_back(Item{mine ? Item::Kind::UserPrompt : Item::Kind::AiText, static_cast<std::uint64_t>(i / 2 + 1), text});
        }
        snap.next_turn = kEntries / 2 + 1;
        drivers::SessionRecords records(*held);
        require(held->transact([&](store::Transaction& tx) { return records.put_whole(tx, snap); }).is_ok(), "30 MB are kept");
    }

    auto at = Clock::now();
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "the server opens");
    std::printf("LONG-SESSION server open %.0f ms\n", ms_since(at));
    at = Clock::now();
    Desktop desktop(server, config);
    const auto id = desktop.tab("alpha").session_id;
    std::vector<std::uint8_t> rgba;
    std::uint64_t frame = 100;
    double longest = 0.0;
    const auto draw = [&] {
        server.pump_sync();
        const auto began = Clock::now();
        require(desktop.window().render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", ++frame, kW, kH, rgba,
                                                     1.0f, nullptr, true).ok(), "a frame");
        longest = std::max(longest, ms_since(began));
    };
    desktop.select(desktop.tab("alpha"));
    draw();
    std::printf("LONG-SESSION first picture %.0f ms after the window opened, its frame %.0f ms\n", ms_since(at), longest);
    longest = 0.0;
    at = Clock::now();
    int frames = 0;
    for (; desktop.window_sync()->history_first(id) > 1 && ms_since(at) < 300'000.0; ++frames) draw();
    require(desktop.window_sync()->history_first(id) == 1, "all of it came");
    draw();
    std::printf("LONG-SESSION all entries after %.0f ms, %d frames, the longest %.0f ms\n", ms_since(at), frames, longest);
    longest = 0.0;
    at = Clock::now();
    for (int i = 0; i < 600; ++i) {
        nexus::core::interface::Input wheel;
        wheel.kind = nexus::core::interface::InputKind::scroll;
        wheel.x = kW * 0.5f;
        wheel.y = kH * 0.4f;
        wheel.dy = 200'000.0f;
        desktop.window().route_input(wheel);
        draw();
    }
    std::printf("LONG-SESSION scrolled up in %.0f ms, 600 frames, the longest %.0f ms\n", ms_since(at), longest);
#if defined(__linux__)
    if (std::FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f) != nullptr)
            if (std::string(line).rfind("VmHWM", 0) == 0) std::printf("LONG-SESSION server and window together %s", line);
        std::fclose(f);
    }
#endif
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the source root");
        run(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
