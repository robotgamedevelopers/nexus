// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// With Invalid Prompt Refusals (Empty, Whitespace-Only, Oversized, Invalid SID)
// on Window A -> Valid Turn 1 on Window B -> Post-Turn Refusals + Valid Turn 2
// on Window A -> Both Settle & Both-Window Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      viewing alpha via desktop_test_harness.h. Verify clean baseline state
//      (verify_render_clean() on both).
//   2. Window A submits invalid prompts (empty, whitespace-only, oversized >256 KiB,
//      invalid sids "0", "01", "bogus") -> every invalid prompt is rejected cleanly
//      with zero driver spawns (spawned_specs == 0, sends == 0), 0 pending outbox rows,
//      empty transcripts on BOTH Window A and Window B, and verify_render_clean() on both.
//   3. Window B submits valid Turn 1 -> BOTH Window A and Window B observe live stream
//      (is_visible_stream_prefix) and settle identically (2 entries, CursorLook::Grey,
//      spawned_specs == 1, verify_render_clean() on both).
//   4. Window A submits additional invalid prompts (rejected cleanly without disturbing
//      Turn 1) followed by valid Turn 2 -> BOTH Window A and Window B settle identically
//      (4 entries, sends == 2, spawned_specs == 1, verify_render_clean() on both); full
//      server + both-window reopen preserves all 4 entries verbatim on BOTH window-a
//      and window-b with zero driver spawns/replay.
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

