#include "desktop_test_harness.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_fixture;
using nexus::app::test::write_roster_fixtures;

constexpr char kPrompt1[] = "Turn one before hot-reload.";
constexpr char kPartial1[] = "Turn one ";
constexpr char kTail1[] = "ready.";
constexpr char kAnswer1[] = "Turn one ready.";

constexpr char kPrompt2[] = "Turn two after clean reload.";
constexpr char kPartial2[] = "Turn two ";
constexpr char kTail2[] = "reloaded.";
constexpr char kAnswer2[] = "Turn two reloaded.";

constexpr char kPrompt3[] = "Turn three after broken reload rollback.";
constexpr char kPartial3[] = "Turn three ";
constexpr char kTail3[] = "survived.";
constexpr char kAnswer3[] = "Turn three survived.";

std::string read_file(const fs::path& p) {
    std::ifstream in(p);
    require(static_cast<bool>(in), "cannot read Starlark file");
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_starlark_with_mtime_bump(const fs::path& p, std::string_view contents, int bump_seconds) {
    const auto prev_time = fs::last_write_time(p);
    write_fixture(p, contents);
    fs::last_write_time(p, prev_time + std::chrono::seconds(bump_seconds));
}

void require_turns(const Desktop& desktop,
                   std::uint64_t alpha_id,
                   std::size_t expected_turns,
                   const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == expected_turns * 2, context);
    if (expected_turns >= 1) {
        require(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == kPrompt1 &&
                    entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed &&
                    entries[1].text == kAnswer1,
                context);
    }
    if (expected_turns >= 2) {
        require(entries[2].kind == window::TranscriptEntryKind::Person && entries[2].text == kPrompt2 &&
                    entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed &&
                    entries[3].text == kAnswer2,
                context);
    }
    if (expected_turns >= 3) {
        require(entries[4].kind == window::TranscriptEntryKind::Person && entries[4].text == kPrompt3 &&
                    entries[5].kind == window::TranscriptEntryKind::Ai && entries[5].closed &&
                    entries[5].text == kAnswer3,
                context);
    }
}

