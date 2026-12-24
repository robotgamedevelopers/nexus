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

constexpr char kTurn1Prompt[] = "Turn 1 from Window A: driver completes with empty reply.";
constexpr char kTurn2Prompt[] = "Turn 2 from Window B: normal reply after empty-reply turn.";
constexpr char kTurn2Partial[] = "Turn 2 normal reply ";
constexpr char kTurn2Suffix[] = "settled across both windows.";
constexpr char kTurn2Full[] = "Turn 2 normal reply settled across both windows.";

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

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void test_desktop_two_windows_empty_reply_sync(const char* repo_root) {
    test::Scratch state("nexus-two-windows-empty-reply");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wer-t1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                R"({"type":"result","subtype":"success","is_error":false,"result":""})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wer-t2"}}})",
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8bb";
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
    std::vector<TranscriptSnapshot> expected_after_turn2;

    // Phases 1-3: Boot 2 windows, empty-reply Turn 1 from Window A, normal Turn 2 from Window B.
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

        // Phase 1: Both windows view alpha in clean baseline state.
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved the same alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 -> driver emits Done{Ok} with empty reply.
        win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(); });

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* drv = server.drivers().session(alpha_sid);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (sends == 1u && drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                va && vb && va->streaming_text().empty() && vb->streaming_text().empty() &&
                !va->committed_entries().empty() && !vb->committed_entries().empty()) {
                break;
            }
        }

        const auto* drv_after_t1 = server.drivers().session(alpha_sid);
        test::require(sends == 1u && host.spawned_specs().size() == 1u &&
                          drv_after_t1 && drv_after_t1->open_turn == 0 && drv_after_t1->next_turn == 2 &&
                          !drv_after_t1->last_turn_errored && !drv_after_t1->driver_down,
                      "Phase 2: empty-reply Turn 1 settled cleanly on server");
        test::require(win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(alpha_id) == sync::CursorLook::Grey,
                      "Phase 2: both windows settled to CursorLook::Grey");
        const auto* st_a = win_a.session_status(alpha_id);
        const auto* st_b = win_b.session_status(alpha_id);
        test::require((!st_a || (!st_a->has_terminal_error && !st_a->driver_down)) &&
                          (!st_b || (!st_b->has_terminal_error && !st_b->driver_down)),
                      "Phase 2: zero error or driver_down status on both windows");
        test::require(count_pending_outbox_rows(server.store()) == 0,
                      "Phase 2: prompt outbox empty");

        const auto snap_t1_a = snapshot_transcript(win_a.transcript(alpha_id));
        const auto snap_t1_b = snapshot_transcript(win_b.transcript(alpha_id));
        test::require(snap_t1_a.size() == 1u &&
                          snap_t1_a[0].kind == window::TranscriptEntryKind::Person &&
                          snap_t1_a[0].text == kTurn1Prompt &&
                          transcripts_equal(snap_t1_a, snap_t1_b),
                      "Phase 2: both windows retain only the person’s prompt for the empty reply");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B submits Turn 2 with a normal streamed reply -> both stream and settle identically.
        const std::size_t before_t2 = snap_t1_a.size();
        win_b.type_and_submit(alpha_b, kTurn2Prompt, [&] { pump_all(4); });

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial) &&
                win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse) {
                break;
            }
        }
        {
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            test::require(sends == 2u && va && vb &&
                              test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                              test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial) &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse,
                          "Phase 3: Turn 2 streamed live with CursorLook::Pulse on both windows");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        pump_all();

        const auto* drv_after_t2 = server.drivers().session(alpha_sid);
        test::require(drv_after_t2 && drv_after_t2->open_turn == 0 && drv_after_t2->next_turn == 3 &&
                          win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          count_pending_outbox_rows(server.store()) == 0 &&
                          host.spawned_specs().size() == 1u,
                      "Phase 3: Turn 2 settled cleanly on single warm driver across both windows");

        const auto snap_t2_a = snapshot_transcript(win_a.transcript(alpha_id));
        const auto snap_t2_b = snapshot_transcript(win_b.transcript(alpha_id));
        test::require(snap_t2_a.size() == before_t2 + 2 &&
                          snap_t2_a[0].kind == window::TranscriptEntryKind::Person &&
                          snap_t2_a[0].text == kTurn1Prompt &&
                          snap_t2_a[before_t2].kind == window::TranscriptEntryKind::Person &&
                          snap_t2_a[before_t2].text == kTurn2Prompt &&
                          snap_t2_a[before_t2 + 1].kind == window::TranscriptEntryKind::Ai &&
                          snap_t2_a[before_t2 + 1].closed &&
                          snap_t2_a[before_t2 + 1].text == kTurn2Full &&
                          transcripts_equal(snap_t2_a, snap_t2_b),
                      "Phase 3: Window A and Window B settled Turn 2 identically");
        expected_after_turn2 = snap_t2_a;
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves settled transcript verbatim with zero spawns/replay.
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

        const auto reopen_a = snapshot_transcript(win_a.transcript(alpha_id));
        const auto reopen_b = snapshot_transcript(win_b.transcript(alpha_id));
        test::require(transcripts_equal(reopen_a, expected_after_turn2) &&
                          transcripts_equal(reopen_b, expected_after_turn2),
                      "Phase 4: both reopened windows preserved settled transcript verbatim");
        test::require(sends == 2u && host.spawned_specs().size() == 1u,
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
        test_desktop_two_windows_empty_reply_sync(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_empty_reply_sync_test\n";
    return 0;
}
