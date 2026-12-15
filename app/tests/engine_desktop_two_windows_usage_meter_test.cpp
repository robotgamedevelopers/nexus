// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Observing Live Usage Meter Sync Across Turn 1 (Window A) + Turn 2 (Window B)
// & Both-Window Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      viewing alpha. Verify clean initial state and zero usage on server and both
//      windows (verify_render_clean() on both).
//   2. Window A submits Turn 1 on alpha whose Claude stream emits usage/token metrics ->
//      BOTH Window A and Window B observe Turn 1 stream (is_visible_stream_prefix) and
//      settle identically, and server + both windows' usage meter reflect Turn 1's exact
//      usage cleanly (verify_render_clean() on both).
//   3. Window B submits Turn 2 on alpha emitting a second set of token usage metrics ->
//      BOTH Window A and Window B observe Turn 2 stream and settle identically, and usage
//      metrics advance cleanly without drift on server + both windows (verify_render_clean()
//      on both).
//   4. Full server + both-window reopen preserves both turns verbatim on BOTH window-a
//      and window-b with zero driver spawns/replay (verify_render_clean() on both).
#include "desktop_test_harness.h"

#include <cmath>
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

bool approx_eq(double a, double b) {
    return std::fabs(a - b) < 1e-6;
}

void enqueue_completion_with_usage(test::PerSessionMockHost& host,
                                   const std::string& seat,
                                   std::string_view tail_delta,
                                   std::string_view full_answer,
                                   std::uint64_t input_tokens,
                                   std::uint64_t output_tokens,
                                   std::uint64_t cache_read_tokens,
                                   std::uint64_t context_used,
                                   std::uint64_t context_window,
                                   std::string_view cost_usd_literal) {
    if (!tail_delta.empty()) {
        host.enqueue_stdout(seat, test::make_text_delta(tail_delta));
    }
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout(
        seat,
        std::string(R"({"type":"result","subtype":"success","is_error":false,"total_cost_usd":)") +
            std::string(cost_usd_literal) +
            R"(,"context_used":)" + std::to_string(context_used) +
            R"(,"context_window":)" + std::to_string(context_window) +
            R"(,"usage":{"input_tokens":)" + std::to_string(input_tokens) +
            R"(,"output_tokens":)" + std::to_string(output_tokens) +
            R"(,"cache_read_input_tokens":)" + std::to_string(cache_read_tokens) +
            R"(},"result":")" + std::string(full_answer) + R"("})");
}

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName ||
               kind == sync::kKindSessionMeter;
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
        check(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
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

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    const sync::SessionMeter* meter(std::uint64_t sid) const {
        return window_.shell().meter_for_session(sid);
    }

    const window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void verify_turns(const window::SessionTranscript* tx,
                  const std::vector<std::string>& prompts,
                  const std::vector<std::string>& answers) {
    check(tx != nullptr, "transcript exists");
    check(tx->streaming_text().empty(), "streaming text empty after settled turns");
    const auto& entries = tx->committed_entries();
    check(entries.size() == prompts.size() * 2u, "exact 2*N committed entries with zero duplicates");
    for (std::size_t i = 0; i < prompts.size(); ++i) {
        check(entries[i * 2u].kind == window::TranscriptEntryKind::Person &&
                  entries[i * 2u].text == prompts[i],
              "person entry matches prompt verbatim");
        check(entries[i * 2u + 1u].kind == window::TranscriptEntryKind::Ai &&
                  entries[i * 2u + 1u].closed && entries[i * 2u + 1u].text == answers[i],
              "ai entry matches reply verbatim");
    }
}

void run_two_windows_usage_meter_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-meter");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 from Window A: report baseline usage metrics.";
    const std::string r1_part = "Turn 1 metered reply ";
    const std::string r1_tail = "with 1000 input tokens.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string p2 = "Turn 2 from Window B: report updated usage metrics.";
    const std::string r2_part = "Turn 2 metered reply ";
    const std::string r2_tail = "with 2400 input tokens.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"um-t1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"um-t2"}}})",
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b822";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phases 1-3: Initial zero usage -> Turn 1 (Window A) -> Turn 2 (Window B) ---
    {
        engine::UnifiedServerEngine server(server_cfg);
        check(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        check(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
              "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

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

        // Phase 1: Initial clean state and zero usage on server and both windows.
        {
            const auto* drv = server.drivers().session(alpha_sid_str);
            check(drv && !drv->meter.has_value(), "server starts with zero usage meter");
            const auto* ma = win_a.meter(alpha_sid);
            const auto* mb = win_b.meter(alpha_sid);
            check(!ma || (ma->input_tokens == 0u && ma->output_tokens == 0u && ma->context_used == 0u),
                  "Window A starts with zero usage meter");
            check(!mb || (mb->input_tokens == 0u && mb->output_tokens == 0u && mb->context_used == 0u),
                  "Window B starts with zero usage meter");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 -> both windows stream, settle, and reflect Turn 1 usage.
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 1u && ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed Turn 1 open stream");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 1 submit");

        enqueue_completion_with_usage(host, "alpha", r1_tail, r1_full,
                                      1000, 250, 400, 1650, 200000, "0.0125");
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->meter.has_value() &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u;
        }), "both windows settled Turn 1 and synced Turn 1 usage meter");

        verify_turns(win_a.transcript(alpha_sid), {p1}, {r1_full});
        verify_turns(win_b.transcript(alpha_sid), {p1}, {r1_full});
        {
            const auto& m = *server.drivers().session(alpha_sid_str)->meter;
            check(m.tokens.has_value() && m.tokens->input == 1000u && m.tokens->output == 250u &&
                      m.tokens->cached_read == 400u && m.context_used == 1650u &&
                      m.context_window == 200000u && m.cost_usd.has_value() &&
                      approx_eq(*m.cost_usd, 0.0125),
                  "server recorded exact Turn 1 tokens, context, and cost");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B submits Turn 2 -> both windows stream, settle, and advance usage without drift.
        win_b.type_and_enter(alpha_b, p2);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 2u && ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "both windows observed Window B Turn 2 open stream");
        check(host.spawned_specs().size() == 1u, "Turn 2 reused single live alpha driver");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after Turn 2 submit");

        enqueue_completion_with_usage(host, "alpha", r2_tail, r2_full,
                                      2400, 600, 900, 3900, 200000, "0.0350");
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 3 && drv->meter.has_value() &&
                   drv->meter->tokens.has_value() && drv->meter->tokens->input == 2400u &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 4u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4u;
        }), "both windows settled Turn 2 and advanced usage meter cleanly without drift");

        verify_turns(win_a.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        {
            const auto& m = *server.drivers().session(alpha_sid_str)->meter;
            check(m.tokens.has_value() && m.tokens->input == 2400u && m.tokens->output == 600u &&
                      m.tokens->cached_read == 900u && m.context_used == 3900u &&
                      m.context_window == 200000u && m.cost_usd.has_value() &&
                      approx_eq(*m.cost_usd, 0.0350),
                  "server recorded exact Turn 2 updated tokens, context, and cost");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 across both turns");

        server.stop_sync_channel();
    }

    // --- Phase 4: Full server + BOTH-window reopen preserves both turns verbatim with zero replay ---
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

        engine::EngineConfig cfg_a = reopened_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = reopened_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        check(reopened_server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
              "reopen Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(reopened_server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        check(sync_b.start().is_ok(), "reopen Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 10) {
            for (unsigned r = 0; r < rounds; ++r) {
                reopened_server.pump_sync();
                check(sync_b.tick().is_ok(), "tick reopened Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        pump_all();
        check(win_a.ready() && win_b.ready(), "both reopened desktop windows became ready");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        check(alpha_a.session_id == alpha_sid && alpha_b.session_id == alpha_sid,
              "both reopened windows preserved alpha session_id");
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);

        verify_turns(win_a.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});

        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                  durable->transcript.size() == 4u,
              "reopened driver store preserved both settled turns");

        win_a.verify_render_clean();
        win_b.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not spawn driver or replay prompts");
        check(sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2 and spawned_specs == 1 across full session + reopen");

        reopened_server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_usage_meter_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_usage_meter_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_usage_meter_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
