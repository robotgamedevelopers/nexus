#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1 from window-a before crash and server reopen.";
constexpr char kTurn1Partial[] = "Turn 1 partial before crash ";

constexpr char kTurn2Prompt[] = "Turn 2 queued from window-b surviving crash and reopen.";
constexpr char kTurn2Partial[] = "Turn 2 persisted FIFO ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Full[] = "Turn 2 persisted FIFO settled.";

constexpr char kRecoveryPrompt[] = "Turn 3 explicit recovery prompt from window-a after reopen.";
constexpr char kRecoveryPartial[] = "Turn 3 recovery ";
constexpr char kRecoverySuffix[] = "completed.";
constexpr char kRecoveryFull[] = "Turn 3 recovery completed.";

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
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

struct TranscriptSnapshot {
    window::TranscriptEntryKind kind;
    bool closed = false;
    std::string text;
};

std::vector<TranscriptSnapshot> snapshot_transcript(const window::SessionTranscript* tx) {
    test::require(tx != nullptr && tx->streaming_text().empty(), "settled transcript exists");
    std::vector<TranscriptSnapshot> out;
    out.reserve(tx->committed_entries().size());
    for (const auto& entry : tx->committed_entries()) {
        out.push_back(TranscriptSnapshot{entry.kind, entry.closed, entry.text});
    }
    return out;
}

