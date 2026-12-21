// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Where Window A Reconfigures /model & Window B Reconfigures /effort -> Both
// Windows Receive Settings & Execute Turns Under Updated Config + Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      both viewing alpha via desktop_test_harness.h.
//   2. Window A submits /model sonnet high -> driver config updates (model == "sonnet",
//      effort == "high", sends == 0, spawned_specs == 0), BOTH Window A and Window B
//      receive the settings silently with verify_render_clean().
//   3. Window B submits Turn 1 -> both windows observe live stream (is_visible_stream_prefix)
//      & settle (sends == 1, spawned_specs == 1); Window B then submits /effort max ->
//      both windows receive the settings (model == "sonnet", effort == "max", sends == 1),
//      Window A submits Turn 2 -> both windows settle (sends == 2, spawned_specs == 1).
//   4. Full server + desktop reopen preserves model == "sonnet", effort == "max", and all
//      4 settled entries verbatim with zero replay (sends == 2, spawned_specs == 1).
#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

int g_checks = 0;

void check(bool ok, const char* message) {
    ++g_checks;
    test::require(ok, message);
}


sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor || kind == sync::kKindSessionAgents ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        check(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        check(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                          "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
              "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        check(!frame.arena_overflow, "render_active_frame must not overflow arena");
        check(!frame.locked, "render_active_frame must not be locked");
        check(!frame.content_blanked, "render_active_frame must not blank content");
        check(frame.node_count > 0u, "render_active_frame produced layout nodes");
        check(frame.cmd_count > 0u, "render_active_frame produced draw commands");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        check(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        check(window_.shell().focused_composer_session() == t.session_id,
              "selected AI tab composer owns focus on window peer");
    }

    void type_and_enter(const window::TabState& t, std::string_view prompt) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        check(window_.shell().draft_for_session(t.session_id).text == prompt,
              "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        window_.route_input(enter);
    }

    bool has_settings(std::uint64_t sid, std::string_view model, std::string_view effort) const {
        const auto* row = window_.shell().agents_for_session(sid);
        return row && row->parent_model == model && row->parent_effort == effort;
    }

    bool silent(std::uint64_t sid) const {
        const auto* view = transcript(sid);
        return view && view->streaming_text().empty() && view->committed_entries().empty();
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    const window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void verify_full_transcript(const window::SessionTranscript* tx,
                            const std::string& p1,
                            const std::string& r1,
                            const std::string& p2,
                            const std::string& r2,
                            const char* label) {
    check(tx != nullptr, label);
    check(tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    check(entries.size() == 4u, label);
    check(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1, label);
    check(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == r1, label);
    check(entries[2].kind == window::TranscriptEntryKind::Person && entries[2].text == p2, label);
    check(entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed && entries[3].text == r2, label);
}

void run_two_windows_model_sync_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-model-sync");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 submitted by Window B under sonnet/high.";
    const std::string r1_part = "Turn 1 running on sonnet/high ";
    const std::string r1_tail = "and synced to both windows.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string p2 = "Turn 2 submitted by Window A under sonnet/max.";
    const std::string r2_part = "Turn 2 running on sonnet/max ";
    const std::string r2_tail = "with both windows settled verbatim.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ms-1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ms-2"}}})",
                test::make_text_delta(r2_part),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.repo_root = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b816";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phase 1: Window A sets /model sonnet high -> Window B runs Turn 1 & /effort max -> Window A runs Turn 2 ---
    {
        engine::UnifiedServerEngine server(server_cfg);
        check(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        // Window A via UnifiedServerEngine::start_sync_channel
        sync::MemoryChannelPair link_a;
        check(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
              "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        // Window B via concurrent ServerSync on server.store()
        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        check(sync_b.start().is_ok(), "start Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 10) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                check(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        auto pump_until = [&](auto&& pred, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (pred()) return true;
                pump_all(2);
            }
            return pred();
        };

        pump_all();
        check(win_a.ready() && win_b.ready(), "both desktop windows became ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        alpha_sid = alpha_a.session_id;
        const std::string alpha_sid_str = std::to_string(alpha_sid);
        check(alpha_sid != 0u && alpha_b.session_id == alpha_sid,
              "both windows share the same alpha session_id");

        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 1. Window A submits /model sonnet high -> both windows observe a silent update (sends == 0).
        win_a.type_and_enter(alpha_a, "/model sonnet high");
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            return drv && drv->config.model == "sonnet" && drv->config.effort == "high" &&
                   drv->transcript.empty() && win_a.silent(alpha_sid) && win_b.silent(alpha_sid) &&
                   win_a.has_settings(alpha_sid, "sonnet", "high") &&
                   win_b.has_settings(alpha_sid, "sonnet", "high");
        }), "both windows received sonnet/high without a transcript notice");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after /model");
        check(sends == 0u && host.spawned_specs().empty(),
              "/model sonnet high did not send a prompt or spawn a driver");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 2. Window B submits Turn 1 -> both windows observe live stream & settle (sends == 1, spawned_specs == 1).
        win_b.type_and_enter(alpha_b, p1);
        check(pump_until([&]() { return sends == 1u; }), "Window B Turn 1 reached mock driver");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once on Turn 1");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after Turn 1 submit");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed Turn 1 open stream");

        test::enqueue_completion(host, "alpha", r1_tail, r1_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u &&
                   ta->committed_entries()[1].text == r1_full &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u &&
                   tb->committed_entries()[1].text == r1_full;
        }), "both windows settled Turn 1 cleanly (2 entries)");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 3. Window B submits /effort max -> both windows observe a silent update (sends == 1).
        win_b.type_and_enter(alpha_b, "/effort max");
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->config.model == "sonnet" && drv->config.effort == "max" &&
                   drv->transcript.size() == 2u &&
                   win_a.has_settings(alpha_sid, "sonnet", "max") &&
                   win_b.has_settings(alpha_sid, "sonnet", "max") &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u &&
                   ta->committed_entries()[0].text == p1 && ta->committed_entries()[1].text == r1_full &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u &&
                   tb->committed_entries()[0].text == p1 && tb->committed_entries()[1].text == r1_full;
        }), "both windows received max effort while preserving sonnet and the first turn");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after /effort");
        check(sends == 1u && host.spawned_specs().size() == 1u,
              "/effort max did not replay prompts or respawn driver");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 4. Window A submits Turn 2 -> both windows observe stream & settle (sends == 2, spawned_specs == 1).
        win_a.type_and_enter(alpha_a, p2);
        check(pump_until([&]() { return sends == 2u; }), "Window A Turn 2 reached mock driver");
        check(host.spawned_specs().size() == 1u, "Turn 2 reused existing alpha driver");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 2 submit");
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "both windows observed Turn 2 open stream");

        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                   drv->config.model == "sonnet" && drv->config.effort == "max" &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 4u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4u;
        }), "both windows settled Turn 2 cleanly (4 total entries)");

        verify_full_transcript(win_a.transcript(alpha_sid), p1, r1_full, p2, r2_full,
                               "Window A transcript matches all 4 entries verbatim");
        verify_full_transcript(win_b.transcript(alpha_sid), p1, r1_full, p2, r2_full,
                               "Window B transcript matches all 4 entries verbatim");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 across both turns and config switches");

        server.stop_sync_channel();
    }

    // --- Phase 2: Full server + desktop reopen preserves model/effort & all 4 entries with zero replay ---
    {
        unsigned reopened_sends = 0;
        test::PerSessionMockHost reopened_host([&](const std::string&, std::string_view) -> std::vector<std::string> {
            ++reopened_sends;
            return {};
        });
        engine::EngineConfig reopened_cfg = server_cfg;
        reopened_cfg.driver_process_host_override = &reopened_host;

        engine::UnifiedServerEngine reopened_server(reopened_cfg);
        check(reopened_server.open().ok(), "reopen UnifiedServerEngine");

        test::Desktop reopened(reopened_server, reopened_cfg);
        const auto alpha = reopened.tab("alpha");
        check(alpha.session_id == alpha_sid, "reopened alpha preserved session_id");
        reopened.select(alpha);

        const auto* settings = reopened.shell().agents_for_session(alpha_sid);
        check(settings && settings->parent_model == "sonnet" && settings->parent_effort == "max",
              "reopened window received persisted sonnet/max settings");
        verify_full_transcript(reopened.transcript(alpha_sid), p1, r1_full, p2, r2_full,
                               "reopened desktop transcript matches all 4 entries verbatim");
        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                  durable->config.model == "sonnet" && durable->config.effort == "max" &&
                  durable->transcript.size() == 4u,
              "reopened driver store preserved model == sonnet, effort == max, and all 4 entries");
        reopened.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn driver");
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 across full session + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_model_sync_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_model_sync_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_model_sync_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
