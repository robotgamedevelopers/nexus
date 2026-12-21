#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1 from window-a while durable session waits are active.";
constexpr char kTurn1Partial[] = "Turn 1 waits partial ";
constexpr char kTurn1Suffix[] = "settled.";
constexpr char kTurn1Full[] = "Turn 1 waits partial settled.";

constexpr char kTurn2Prompt[] = "Turn 2 from window-b after all session waits cleared.";
constexpr char kTurn2Partial[] = "Turn 2 resumed partial ";
constexpr char kTurn2Suffix[] = "completed.";
constexpr char kTurn2Full[] = "Turn 2 resumed partial completed.";

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName ||
               kind == sync::kKindSessionWaits;
    };
    return options;
}

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    test::require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

sync::ServerSync::CommandHandler make_submit_handler() {
    return sync::make_submit_prompt_command_handler(
        [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
            if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                return sync::Status::make(sync::Code::NotFound, "unknown session");
            }
            return sync::Status::ok();
        });
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        test::require(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        test::require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                  "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                      "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        test::require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                          frame.node_count > 0u && frame.cmd_count > 0u,
                      "render_active_frame clean on window peer");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        test::require(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        test::require(window_.shell().focused_composer_session() == t.session_id,
                      "selected AI tab composer owns focus on window peer");
    }

    template <class PumpFn>
    void type_and_submit(const window::TabState& t, std::string_view prompt, PumpFn&& pump_all) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        test::require(window_.shell().draft_for_session(t.session_id).text == prompt,
                      "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        window_.route_input(enter);
        pump_all();
        test::require(window_.shell().draft_for_session(t.session_id).text.empty(),
                      "accepted command cleared draft on window peer");
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    auto cursor_state(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state();
    }

    std::size_t replicated_wait_count() {
        return window_.window_sync() ? window_.window_sync()->list(sync::kKindSessionWaits).size() : 0u;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void require_entries(const WindowPeer& peer,
                     std::uint64_t sid,
                     const std::vector<std::pair<window::TranscriptEntryKind, std::string>>& expected,
                     const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == expected.size(), context);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].first &&
                          entries[i].text == expected[i].second &&
                          (entries[i].kind != window::TranscriptEntryKind::Ai || entries[i].closed),
                      context);
    }
}

