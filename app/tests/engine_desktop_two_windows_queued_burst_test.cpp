// Standalone behavioral acceptance test: Mock Desktop Two Simultaneous Windows
// Interleaving Queued Prompts (Window A Starts Turn 1 -> Window B Queues Turn 2 ->
// Window A Queues Turn 3 -> Strict FIFO Drain [1, 2, 3] on Both Windows & Reopen).
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot 1 UnifiedServerEngine + 2 simultaneous desktop windows (window-a, window-b)
//      both viewing alpha via desktop_test_harness.h.
//   2. Window A submits Turn 1 (open_turn == 1, sends == 1, both windows observe live
//      open stream via is_visible_stream_prefix).
//   3. While Turn 1 is STILL OPEN, Window B submits Prompt 2 (queued) AND Window A
//      submits Prompt 3 (queued) -> strict FIFO queue [Prompt 2, Prompt 3] (sends == 1,
//      0 stuck outbox rows).
//   4. Complete Turn 1 -> Prompt 2 drains FIRST -> complete Turn 2 -> Prompt 3 drains
//      SECOND -> complete Turn 3 -> BOTH Window A and Window B display all 6 entries
//      in exact [P1, R1, P2, R2, P3, R3] order with zero duplicates, verify_render_clean(),
//      and full server + desktop reopen preserves verbatim with zero replay
//      (sends == 3, spawned_specs == 1).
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