std::size_t outbox_row_count(store::Store& store) {
    auto tx = store.begin();
    check(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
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
        nexus::app::test::send_with_enter(window_, enter);
    }

    void press_enter() {
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
    }

    void route_text_and_enter(std::string_view raw) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(raw);
        window_.route_input(text);
        press_enter();
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

    window::DraftState& draft(std::uint64_t sid) {
        return window_.shell().draft_for_session(sid);
    }

    sync::WindowSync* window_sync() { return window_.window_sync(); }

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

void run_two_windows_prompt_validation_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-pval");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Valid Turn 1 submitted by Window B after Window A refusals.";
    const std::string r1_part = "Turn 1 valid reply ";
    const std::string r1_tail = "synced cleanly to both windows.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string p2 = "Valid Turn 2 submitted by Window A after post-Turn-1 refusal.";
    const std::string r2_part = "Turn 2 valid reply ";
    const std::string r2_tail = "settled cleanly across both windows.";
    const std::string r2_full = r2_part + r2_tail;

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"pv-t1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"pv-t2"}}})",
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b825";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phases 1-4a: Invalid refusals (A) -> Turn 1 (B) -> Invalid refusal (A) -> Turn 2 (A) ---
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

        // Phase 1: Clean baseline state on both windows.
        win_a.verify_render_clean();
        win_b.verify_render_clean();
        check(outbox_row_count(server.store()) == 0u && sends == 0u && host.spawned_specs().empty(),
              "clean initial baseline with zero outbox rows, sends, or driver spawns");

        auto expect_wire_refusal_a = [&](std::string sid,
                                         std::string prompt,
                                         unsigned expected_sends,
                                         std::size_t expected_spawns,
                                         const char* label) {
            (void)win_a.window_sync()->take_command_results();
            sync::SubmitPromptRequest req;
            req.session_id = std::move(sid);
            req.prompt = std::move(prompt);
            const auto payload = sync::encode_submit_prompt_payload(req);
            std::uint64_t cmd_seq = 0;
            const auto st = win_a.window_sync()->send_command(
                sync::kCmdSessionSubmitPrompt,
                store::ByteSpan(payload.data(), payload.size()),
                &cmd_seq);
            check(st.is_ok() && cmd_seq != 0u, label);

            bool saw_refusal = false;
            for (unsigned i = 0; i < 32 && !saw_refusal; ++i) {
                server.pump_sync();
                check(sync_b.tick().is_ok(), "tick Window B ServerSync during wire refusal");
                (void)win_a.window_sync()->tick();
                for (const auto& res : win_a.window_sync()->take_command_results()) {
                    if (res.cmd_seq == cmd_seq) {
                        check(!res.accepted, label);
                        saw_refusal = true;
                    }
                }
            }
            check(saw_refusal, label);
            check(outbox_row_count(server.store()) == 0u &&
                      sends == expected_sends &&
                      host.spawned_specs().size() == expected_spawns,
                  label);
        };

        // Phase 2: Window A submits invalid prompts (empty, whitespace-only, oversized, invalid sids).
        win_a.press_enter();
        pump_all(4);
        check(outbox_row_count(server.store()) == 0u && sends == 0u && host.spawned_specs().empty(),
              "empty composer Enter produced zero outbox rows, sends, or spawns");

        win_a.route_text_and_enter("   \t\n  ");
        pump_all(4);
        check(outbox_row_count(server.store()) == 0u && sends == 0u && host.spawned_specs().empty(),
              "whitespace-only composer Enter produced zero outbox rows, sends, or spawns");
        win_a.draft(alpha_sid).text.clear();

        expect_wire_refusal_a(alpha_sid_str, std::string(sync::kMaxPromptBytes + 1u, 'x'),
                              0u, 0u, "oversized prompt (>256 KiB) cleanly refused");
        expect_wire_refusal_a("0", "zero sid prompt", 0u, 0u, "non-canonical sid '0' cleanly refused");
        expect_wire_refusal_a("01", "leading-zero sid prompt", 0u, 0u, "non-canonical sid '01' cleanly refused");
        expect_wire_refusal_a("bogus", "non-numeric sid prompt", 0u, 0u, "non-canonical sid 'bogus' cleanly refused");

        {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            check(!ta || (ta->committed_entries().empty() && ta->streaming_text().empty()),
                  "Window A transcript remains completely empty after invalid prompts");
            check(!tb || (tb->committed_entries().empty() && tb->streaming_text().empty()),
                  "Window B transcript remains completely empty after invalid prompts");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B submits valid Turn 1 -> both windows stream & settle identically.
        win_b.type_and_enter(alpha_b, p1);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 1u && ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "both windows observed Window B valid Turn 1 live stream");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once on valid Turn 1");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after Turn 1 submit");

        test::enqueue_completion(host, "alpha", r1_tail, r1_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2u;
        }), "both windows settled valid Turn 1 identically (2 entries, CursorLook::Grey)");

        verify_turns(win_a.transcript(alpha_sid), {p1}, {r1_full});
        verify_turns(win_b.transcript(alpha_sid), {p1}, {r1_full});
        check(outbox_row_count(server.store()) == 0u, "zero pending outbox rows after Turn 1");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4: Window A submits invalid prompts (rejected without disturbing Turn 1) then valid Turn 2.
        win_a.press_enter();
        pump_all(4);
        expect_wire_refusal_a(alpha_sid_str, std::string(sync::kMaxPromptBytes + 1u, 'z'),
                              1u, 1u, "post-Turn-1 oversized prompt cleanly refused without disturbing Turn 1");
        expect_wire_refusal_a("bogus", "post-Turn-1 bogus sid",
                              1u, 1u, "post-Turn-1 invalid sid cleanly refused without disturbing Turn 1");
        verify_turns(win_a.transcript(alpha_sid), {p1}, {r1_full});
        verify_turns(win_b.transcript(alpha_sid), {p1}, {r1_full});

        win_a.type_and_enter(alpha_a, p2);
        check(pump_until([&]() {
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 2u && ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "both windows observed Window A valid Turn 2 live stream");
        check(host.spawned_specs().size() == 1u, "Turn 2 reused single live alpha driver");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 2 submit");

        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                   win_a.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   win_b.cursor_look(alpha_sid) == sync::CursorLook::Grey &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 4u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4u;
        }), "both windows settled valid Turn 2 identically (4 entries, CursorLook::Grey)");

        verify_turns(win_a.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2}, {r1_full, r2_full});
        check(outbox_row_count(server.store()) == 0u && sends == 2u && host.spawned_specs().size() == 1u,
              "exact sends == 2, spawned_specs == 1, 0 outbox rows after Turn 2");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        server.stop_sync_channel();
    }

    // --- Phase 4b: Full server + BOTH-window reopen preserves all 4 entries verbatim with zero replay ---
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
              "reopened driver store preserved all 4 transcript entries");
        check(outbox_row_count(reopened_server.store()) == 0u,
              "reopened store has zero pending outbox rows");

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
        run_two_windows_prompt_validation_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_prompt_validation_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_prompt_validation_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
