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

constexpr char kTurn1Prompt[] = "Turn 1 from window-a while scheduled wake becomes due.";
constexpr char kTurn1Partial[] = "Turn 1 open stream ";
constexpr char kTurn1Tail[] = "settled cleanly.";
constexpr char kTurn1Full[] = "Turn 1 open stream settled cleanly.";

constexpr char kWakeSubject[] = "two-windows-wake-open-turn";
constexpr char kWakeBody[] = "wake-fired-during-open-turn-payload";
constexpr char kWakePartial[] = "Wake drained reply ";
constexpr char kWakeTail[] = "after Turn 1.";
constexpr char kWakeFull[] = "Wake drained reply after Turn 1.";

constexpr char kTurn2Prompt[] = "Follow-up Turn 2 from window-b after wake settled.";
constexpr char kTurn2Partial[] = "Turn 2 follow-up ";
constexpr char kTurn2Tail[] = "completed.";
constexpr char kTurn2Full[] = "Turn 2 follow-up completed.";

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
        test::require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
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

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void test_desktop_two_windows_wake_during_open_turn(const char* repo_root) {
    test::Scratch state("nexus-two-windows-wake-open-turn");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wwdot-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kWakeBody) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wwdot-w"}}})",
                test::make_text_delta(kWakePartial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wwdot-t2"}}})",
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b966";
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
    std::vector<TranscriptSnapshot> expected_all;

    // Phases 1-4 (live dual-window wake during open turn + follow-up Turn 2).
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

        // Phase 1: Both windows view alpha; schedule one-shot wake (+60s).
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved identical alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        bus::ScheduleRequest wreq;
        wreq.from_session = alpha_id;
        wreq.author_ai = "alpha";
        wreq.to = "alpha";
        wreq.subject = kWakeSubject;
        wreq.body = kWakeBody;
        wreq.in = "60s";
        test::require(server.bus().schedule(wreq).status.ok,
                      "Phase 1: scheduled +60s one-shot wake targeting alpha");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 -> both stream live -> advance clock +65s while Turn 1 is open.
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
        test::require(sends == 1u && host.spawned_specs().size() == 1u &&
                          server.drivers().session(alpha_sid)->open_turn == 1,
                      "Phase 2: Turn 1 open and streaming on both windows");

        clock.advance(65'000ULL);
        pump_all();

        // Phase 3: Turn 1 must NOT be aborted or corrupted; wake must not preempt before Turn 1 settles.
        {
            const auto* drv = server.drivers().session(alpha_sid);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            test::require(drv && drv->open_turn == 1 && sends == 1u &&
                              va && vb &&
                              test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                              test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial),
                          "Phase 3: mid-turn wake did not abort, corrupt, or preempt open Turn 1");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Complete Turn 1 -> due wake drains cleanly next on the same warm driver.
        test::enqueue_completion(host, "alpha", kTurn1Tail, kTurn1Full);
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (sends == 2u && va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kWakePartial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kWakePartial)) {
                break;
            }
        }
        test::require(sends == 2u && host.spawned_specs().size() == 1u,
                      "Phase 3: due wake drained cleanly after Turn 1 settled");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        test::enqueue_completion(host, "alpha", kWakeTail, kWakeFull);
        pump_all();

        {
            const auto snap_a = snapshot_transcript(win_a.transcript(alpha_id));
            const auto snap_b = snapshot_transcript(win_b.transcript(alpha_id));
            test::require(snap_a.size() == 4u && transcripts_equal(snap_a, snap_b) &&
                              snap_a[0].text == kTurn1Prompt &&
                              snap_a[1].text == kTurn1Full && snap_a[1].closed &&
                              snap_a[3].text == kWakeFull && snap_a[3].closed &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              count_pending_outbox_rows(server.store()) == 0u &&
                              host.spawned_specs().size() == 1u,
                          "Phase 3: both windows settled Turn 1 + drained wake identically (Grey, 0 outbox)");
        }
        // Advancing clock further must not re-fire the one-shot wake.
        clock.advance(120'000ULL);
        pump_all(6);
        test::require(sends == 2u, "Phase 3: one-shot wake did not re-fire after advancing clock");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4: Window B submits follow-up Turn 2 -> both windows stream & settle identically.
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
        test::enqueue_completion(host, "alpha", kTurn2Tail, kTurn2Full);
        pump_all();

        {
            const auto snap_a = snapshot_transcript(win_a.transcript(alpha_id));
            const auto snap_b = snapshot_transcript(win_b.transcript(alpha_id));
            test::require(snap_a.size() == 6u && transcripts_equal(snap_a, snap_b) &&
                              snap_a[4].text == kTurn2Prompt &&
                              snap_a[5].text == kTurn2Full && snap_a[5].closed &&
                              sends == 3u && host.spawned_specs().size() == 1u &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              count_pending_outbox_rows(server.store()) == 0u,
                          "Phase 4: follow-up Turn 2 settled identically on both windows");
            expected_all = snap_a;
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4 (reopen): Full server + both-window reopen preserves all 6 entries verbatim with zero replay.
    clock.advance(120'000ULL);
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "Phase 4 reopen: UnifiedServerEngine");

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 4 reopen: restart sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(3);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 4 reopen: restart ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 4 reopen: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 4 reopen: both windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "Phase 4 reopen: both windows resolved identical alpha session_id");
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        test::require(transcripts_equal(snapshot_transcript(win_a.transcript(alpha_id)), expected_all) &&
                          transcripts_equal(snapshot_transcript(win_b.transcript(alpha_id)), expected_all),
                      "Phase 4 reopen: both windows preserved all 6 entries verbatim");
        test::require(sends == 3u && host.spawned_specs().size() == 1u,
                      "Phase 4 reopen: zero duplicate driver spawns, wake re-firing, or prompt replay");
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
        test_desktop_two_windows_wake_during_open_turn(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_wake_during_open_turn_test\n";
    return 0;
}