void test_desktop_starlark_reload_and_rollback(const char* repo_root) {
    Scratch state("nexus-star-reload");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    // Copy scripts/ tree into scratch so hot-reload edits never touch the repo tree.
    const fs::path game_copy_root = state.path / "game-copy";
    fs::create_directories(game_copy_root);
    fs::copy(fs::path(repo_root) / "scripts", game_copy_root / "scripts", fs::copy_options::recursive);
    const fs::path dashboard_star = game_copy_root / "scripts/sprint/dashboard.star";
    const std::string original_dashboard = read_file(dashboard_star);

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kPrompt1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"star-m1"}}})",
                make_text_delta(kPartial1),
            };
        }
        if (line.find(kPrompt2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"star-m2"}}})",
                make_text_delta(kPartial2),
            };
        }
        if (line.find(kPrompt3) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"star-m3"}}})",
                make_text_delta(kPartial3),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = game_copy_root.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ee";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    const std::string clean_v2_dashboard =
        original_dashboard + "\n# clean hot-reload v2\ndef _desktop_hot_reload_probe():\n    return 2\n";

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        require(server.loaded_starlark_modules() > 0 && server.starlark_last_error().empty(),
                "initial Starlark bundle loaded cleanly");

        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        require(alpha_id != 0, "alpha primary session provisioned");

        // 1. Complete Turn 1 and verify active frame renders cleanly.
        desktop.type_and_submit(alpha, kPrompt1);
        require(sends == 1 && host.spawned_specs().size() == 1, "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kPartial1),
                "turn 1 partial streamed");
        enqueue_completion(host, "alpha", kTail1, kAnswer1);
        desktop.pump();
        desktop.render_once();
        require_turns(desktop, alpha_id, 1, "turn 1 settled before hot-reload");

        // 2. Clean Starlark bundle hot-reload -> frame renders, focus & Turn 1 survive, Turn 2 completes.
        write_starlark_with_mtime_bump(dashboard_star, clean_v2_dashboard, 2);
        bool srv_changed = false;
        const auto srv_reload = server.reload_starlark_if_changed(&srv_changed);
        require(srv_changed && srv_reload.ok && srv_reload.generation >= 2 &&
                    server.starlark_last_error().empty(),
                "server clean Starlark hot-reload succeeded and bumped generation");

        bool win_changed = false;
        const auto win_reload = desktop.window().reload_starlark_if_changed(&win_changed);
        require(win_changed && win_reload.ok && desktop.window().starlark_last_error().empty(),
                "window clean Starlark hot-reload succeeded");

        desktop.pump();
        desktop.render_once();
        require(desktop.selected_session() == alpha_id,
                "alpha tab selection and composer focus survived clean reload");
        require_turns(desktop, alpha_id, 1, "turn 1 transcript survived clean reload");

        desktop.type_and_submit(alpha, kPrompt2);
        require(sends == 2 && host.spawned_specs().size() == 1,
                "turn 2 reused live driver after clean reload");
        const auto* st2 = wait_for_stream(desktop, alpha_id);
        require(st2 && is_visible_stream_prefix(st2->streaming_text(), kPartial2),
                "turn 2 partial streamed after clean reload");
        enqueue_completion(host, "alpha", kTail2, kAnswer2);
        desktop.pump();
        require_turns(desktop, alpha_id, 2, "turn 2 settled after clean reload");

        // 3. Broken/syntax-error Starlark bundle reload -> rollback to last good generation, zero crash.
        const std::string broken_dashboard =
            clean_v2_dashboard + "\ndef broken_syntax( ::: !!!\n";
        write_starlark_with_mtime_bump(dashboard_star, broken_dashboard, 4);

        bool bad_srv_changed = false;
        const auto bad_srv_reload = server.reload_starlark_if_changed(&bad_srv_changed);
        require(!bad_srv_changed && !bad_srv_reload.ok && !server.starlark_last_error().empty(),
                "server rejected broken Starlark reload with error");
        require(bad_srv_reload.generation == srv_reload.generation,
                "server rolled back to last good Starlark generation");

        bool bad_win_changed = false;
        const auto bad_win_reload = desktop.window().reload_starlark_if_changed(&bad_win_changed);
        require(!bad_win_changed && !bad_win_reload.ok && !desktop.window().starlark_last_error().empty(),
                "window rejected broken Starlark reload with error");

        desktop.pump();
        desktop.render_once();
        require(desktop.selected_session() == alpha_id,
                "alpha focus survived broken reload rollback");
        require_turns(desktop, alpha_id, 2, "turns 1-2 survived broken reload rollback");

        // Turn 3 still submits and completes cleanly after broken reload rollback.
        desktop.type_and_submit(alpha, kPrompt3);
        require(sends == 3 && host.spawned_specs().size() == 1,
                "turn 3 reused live driver after broken reload rollback");
        const auto* st3 = wait_for_stream(desktop, alpha_id);
        require(st3 && is_visible_stream_prefix(st3->streaming_text(), kPartial3),
                "turn 3 partial streamed after broken reload rollback");
        enqueue_completion(host, "alpha", kTail3, kAnswer3);
        desktop.pump();
        require_turns(desktop, alpha_id, 3, "turn 3 settled after broken reload rollback");
    }

    // Restore clean v2 bundle on disk before full server + desktop reopen.
    write_starlark_with_mtime_bump(dashboard_star, clean_v2_dashboard, 6);
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.render_once();

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        require_turns(desktop, alpha_id, 3, "reopened desktop preserved all 3 turns verbatim");
        require(sends == 3 && host.spawned_specs().size() == 1,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_starlark_reload_and_rollback(argv[1]);
        std::cout << "desktop Starlark hot-reload, broken-reload rollback, and 3-turn reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
