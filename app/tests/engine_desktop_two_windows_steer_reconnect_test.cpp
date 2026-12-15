#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1 from window-a before peer steer and reconnect.";
constexpr char kTurn1Partial[] = "Turn 1 pre-steer ";
constexpr char kTurn1Tail[] = "boundary.";
constexpr char kTurn1Full[] = "Turn 1 pre-steer boundary.";

constexpr char kPeerSubject[] = "two-windows-steer-reconnect";
constexpr char kPeerBody[] = "beta-steer-while-window-a-reconnects";
constexpr char kSteerPartial[] = "Steered reply streaming ";
constexpr char kSteerTail[] = "settled across both windows.";
constexpr char kSteerFull[] = "Steered reply streaming settled across both windows.";

constexpr char kTurn2Prompt[] = "Turn 2 from reconnected window-a after steer settled.";
constexpr char kTurn2Partial[] = "Turn 2 post-reconnect ";
constexpr char kTurn2Tail[] = "completed.";
constexpr char kTurn2Full[] = "Turn 2 post-reconnect completed.";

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

void test_desktop_two_windows_steer_reconnect(const char* repo_root) {
    test::Scratch state("nexus-two-windows-steer-reconnect");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[
            {"name":"alpha","accounts":["fixture"],"admin":true},
            {"name":"beta","accounts":["fixture"],"admin":true}
        ]})");

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    unsigned alpha_peer_steers = 0;
    std::string peer_steer_uuid;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsrec-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++alpha_peer_steers;
            const auto pos = line.find(R"("uuid":")");
            if (pos != std::string_view::npos) {
                const auto start = pos + 8;
                const auto end = line.find('"', start);
                if (end != std::string_view::npos) {
                    peer_steer_uuid.assign(line.substr(start, end - start));
                }
            }
            return {};
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsrec-t2"}}})",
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b977";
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

    const std::vector<std::pair<window::TranscriptEntryKind, std::string>> expected_after_t1 = {
        {window::TranscriptEntryKind::Person, kTurn1Prompt},
        {window::TranscriptEntryKind::Ai, kTurn1Full},
        {window::TranscriptEntryKind::Ai, kSteerFull},
    };
    const std::vector<std::pair<window::TranscriptEntryKind, std::string>> expected_after_t2 = {
        {window::TranscriptEntryKind::Person, kTurn1Prompt},
        {window::TranscriptEntryKind::Ai, kTurn1Full},
        {window::TranscriptEntryKind::Ai, kSteerFull},
        {window::TranscriptEntryKind::Person, kTurn2Prompt},
        {window::TranscriptEntryKind::Ai, kTurn2Full},
    };

    // Phases 1-4 (live dual-window steer + mid-steer disconnect/reconnect of Window A + Turn 2).
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        auto link_a = std::make_unique<sync::MemoryChannelPair>();
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a->server_side(), make_server_options()).ok(),
                      "start sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "start ServerSync for window-b");

        auto win_a = std::make_unique<WindowPeer>(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a->open(link_a->window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                if (win_a) win_a->render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a->ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a->ready() && win_b.ready(), "Phase 1: both desktop windows synchronized");

        // Phase 1: Both windows view alpha in clean baseline state.
        const auto alpha_a = win_a->tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved identical alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a->select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 -> both stream -> beta steers alpha -> disconnect Window A mid-steer.
        win_a->type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a->transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial) &&
                win_a->cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse) {
                break;
            }
        }
        test::require(turn1_sends == 1u && host.spawned_specs().size() == 1u,
                      "Phase 2: Turn 1 streaming on both windows");

        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        test::require(server.bus().send(sreq).status.ok, "Phase 2: peer bus send beta -> alpha succeeded");
        for (unsigned i = 0; i < 64 && (alpha_peer_steers < 1u || peer_steer_uuid.empty()); ++i) {
            pump_all(1);
        }
        test::require(alpha_peer_steers == 1u && !peer_steer_uuid.empty(),
                      "Phase 2: peer steer delivered to alpha's open turn");

        test::enqueue_completion(host, "alpha", kTurn1Tail, kTurn1Full);
        pump_all(4);
        test::require(server.drivers().session(alpha_sid)->open_turn == 1,
                      "Phase 2: turn 1 stayed open awaiting steer command_lifecycle");

        // Disconnect Window A while steer is in-flight; Window B stays continuously connected.
        server.stop_sync_channel();
        win_a.reset();
        link_a.reset();

        // Phase 3: Advance steer reply stream on Window B while Window A is offline, then reconnect Window A mid-stream.
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsrec-steer"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(kSteerPartial));

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* vb = win_b.transcript(alpha_id);
            if (vb && test::is_visible_stream_prefix(vb->streaming_text(), kSteerPartial) &&
                win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse) {
                break;
            }
        }
        {
            const auto* vb = win_b.transcript(alpha_id);
            test::require(vb && test::is_visible_stream_prefix(vb->streaming_text(), kSteerPartial) &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse,
                          "Phase 3: Window B observed live steer stream while Window A disconnected");
        }
        win_b.verify_render_clean();

        // Reconnect Window A mid-stream.
        link_a = std::make_unique<sync::MemoryChannelPair>();
        test::require(server.start_sync_channel(link_a->server_side(), make_server_options()).ok(),
                      "Phase 3: reconnect sync channel for window-a");
        win_a = std::make_unique<WindowPeer>(cfg_a);
        win_a->open(link_a->window_side());
        for (unsigned i = 0; i < 64 && !win_a->ready(); ++i) {
            pump_all(1);
        }
        test::require(win_a->ready(), "Phase 3: reconnected Window A synchronized mid-stream");
        const auto alpha_a2 = win_a->tab("alpha");
        test::require(alpha_a2.session_id == alpha_id,
                      "Phase 3: reconnected Window A resolved identical alpha session_id");
        win_a->select(alpha_a2, [&] { pump_all(4); });
        {
            const auto* va = win_a->transcript(alpha_id);
            test::require(va && test::is_visible_stream_prefix(va->streaming_text(), kSteerPartial) &&
                              win_a->cursor_look(alpha_id) == sync::CursorLook::Pulse,
                          "Phase 3: reconnected Window A caught up live steer stream mid-turn");
        }
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        // Complete steer + Turn 1 -> both windows converge identically (3 entries, Grey, 0 outbox).
        host.enqueue_stdout("alpha", test::make_text_delta(kSteerTail));
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                kSteerFull + R"("})");
        pump_all();

        require_entries(*win_a, alpha_id, expected_after_t1,
                        "Phase 3: reconnected Window A settled all 3 entries verbatim");
        require_entries(win_b, alpha_id, expected_after_t1,
                        "Phase 3: continuous Window B settled all 3 entries identically");
        test::require(server.drivers().session(alpha_sid)->open_turn == 0 &&
                          win_a->cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          count_pending_outbox_rows(server.store()) == 0u &&
                          host.spawned_specs().size() == 1u,
                      "Phase 3: both windows converged cleanly (open_turn==0, Grey, 0 outbox, 1 spawn)");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4: Reconnected Window A submits Turn 2 -> both stream & settle identically (5 entries).
        win_a->type_and_submit(alpha_a2, kTurn2Prompt, [&] { pump_all(4); });
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a->transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial)) {
                break;
            }
        }
        test::enqueue_completion(host, "alpha", kTurn2Tail, kTurn2Full);
        pump_all();

        require_entries(*win_a, alpha_id, expected_after_t2,
                        "Phase 4: Window A settled all 5 entries verbatim");
        require_entries(win_b, alpha_id, expected_after_t2,
                        "Phase 4: Window B settled all 5 entries identically");
        test::require(turn1_sends == 1u && turn2_sends == 1u && alpha_peer_steers == 1u &&
                          host.spawned_specs().size() == 1u &&
                          win_a->cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "Phase 4: Turn 2 settled on single warm driver across both windows");
        win_a->verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4 (reopen): Full server + both-window reopen preserves all 5 entries verbatim with zero replay.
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

        require_entries(win_a, alpha_id, expected_after_t2,
                        "Phase 4 reopen: Window A preserved all 5 entries verbatim");
        require_entries(win_b, alpha_id, expected_after_t2,
                        "Phase 4 reopen: Window B preserved all 5 entries verbatim");
        test::require(turn1_sends == 1u && turn2_sends == 1u && alpha_peer_steers == 1u &&
                          host.spawned_specs().size() == 1u,
                      "Phase 4 reopen: zero duplicate driver spawns or prompt replay");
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
        test_desktop_two_windows_steer_reconnect(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_steer_reconnect_test\n";
    return 0;
}