bool transcripts_equal(const std::vector<TranscriptSnapshot>& a, const std::vector<TranscriptSnapshot>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].kind != b[i].kind || a[i].closed != b[i].closed || a[i].text != b[i].text) {
            return false;
        }
    }
    return true;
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
        nexus::app::test::send_with_enter(window_, enter);
        pump_all();
        test::require(window_.shell().draft_for_session(t.session_id).text.empty(),
                      "accepted command cleared draft on window peer");
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

    const sync::SessionStatusRecord* session_status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
    }

    std::optional<window::SessionStatusBanner> status_banner(std::uint64_t sid) const {
        return window_.shell().session_status_banner_for(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void test_desktop_two_windows_queued_reopen(const char* repo_root) {
    test::Scratch state("nexus-two-windows-queued-reopen");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig base_cfg;
    base_cfg.state_dir = state.path.string();
    base_cfg.game_dir = repo_root;
    base_cfg.day1_bridge_nova_clis = false;
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b933";
    base_cfg.clock_override = &clock;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::string alpha_sid;
    std::vector<TranscriptSnapshot> expected_recovered;

    // Phases 1 & 2: Boot Server #1 + 2 windows, Turn 1 streams, Window B queues Turn 2, crash exit 137, shut down.
    {
        unsigned turn1_sends = 0;
        unsigned turn2_sends = 0;
        test::PerSessionMockHost host1([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kTurn1Prompt) != std::string_view::npos) {
                ++turn1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wqr-t1"}}})",
                    test::make_text_delta(kTurn1Partial),
                };
            }
            if (line.find(kTurn2Prompt) != std::string_view::npos) {
                ++turn2_sends;
            }
            return {};
        });

        engine::EngineConfig srv_cfg = base_cfg;
        srv_cfg.driver_process_host_override = &host1;
        engine::EngineConfig cfg_a = srv_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();
        engine::EngineConfig cfg_b = srv_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        engine::UnifiedServerEngine server(srv_cfg);
        test::require(server.open().ok(), "Phase 1: open Server #1");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 1: start sync channel for window-a");
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 1: start ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 1-2: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 1: both windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved identical alpha session_id");
        alpha_id = alpha_a.session_id;
        alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1; Window B queues Turn 2 while Turn 1 is open.
        win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial) &&
                win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse) {
                break;
            }
        }
        test::require(turn1_sends == 1u && host1.spawned_specs().size() == 1u,
                      "Phase 2: Turn 1 streaming on both windows");

        win_b.type_and_submit(alpha_b, kTurn2Prompt, [&] { pump_all(4); });
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* drv = server.drivers().session(alpha_sid);
            if (drv && drv->open_turn == 1 && drv->queue.size() == 1u) break;
        }
        test::require(server.drivers().session(alpha_sid)->queue.size() == 1u &&
                          turn2_sends == 0u && host1.spawned_specs().size() == 1u,
                      "Phase 2: Turn 2 queued cleanly behind open Turn 1");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Crash alpha mid-Turn-1 before server shutdown.
        host1.inject_exit("alpha", 137);
        // The server ends right after it saw the driver go, before the poll that starts what waits.
        for (unsigned i = 0; i < 8 && server.drivers().session(alpha_sid)->open_turn != 0; ++i) (void)server.tick_bus();
        test::require(turn1_sends == 1u && turn2_sends == 0u &&
                          server.drivers().session(alpha_sid)->queue.size() == 1u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "Phase 2: crash preserved queued Turn 2 without silent replay before shutdown");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phases 3 & 4: Reopen Server #2 + both windows -> queued Turn 2 goes by itself -> explicit Turn 3 goes after it.
    {
        unsigned turn1_replays = 0;
        unsigned go_ons = 0;
        unsigned turn2_sends = 0;
        unsigned recovery_sends = 0;
        test::PerSessionMockHost reopened_host(
            [&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
                if (seat != "alpha") return {};
                if (line.find("The session was interrupted. Please continue") != std::string_view::npos) {
                    ++go_ons;
                    return {R"({"type":"result","subtype":"success","is_error":false,"result":"ok"})"};
                }
                if (line.find(kTurn1Prompt) != std::string_view::npos) {
                    ++turn1_replays;
                    return {};
                }
                if (line.find(kTurn2Prompt) != std::string_view::npos) {
                    ++turn2_sends;
                    return {
                        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wqr-t2"}}})",
                        test::make_text_delta(kTurn2Partial),
                    };
                }
                if (line.find(kRecoveryPrompt) != std::string_view::npos) {
                    ++recovery_sends;
                    return {
                        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wqr-t3"}}})",
                        test::make_text_delta(kRecoveryPartial),
                    };
                }
                return {};
            });

        engine::EngineConfig srv_cfg = base_cfg;
        srv_cfg.driver_process_host_override = &reopened_host;
        engine::EngineConfig cfg_a = srv_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();
        engine::EngineConfig cfg_b = srv_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        engine::UnifiedServerEngine server(srv_cfg);
        test::require(server.open().ok(), "Phase 3: reopen Server #2");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 3: restart sync channel for window-a");
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(3);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 3: restart ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 3-4: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 3: both reopened windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "Phase 3: both reopened windows resolved identical alpha session_id");
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        // The reopened server tells the AI to go on with the cut turn, then gives what waited (v1 supervisor.cpp:171-192,
        // drivers.cpp:1099-1114), each once.
        pump_all(12);
        {
            const auto* drv = server.drivers().session(alpha_sid);
            const auto* sta = win_a.session_status(alpha_id);
            const auto* stb = win_b.session_status(alpha_id);
            const auto ba = win_a.status_banner(alpha_id);
            const auto bb = win_b.status_banner(alpha_id);
            test::require(reopened_host.spawned_specs().size() == 1u &&
                              turn1_replays == 0u && go_ons == 1u && turn2_sends == 1u && recovery_sends == 0u &&
                              drv && drv->open_turn == 3 && !drv->driver_down && drv->queue.empty() &&
                              sta && stb && !sta->driver_down && !sta->has_terminal_error &&
                              !stb->driver_down && !stb->has_terminal_error &&
                              (!ba.has_value() || !ba->active) && (!bb.has_value() || !bb->active) &&
                              count_pending_outbox_rows(server.store()) == 0u,
                          "Phase 3: reopen gave queued Turn 2 by itself, once, shown in both windows");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4: Window A submits explicit Turn 3 -> fresh driver drains persisted Turn 2 first (FIFO), then Turn 3.
        win_a.type_and_submit(alpha_a, kRecoveryPrompt, [&] { pump_all(4); });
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
        test::require(reopened_host.spawned_specs().size() == 1u &&
                          turn1_replays == 0u && turn2_sends == 1u && recovery_sends == 0u,
                      "Phase 4: persisted queued Turn 2 drained first in strict FIFO on fresh driver");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(reopened_host, "alpha", kTurn2Suffix, kTurn2Full);
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (recovery_sends == 1u && va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kRecoveryPartial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kRecoveryPartial)) {
                break;
            }
        }
        test::require(recovery_sends == 1u && reopened_host.spawned_specs().size() == 1u,
                      "Phase 4: explicit Turn 3 drained second in strict FIFO on same driver");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(reopened_host, "alpha", kRecoverySuffix, kRecoveryFull);
        pump_all();

        {
            const auto* drv = server.drivers().session(alpha_sid);
            const auto* sta = win_a.session_status(alpha_id);
            const auto* stb = win_b.session_status(alpha_id);
            const auto ba = win_a.status_banner(alpha_id);
            const auto bb = win_b.status_banner(alpha_id);
            test::require(drv && drv->open_turn == 0 && drv->queue.empty() && !drv->driver_down &&
                              sta && stb && !sta->driver_down && !sta->has_terminal_error &&
                              !stb->driver_down && !stb->has_terminal_error &&
                              (!ba.has_value() || !ba->active) && (!bb.has_value() || !bb->active) &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              count_pending_outbox_rows(server.store()) == 0u,
                          "Phase 4: both windows settled cleanly (Grey, cleared banners, empty queue, 0 outbox)");
        }
        const auto snap_a = snapshot_transcript(win_a.transcript(alpha_id));
        const auto snap_b = snapshot_transcript(win_b.transcript(alpha_id));
        test::require(transcripts_equal(snap_a, snap_b) && snap_a.size() >= 5u &&
                          snap_a[0].text == kTurn1Prompt &&
                          snap_a[snap_a.size() - 4].text == kTurn2Prompt &&
                          snap_a[snap_a.size() - 3].text == kTurn2Full &&
                          snap_a[snap_a.size() - 2].text == kRecoveryPrompt &&
                          snap_a.back().text == kRecoveryFull && snap_a.back().closed,
                      "Phase 4: both windows hold identical recovered transcript");
        expected_recovered = snap_a;
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4 (final reopen): Server #3 + both windows preserve all entries verbatim with zero spawns/replay.
    {
        unsigned final_sends = 0;
        test::PerSessionMockHost final_host([&](const std::string&, std::string_view) -> std::vector<std::string> {
            ++final_sends;
            return {};
        });

        engine::EngineConfig srv_cfg = base_cfg;
        srv_cfg.driver_process_host_override = &final_host;
        engine::EngineConfig cfg_a = srv_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();
        engine::EngineConfig cfg_b = srv_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        engine::UnifiedServerEngine server(srv_cfg);
        test::require(server.open().ok(), "Phase 4 final reopen: Server #3");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 4 final reopen: restart sync channel for window-a");
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(4);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 4 final reopen: restart ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 4 final reopen: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 4 final reopen: both windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "Phase 4 final reopen: both windows resolved identical alpha session_id");
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        test::require(transcripts_equal(snapshot_transcript(win_a.transcript(alpha_id)), expected_recovered) &&
                          transcripts_equal(snapshot_transcript(win_b.transcript(alpha_id)), expected_recovered),
                      "Phase 4 final reopen: both windows preserved all entries verbatim");
        test::require(final_host.spawned_specs().empty() && final_sends == 0u,
                      "Phase 4 final reopen: zero driver spawns or prompt replay");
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
        test_desktop_two_windows_queued_reopen(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_queued_reopen_test\n";
    return 0;
}
