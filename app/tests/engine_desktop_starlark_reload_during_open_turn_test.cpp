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

constexpr char kPrompt1[] = "Turn one streaming across a live Starlark reload.";
constexpr char kPartial1A[] = "Turn one before ";
constexpr char kPartial1B[] = "reload and ";
constexpr char kPartial1AB[] = "Turn one before reload and ";
constexpr char kTail1[] = "settled verbatim.";
constexpr char kAnswer1[] = "Turn one before reload and settled verbatim.";

constexpr char kPrompt2[] = "Turn two under reloaded Starlark v2 policy.";
constexpr char kPartial2[] = "Turn two under ";
constexpr char kTail2[] = "reloaded v2.";
constexpr char kAnswer2[] = "Turn two under reloaded v2.";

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

void require_two_turns(const Desktop& desktop, std::uint64_t alpha_id, const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 4 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kPrompt1 &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kAnswer1 &&
                entries[2].kind == window::TranscriptEntryKind::Person &&
                entries[2].text == kPrompt2 &&
                entries[3].kind == window::TranscriptEntryKind::Ai &&
                entries[3].closed && entries[3].text == kAnswer2,
            context);
}

void test_desktop_starlark_reload_during_open_turn(const char* repo_root) {
    Scratch state("nexus-star-open-turn");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const fs::path game_copy_root = state.path / "game-copy";
    fs::create_directories(game_copy_root);
    fs::copy(fs::path(repo_root) / "scripts", game_copy_root / "scripts", fs::copy_options::recursive);
    const fs::path dashboard_star = game_copy_root / "scripts/sprint/dashboard.star";
    const std::string original_dashboard = read_file(dashboard_star);
    const std::string clean_v2_dashboard =
        original_dashboard + "\n# live open-turn reload v2\ndef _desktop_open_turn_v2_probe():\n    return 2\n";

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kPrompt1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"srot-m1"}}})",
                make_text_delta(kPartial1A),
            };
        }
        if (line.find(kPrompt2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"srot-m2"}}})",
                make_text_delta(kPartial2),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = game_copy_root.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80b";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;

    {
        // Phase 1: Boot with initial v1 Starlark bundle and verify clean baseline render.
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        require(server.loaded_starlark_modules() > 0 && server.starlark_last_error().empty(),
                "initial v1 Starlark bundle loaded cleanly");

        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha primary session provisioned");
        desktop.verify_render_clean();

        // Phase 2: Submit Turn 1 and hold mid-stream (open_turn == 1, Pulse cursor).
        desktop.type_and_submit(alpha, kPrompt1);
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kPartial1A),
                "turn 1 streaming initial partial text");
        const auto* drv1 = server.drivers().session(alpha_sid);
        require(drv1 && drv1->open_turn == 1 &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse,
                "turn 1 open_turn == 1 with Pulse cursor before reload");
        desktop.verify_render_clean();

        // Phase 3: Overwrite Starlark policy to v2 and hot-reload WHILE Turn 1 is actively streaming.
        write_starlark_with_mtime_bump(dashboard_star, clean_v2_dashboard, 2);
        bool srv_changed = false;
        const auto srv_reload = server.reload_starlark_if_changed(&srv_changed);
        require(srv_changed && srv_reload.ok && srv_reload.generation >= 2 &&
                    server.starlark_last_error().empty(),
                "server Starlark hot-reload v1 -> v2 succeeded mid-stream");

        bool win_changed = false;
        const auto win_reload = desktop.window().reload_starlark_if_changed(&win_changed);
        require(win_changed && win_reload.ok && desktop.window().starlark_last_error().empty(),
                "window Starlark hot-reload v1 -> v2 succeeded mid-stream");

        desktop.pump();
        desktop.verify_render_clean();

        // Turn 1 must remain open and intact after mid-stream reload.
        const auto* drv_mid = server.drivers().session(alpha_sid);
        const auto* st_mid = desktop.transcript(alpha_id);
        require(drv_mid && drv_mid->open_turn == 1 &&
                    desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse &&
                    st_mid && is_visible_stream_prefix(st_mid->streaming_text(), kPartial1A),
                "mid-stream Starlark reload preserved open turn 1 without abort or delta loss");

        // Stream a second delta after reload and complete Turn 1 cleanly.
        host.enqueue_stdout("alpha", make_text_delta(kPartial1B));
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && is_visible_stream_prefix(v->streaming_text(), kPartial1AB);
                }),
                "post-reload stream delta appended cleanly to open turn 1");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kTail1, kAnswer1);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* v = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           v && v->streaming_text().empty() &&
                           v->committed_entries().size() == 2 &&
                           v->committed_entries()[1].kind == window::TranscriptEntryKind::Ai &&
                           v->committed_entries()[1].closed &&
                           v->committed_entries()[1].text == kAnswer1;
                }),
                "turn 1 settled verbatim with Grey cursor after mid-stream reload");
        desktop.verify_render_clean();

        // Phase 4: Submit Turn 2 under active v2 bundle -> streams & settles cleanly.
        require(server.loaded_starlark_modules() > 0 && server.starlark_last_error().empty() &&
                    desktop.window().starlark_last_error().empty(),
                "reloaded v2 Starlark bundle remains active before turn 2");
        desktop.type_and_submit(alpha, kPrompt2);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return sends == 2u && v &&
                           is_visible_stream_prefix(v->streaming_text(), kPartial2);
                }),
                "turn 2 streamed partial text under reloaded v2 policy");
        enqueue_completion(host, "alpha", kTail2, kAnswer2);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && v->streaming_text().empty() && v->committed_entries().size() == 4;
                }),
                "turn 2 settled cleanly under reloaded v2 policy");
        require_two_turns(desktop, alpha_id, "both turns settled verbatim");
        require(sends == 2u && host.spawned_specs().size() == 1u,
                "both turns ran on 1 live driver process with zero replay");
        desktop.verify_render_clean();
    }

    // Full server + desktop reopen -> both turns preserved verbatim, zero spawns/replay.
    {
        PerSessionMockHost reopen_host([&](const std::string&, std::string_view) -> std::vector<std::string> {
            return {};
        });
        engine::EngineConfig rcfg = config;
        rcfg.driver_process_host_override = &reopen_host;

        engine::UnifiedServerEngine server(rcfg);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        require(server.loaded_starlark_modules() > 0 && server.starlark_last_error().empty(),
                "reopened server loaded v2 Starlark bundle cleanly");
        Desktop desktop(server, rcfg);
        desktop.pump();
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id,
                "reopened roster retained alpha session identity");
        require_two_turns(desktop, alpha_id, "reopened transcript preserved both turns verbatim");
        require(reopen_host.spawned_specs().empty() && sends == 2u && host.spawned_specs().size() == 1u,
                "reopen caused zero driver spawns or duplicate sends");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_starlark_reload_during_open_turn_test <repo-root>");
        }
        test_desktop_starlark_reload_during_open_turn(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_starlark_reload_during_open_turn_test: PASS\n";
    return 0;
}