void run_two_windows_queued_burst_test(const char* repo_root) {
    test::Scratch state("nexus-two-win-qburst");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string p1 = "Turn 1 started by Window A.";
    const std::string r1_part = "Turn 1 open stream ";
    const std::string r1_tail = "completed first.";
    const std::string r1_full = r1_part + r1_tail;

    const std::string p2 = "Turn 2 queued by Window B while Turn 1 is open.";
    const std::string r2_part = "Turn 2 drained first from FIFO ";
    const std::string r2_tail = "and completed second.";
    const std::string r2_full = r2_part + r2_tail;

    const std::string p3 = "Turn 3 queued by Window A while Turn 1 is open.";
    const std::string r3_part = "Turn 3 drained second from FIFO ";
    const std::string r3_tail = "and completed third.";
    const std::string r3_full = r3_part + r3_tail;

    unsigned sends = 0;
    std::vector<int> sent_order;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(p1) != std::string_view::npos) {
            ++sends;
            sent_order.push_back(1);
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qb-1"}}})",
                test::make_text_delta(r1_part),
            };
        }
        if (line.find(p2) != std::string_view::npos) {
            ++sends;
            sent_order.push_back(2);
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qb-2"}}})",
                test::make_text_delta(r2_part),
            };
        }
        if (line.find(p3) != std::string_view::npos) {
            ++sends;
            sent_order.push_back(3);
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"qb-3"}}})",
                test::make_text_delta(r3_part),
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
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b818";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phase 1: Interleaved queued burst across Window A & Window B with strict FIFO drain ---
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

        // 1. Window A submits Turn 1 -> both windows observe live open stream (open_turn == 1, sends == 1).
        win_a.type_and_enter(alpha_a, p1);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 1u && drv && drv->open_turn == 1 &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r1_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r1_part);
        }), "Turn 1 opened and streamed on both windows");
        check(sent_order == std::vector<int>({1}), "only Prompt 1 dispatched initially");
        check(host.spawned_specs().size() == 1u, "alpha driver spawned once");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after Turn 1 submit");

        // 2. While Turn 1 is STILL OPEN, Window B queues Prompt 2 AND Window A queues Prompt 3.
        win_b.type_and_enter(alpha_b, p2);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            return drv && drv->queue.size() == 1u && drv->queue[0].post.text == p2;
        }), "Window B Prompt 2 queued behind open Turn 1");
        check(win_b.draft(alpha_sid).text.empty(), "Window B draft cleared after queueing Prompt 2");

        win_a.type_and_enter(alpha_a, p3);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            return drv && drv->queue.size() == 2u &&
                   drv->queue[0].post.text == p2 && drv->queue[1].post.text == p3;
        }), "Window A Prompt 3 queued behind Prompt 2 in strict FIFO [Prompt 2, Prompt 3]");
        check(win_a.draft(alpha_sid).text.empty(), "Window A draft cleared after queueing Prompt 3");

        {
            const auto* drv = server.drivers().session(alpha_sid_str);
            check(drv && drv->open_turn == 1 && drv->queue.size() == 2u &&
                      drv->queue[0].post.text == p2 && drv->queue[1].post.text == p3,
                  "strict FIFO queue [Prompt 2, Prompt 3] held while Turn 1 remains open");
        }
        check(sends == 1u && sent_order == std::vector<int>({1}),
              "queued prompts did not dispatch prematurely while Turn 1 was open");
        check(outbox_row_count(server.store()) == 0u,
              "zero stuck outbox rows after queueing Prompt 2 and Prompt 3");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // 3. Complete Turn 1 -> Prompt 2 drains FIRST.
        test::enqueue_completion(host, "alpha", r1_tail, r1_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 2u && sent_order == std::vector<int>({1, 2}) &&
                   drv && drv->open_turn == 2 &&
                   drv->queue.size() == 1u && drv->queue[0].post.text == p3 &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r2_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r2_part);
        }), "completing Turn 1 drained Prompt 2 FIRST and streamed Turn 2 to both windows");

        // 4. Complete Turn 2 -> Prompt 3 drains SECOND.
        test::enqueue_completion(host, "alpha", r2_tail, r2_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return sends == 3u && sent_order == std::vector<int>({1, 2, 3}) &&
                   drv && drv->open_turn == 3 && drv->queue.empty() &&
                   ta && tb &&
                   test::is_visible_stream_prefix(ta->streaming_text(), r3_part) &&
                   test::is_visible_stream_prefix(tb->streaming_text(), r3_part);
        }), "completing Turn 2 drained Prompt 3 SECOND and streamed Turn 3 to both windows");

        // 5. Complete Turn 3 -> both windows settle all 6 entries verbatim.
        test::enqueue_completion(host, "alpha", r3_tail, r3_full);
        check(pump_until([&]() {
            const auto* drv = server.drivers().session(alpha_sid_str);
            const auto* ta = win_a.transcript(alpha_sid);
            const auto* tb = win_b.transcript(alpha_sid);
            return drv && drv->open_turn == 0 && drv->next_turn == 4 && drv->queue.empty() &&
                   ta && ta->streaming_text().empty() && ta->committed_entries().size() == 6u &&
                   tb && tb->streaming_text().empty() && tb->committed_entries().size() == 6u;
        }), "completing Turn 3 settled all 3 turns cleanly on both windows");

        verify_turns(win_a.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        verify_turns(win_b.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        check(outbox_row_count(server.store()) == 0u, "zero stuck outbox rows after full FIFO drain");
        check(sends == 3u && sent_order == std::vector<int>({1, 2, 3}) &&
                  host.spawned_specs().size() == 1u,
              "exact FIFO dispatch [1, 2, 3], sends == 3, spawned_specs == 1");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        server.stop_sync_channel();
    }

    // --- Phase 2: Full server + desktop reopen preserves all 6 entries verbatim with zero replay ---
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

        verify_turns(reopened.transcript(alpha_sid), {p1, p2, p3}, {r1_full, r2_full, r3_full});
        const auto* durable = reopened_server.drivers().session(std::to_string(alpha_sid));
        check(durable && durable->open_turn == 0 && durable->next_turn == 4 &&
                  durable->queue.empty() && durable->transcript.size() == 6u,
              "reopened driver store preserved all 6 entries and empty queue");
        check(outbox_row_count(reopened_server.store()) == 0u,
              "reopened store has zero stuck outbox rows");
        reopened.verify_render_clean();

        check(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
              "full reopen must not replay prompts or respawn driver");
        check(sends == 3u && sent_order == std::vector<int>({1, 2, 3}) &&
                  host.spawned_specs().size() == 1u,
              "exact sends == 3 and spawned_specs == 1 across full burst + reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "expected the Nexus source root");
        run_two_windows_queued_burst_test(argv[1]);
        std::cout << "app_engine_desktop_two_windows_queued_burst_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_two_windows_queued_burst_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}
