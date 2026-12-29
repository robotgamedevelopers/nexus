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
    test::require(tx != nullptr, "begin transaction on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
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
        test::require(window_.render_surface_rgba("scripts/sprint/dashboard.star",
                                                  "build_sprint_dashboard", "", ++frame_, 640,
                                                  360, rgba_, 1.0f, nullptr, true)
                          .ok(),
                      "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        test::require(!frame.arena_overflow, "render_active_frame must not overflow arena");
        test::require(!frame.locked, "render_active_frame must not be locked");
        test::require(!frame.content_blanked, "render_active_frame must not blank content");
        test::require(frame.node_count > 0u, "render_active_frame produced layout nodes");
        test::require(frame.cmd_count > 0u, "render_active_frame produced draw commands");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        test::require(window_.shell().select_tab(t.tab_id, 0).is_ok(),
                      "select AI tab on window peer");
        pump_all();
        test::require(window_.shell().focused_composer_session() == t.session_id,
                      "selected AI tab composer owns focus on window peer");
    }

    void type_and_enter(const window::TabState& t, std::string_view prompt) {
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
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) {
        return &window_.shell().transcript_for_session(sid);
    }

    const sync::SessionStatusRecord* status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
    }

    std::optional<window::SessionStatusBanner> banner(std::uint64_t sid) const {
        return window_.shell().session_status_banner_for(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

// The prompt whose server died handing it over, before the driver had it: it goes once, by itself (v1 stores a prompt in the
// step that counts it).
constexpr char kCrashedDispatchPrompt[] = "A prompt whose server died before the driver had it.";
constexpr char kCrashedPartial[] = "Not lost, ";
constexpr char kCrashedTail[] = "sent once.";
constexpr char kCrashedAnswer[] = "Not lost, sent once.";

void require_all_turns(WindowPeer& peer, std::uint64_t sid,
                       std::string_view p1, std::string_view a1,
                       std::string_view p2, std::string_view a2,
                       const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 6 &&
                      entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == p1 &&
                      entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == a1 &&
                      entries[2].kind == window::TranscriptEntryKind::Person && entries[2].text == kCrashedDispatchPrompt &&
                      entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed && entries[3].text == kCrashedAnswer &&
                      entries[4].kind == window::TranscriptEntryKind::Person && entries[4].text == p2 &&
                      entries[5].kind == window::TranscriptEntryKind::Ai && entries[5].closed && entries[5].text == a2,
                  context);
}

void test_two_windows_outbox_recovery(const char* repo_root) {
    test::Scratch state("nexus-two-win-outbox");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    constexpr char kTurn1Prompt[] = "Window A baseline turn one before outbox crash.";
    constexpr char kTurn1Partial[] = "Baseline turn one ";
    constexpr char kTurn1Tail[] = "settled.";
    constexpr char kTurn1Answer[] = "Baseline turn one settled.";

    constexpr char kTurn2Prompt[] = "Window B explicit follow-up after outbox recovery.";
    constexpr char kTurn2Partial[] = "Explicit follow-up ";
    constexpr char kTurn2Tail[] = "settled cleanly.";
    constexpr char kTurn2Answer[] = "Explicit follow-up settled cleanly.";

    unsigned turn1_sends = 0;
    unsigned crashed_req_sends = 0;
    unsigned turn2_sends = 0;

    bus::ManualClock clock;
    engine::EngineConfig base_cfg;
    base_cfg.state_dir = state.path.string();
    base_cfg.roster_selection_path = (state.path / "selection-server.bin").string();
    base_cfg.game_dir = repo_root;
    base_cfg.day1_bridge_nova_clis = false;
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b813";
    base_cfg.clock_override = &clock;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::string req_a_id;

    // Phases 1 & 2: Baseline Turn 1 across both windows, then persist in-flight Dispatching outbox row & crash.
    {
        test::PerSessionMockHost host1([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kTurn1Prompt) != std::string_view::npos) {
                ++turn1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"two-t1"}}})",
                    test::make_text_delta(kTurn1Partial),
                };
            }
            if (line.find(kCrashedDispatchPrompt) != std::string_view::npos) {
                ++crashed_req_sends;
            }
            return {};
        });
        engine::EngineConfig cfg = base_cfg;
        cfg.driver_process_host_override = &host1;

        engine::UnifiedServerEngine server(cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine #1");

        {
            engine::EngineConfig cfg_a = cfg;
            cfg_a.sync_client_id = "window-a";
            cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

            engine::EngineConfig cfg_b = cfg;
            cfg_b.sync_client_id = "window-b";
            cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

            sync::MemoryChannelPair link_a;
            test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                          "start Window A sync channel #1");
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
            test::require(sync_b.start().is_ok(), "start Window B ServerSync #1");
            WindowPeer win_b(cfg_b);
            win_b.open(link_b.window_side());

            auto pump_all = [&](unsigned rounds = 8) {
                for (unsigned r = 0; r < rounds; ++r) {
                    server.pump_sync();
                    test::require(sync_b.tick().is_ok(), "tick Window B ServerSync #1");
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

            test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                          "both windows reached ready sync state");
            const auto alpha_a = win_a.tab("alpha");
            const auto alpha_b = win_b.tab("alpha");
            alpha_id = alpha_a.session_id;
            test::require(alpha_id != 0 && alpha_b.session_id == alpha_id,
                          "both windows share identical alpha session identity");
            win_a.select(alpha_a, [&] { pump_all(4); });
            win_b.select(alpha_b, [&] { pump_all(4); });

            win_a.type_and_enter(alpha_a, kTurn1Prompt);
            test::require(pump_until([&] {
                              const auto* va = win_a.transcript(alpha_id);
                              const auto* vb = win_b.transcript(alpha_id);
                              return turn1_sends == 1u &&
                                     va && test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                                     vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial);
                          }),
                          "both windows observed Turn 1 live stream");
            test::enqueue_completion(host1, "alpha", kTurn1Tail, kTurn1Answer);
            test::require(pump_until([&] {
                              const auto* va = win_a.transcript(alpha_id);
                              const auto* vb = win_b.transcript(alpha_id);
                              return win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                     win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                     va && va->streaming_text().empty() && va->committed_entries().size() == 2 &&
                                     va->committed_entries()[1].text == kTurn1Answer &&
                                     vb && vb->streaming_text().empty() && vb->committed_entries().size() == 2 &&
                                     vb->committed_entries()[1].text == kTurn1Answer;
                          }),
                          "both windows settled Turn 1 identically (2 entries, Grey cursor)");
            win_a.verify_render_clean();
            win_b.verify_render_clean();
        }

        // Phase 2: Persist in-flight Dispatching outbox row and drop server without pumping.
        const std::string alpha_sid = std::to_string(alpha_id);
        test::require(server.store().transact([&](store::Transaction& tx) -> store::Status {
                          sync::SyncCommand cmd_a;
                          cmd_a.client_id = "window-a";
                          cmd_a.client_epoch = 1;
                          cmd_a.cmd_seq = 101;
                          cmd_a.name = sync::kCmdSessionSubmitPrompt;
                          sync::SubmitPromptRequest req_a{alpha_sid, kCrashedDispatchPrompt};
                          return sync::enqueue_prompt_in_tx(tx, cmd_a, req_a, req_a_id);
                      }).is_ok() &&
                          !req_a_id.empty(),
                      "enqueued req_a into persisted outbox");
        std::optional<sync::PromptOutboxRecord> claimed;
        test::require(sync::claim_next_queued_prompt(server.store(), claimed).is_ok() &&
                          claimed.has_value() && claimed->request_id == req_a_id &&
                          claimed->state == sync::PromptOutboxState::Dispatching,
                      "claimed req_a into Dispatching state before simulated crash");
        test::require(count_pending_outbox_rows(server.store()) == 1u,
                      "1 Dispatching outbox row persisted before simulated crash");
    }

    // Phases 3 & 4a: Reopen server + both windows -> the prompt being handed over goes once;
    //                Window B submits explicit Turn 2 -> both windows settle identically.
    {
        test::PerSessionMockHost reopen_host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat != "alpha") return {};
            if (line.find(kCrashedDispatchPrompt) != std::string_view::npos) {
                ++crashed_req_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"two-crashed"}}})",
                    test::make_text_delta(kCrashedPartial),
                };
            }
            if (line.find(kTurn2Prompt) != std::string_view::npos) {
                ++turn2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"two-t2"}}})",
                    test::make_text_delta(kTurn2Partial),
                };
            }
            return {};
        });
        engine::EngineConfig cfg = base_cfg;
        cfg.driver_process_host_override = &reopen_host;

        engine::UnifiedServerEngine server(cfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine #2 after outbox crash");

        engine::EngineConfig cfg_a = cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "reopen Window A sync channel #2");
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
        test::require(sync_b.start().is_ok(), "reopen Window B ServerSync #2");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync #2");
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

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both reopened windows reached ready sync state");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "both reopened windows retained alpha session identity");
        win_a.select(alpha_a, [&] { pump_all(4); });
        win_b.select(alpha_b, [&] { pump_all(4); });

        // Phase 3: it goes by itself, once; both windows show it and its answer, and neither a delivery in doubt.
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return crashed_req_sends == 1u && count_pending_outbox_rows(server.store()) == 0u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kCrashedPartial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kCrashedPartial);
                      }),
                      "both windows see the answer to the prompt that was being handed over");
        test::enqueue_completion(reopen_host, "alpha", kCrashedTail, kCrashedAnswer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 4 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 4;
                      }),
                      "both windows settled it");
        for (auto* win : {&win_a, &win_b}) {
            const auto* status = win->status(alpha_id);
            test::require(!status || !status->uncertain_dispatch, "nothing is said of a delivery in doubt");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4a: Explicit follow-up Turn 2 from Window B -> spawns driver cleanly, both windows settle identically.
        win_b.type_and_enter(alpha_b, kTurn2Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return turn2_sends == 1u && reopen_host.spawned_specs().size() == 1u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial);
                      }),
                      "both windows observed Window B explicit follow-up Turn 2 live stream");
        test::enqueue_completion(reopen_host, "alpha", kTurn2Tail, kTurn2Answer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 6 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 6;
                      }),
                      "both windows settled Turn 2 identically");
        require_all_turns(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                          "Window A settled both turns");
        require_all_turns(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                          "Window B settled both turns");
        test::require(crashed_req_sends == 1u && turn1_sends == 1u && turn2_sends == 1u,
                      "each prompt went once");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }

    // Phase 4b: Final server + both-window reopen -> full transcript verbatim, zero spawns/replay.
    {
        test::PerSessionMockHost final_host(
            [&](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
        engine::EngineConfig cfg = base_cfg;
        cfg.driver_process_host_override = &final_host;

        engine::UnifiedServerEngine server(cfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine #3");

        engine::EngineConfig cfg_a = cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "reopen Window A sync channel #3");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        test::require(sync_b.start().is_ok(), "reopen Window B ServerSync #3");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync #3");
                win_a.render_frame();
                win_b.render_frame();
            }
        };
        for (unsigned i = 0; i < 32 && !(win_a.ready() && win_b.ready()); ++i) pump_all(2);
        test::require(win_a.ready() && win_b.ready(), "both final reopened windows reached ready sync state");
        pump_all(4);

        require_all_turns(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                          "final reopened Window A preserved full transcript verbatim");
        require_all_turns(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                          "final reopened Window B preserved full transcript verbatim");
        test::require(final_host.spawned_specs().empty() && count_pending_outbox_rows(server.store()) == 0u &&
                          crashed_req_sends == 1u && turn1_sends == 1u && turn2_sends == 1u,
                      "final reopen caused zero driver spawns or duplicate sends");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_two_windows_outbox_recovery_test <repo-root>");
        }
        test_two_windows_outbox_recovery(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_two_windows_outbox_recovery_test: PASS\n";
    return 0;
}