void test_desktop_two_windows_session_waits(const char* repo_root) {
    test::Scratch state("nexus-two-windows-session-waits");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsw-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsw-t2"}}})",
                test::make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8dd";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    engine::EngineConfig cfg_a = server_cfg;
    cfg_a.sync_client_id = "window-a";
    cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

    engine::EngineConfig cfg_b = server_cfg;
    cfg_b.sync_client_id = "window-b";
    cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

    std::uint64_t alpha_id = 0;

    // Phases 1-3: 2 simultaneous windows, active durable waits across Turn 1, wait resolution, follow-up Turn 2.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "start ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 1: both desktop windows synchronized");

        // Phase 1: Both windows view alpha in clean Idle baseline state.
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved identical alpha session_id");
        alpha_id = alpha_a.session_id;
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            if (win_a.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle &&
                win_b.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle) {
                break;
            }
        }
        test::require(win_a.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle &&
                          win_b.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle,
                      "Phase 1: both windows start Idle");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Enter durable session waits + submit Turn 1 from Window A -> both windows project Working + waits.
        test::require(server.cursor_engine().start_ssh_job(
                          sync::SshJobRecord{"ssh-job-2w", alpha_id, false, false}).is_ok(),
                      "Phase 2: start_ssh_job on alpha");
        test::require(server.cursor_engine().declare_ownership(
                          sync::OwnershipRecord{"own-2w", "alpha", alpha_id, "bench-job", false}).is_ok(),
                      "Phase 2: declare_ownership on alpha");

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            if (win_a.replicated_wait_count() > 0 && win_b.replicated_wait_count() > 0 &&
                win_a.cursor_state(alpha_id).cursor_state == sync::CursorState::Working &&
                win_b.cursor_state(alpha_id).cursor_state == sync::CursorState::Working) {
                break;
            }
        }
        test::require(win_a.replicated_wait_count() > 0 && win_b.replicated_wait_count() > 0 &&
                          win_a.cursor_state(alpha_id).cursor_state == sync::CursorState::Working &&
                          win_b.cursor_state(alpha_id).cursor_state == sync::CursorState::Working &&
                          win_a.cursor_state(alpha_id).look == sync::CursorLook::Pulse &&
                          win_b.cursor_state(alpha_id).look == sync::CursorLook::Pulse,
                      "Phase 2: active session waits replicated identically to both windows (Working/Pulse)");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial)) {
                break;
            }
        }
        {
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            test::require(alpha_sends == 1u && va && vb &&
                              test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                              test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial),
                          "Phase 2: Turn 1 streamed on both windows while waits active");
        }
        test::enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Full);
        pump_all();

        const std::vector<std::pair<window::TranscriptEntryKind, std::string>> after_t1 = {
            {window::TranscriptEntryKind::Person, kTurn1Prompt},
            {window::TranscriptEntryKind::Ai, kTurn1Full},
        };
        require_entries(win_a, alpha_id, after_t1, "Phase 2: Window A settled Turn 1 verbatim");
        require_entries(win_b, alpha_id, after_t1, "Phase 2: Window B settled Turn 1 verbatim");
        test::require(win_a.cursor_state(alpha_id).cursor_state == sync::CursorState::Working &&
                          win_b.cursor_state(alpha_id).cursor_state == sync::CursorState::Working &&
                          win_a.cursor_state(alpha_id).look == sync::CursorLook::Pulse &&
                          win_b.cursor_state(alpha_id).look == sync::CursorLook::Pulse,
                      "Phase 2: both windows stay Working/Pulse after Turn 1 while durable waits remain active");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Resolve all waits -> both windows return to Idle/Grey; Window B submits Turn 2 -> both settle.
        test::require(server.cursor_engine().finish_ssh_job("ssh-job-2w").is_ok(),
                      "Phase 3: finish_ssh_job on alpha");
        test::require(server.cursor_engine().collect_ssh_job("ssh-job-2w").is_ok(),
                      "Phase 3: collect_ssh_job on alpha");
        test::require(server.cursor_engine().release_ownership("own-2w").is_ok(),
                      "Phase 3: release_ownership on alpha");

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            if (win_a.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle &&
                win_b.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle) {
                break;
            }
        }
        test::require(win_a.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle &&
                          win_b.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle &&
                          win_a.cursor_state(alpha_id).look == sync::CursorLook::Grey &&
                          win_b.cursor_state(alpha_id).look == sync::CursorLook::Grey,
                      "Phase 3: resolving waits returned both windows to Idle/Grey");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        win_b.type_and_submit(alpha_b, kTurn2Prompt, [&] { pump_all(4); });
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial)) {
                break;
            }
        }
        {
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            test::require(alpha_sends == 2u && va && vb &&
                              test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                              test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial),
                          "Phase 3: follow-up Turn 2 streamed on both windows");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        pump_all();

        const std::vector<std::pair<window::TranscriptEntryKind, std::string>> after_t2 = {
            {window::TranscriptEntryKind::Person, kTurn1Prompt},
            {window::TranscriptEntryKind::Ai, kTurn1Full},
            {window::TranscriptEntryKind::Person, kTurn2Prompt},
            {window::TranscriptEntryKind::Ai, kTurn2Full},
        };
        require_entries(win_a, alpha_id, after_t2, "Phase 3: Window A settled all 4 entries verbatim");
        require_entries(win_b, alpha_id, after_t2, "Phase 3: Window B settled all 4 entries verbatim");
        test::require(win_a.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle &&
                          win_b.cursor_state(alpha_id).cursor_state == sync::CursorState::Idle &&
                          win_a.cursor_state(alpha_id).look == sync::CursorLook::Grey &&
                          win_b.cursor_state(alpha_id).look == sync::CursorLook::Grey &&
                          count_pending_outbox_rows(server.store()) == 0 &&
                          host.spawned_specs().size() == 1u,
                      "Phase 3: both windows settled Idle/Grey with 0 outbox rows and single warm driver");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves settled transcript and cleared wait state verbatim.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "Phase 4: reopen UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 4: restart sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(3);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 4: restart ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 4: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 4: both reopened windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "Phase 4: both reopened windows resolved identical alpha session_id");
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        const std::vector<std::pair<window::TranscriptEntryKind, std::string>> expected_reopen = {
            {window::TranscriptEntryKind::Person, kTurn1Prompt},
            {window::TranscriptEntryKind::Ai, kTurn1Full},
            {window::TranscriptEntryKind::Person, kTurn2Prompt},
            {window::TranscriptEntryKind::Ai, kTurn2Full},
        };
        require_entries(win_a, alpha_id, expected_reopen,
                        "Phase 4: Window A preserved all 4 entries verbatim on reopen");
        require_entries(win_b, alpha_id, expected_reopen,
                        "Phase 4: Window B preserved all 4 entries verbatim on reopen");
        test::require(win_a.cursor_state(alpha_id).cursor_state != sync::CursorState::Working &&
                          win_b.cursor_state(alpha_id).cursor_state != sync::CursorState::Working &&
                          win_a.cursor_state(alpha_id).look != sync::CursorLook::Pulse &&
                          win_b.cursor_state(alpha_id).look != sync::CursorLook::Pulse,
                      "Phase 4: cleared wait state preserved on both reopened windows");
        test::require(alpha_sends == 2u && host.spawned_specs().size() == 1u,
                      "Phase 4: zero duplicate driver spawns or prompt replay");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <repo-root>\n";
        return 2;
    }
    try {
        test_desktop_two_windows_session_waits(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_session_waits_test\n";
    return 0;
}
