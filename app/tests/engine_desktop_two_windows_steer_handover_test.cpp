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

constexpr char kTurn1Prompt[] = "Turn 1 from Window A: steered by beta before live handover.";
constexpr char kTurn1Partial[] = "Turn 1 pre-steer streaming ";
constexpr char kTurn1Suffix[] = "leg done.";
constexpr char kTurn1Full[] = "Turn 1 pre-steer streaming leg done.";

constexpr char kPeer1Subject[] = "handover-steer-one";
constexpr char kPeer1Body[] = "peer-steer-one-before-dual-window-handover";
constexpr char kPeer1ReplyPartial[] = "Steer 1 acknowledged before handover: ";
constexpr char kPeer1ReplySuffix[] = "ok.";
constexpr char kPeer1ReplyFull[] = "Steer 1 acknowledged before handover: ok.";

constexpr char kTurn2Prompt[] = "Turn 2 from handed-over Window B': steered by beta after handover.";
constexpr char kTurn2Partial[] = "Turn 2 pre-steer streaming ";
constexpr char kTurn2Suffix[] = "leg done.";
constexpr char kTurn2Full[] = "Turn 2 pre-steer streaming leg done.";

constexpr char kPeer2Subject[] = "handover-steer-two";
constexpr char kPeer2Body[] = "peer-steer-two-after-dual-window-handover";
constexpr char kPeer2ReplyPartial[] = "Steer 2 acknowledged after handover: ";
constexpr char kPeer2ReplySuffix[] = "verified.";
constexpr char kPeer2ReplyFull[] = "Steer 2 acknowledged after handover: verified.";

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

std::string extract_uuid(std::string_view line) {
    const auto pos = line.find(R"("uuid":")");
    if (pos == std::string_view::npos) return {};
    const auto start = pos + 8;
    const auto end = line.find('"', start);
    if (end == std::string_view::npos) return {};
    return std::string(line.substr(start, end - start));
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel, bool await_handover = false) {
        test::require(window_.open(&channel, await_handover).ok(), "open UnifiedWindowEngine peer");
    }

    void restore_handover(const std::vector<std::uint8_t>& blob) {
        test::require(window_.restore_handover(blob).ok(), "restore window peer handover blob");
    }

    std::vector<std::uint8_t> save_handover() {
        std::vector<std::uint8_t> sync_blob;
        test::require(window_.window_sync() && window_.window_sync()->save_handover(sync_blob).is_ok() &&
                          !sync_blob.empty(),
                      "WindowSync::save_handover succeeded");
        std::vector<std::uint8_t> win_blob;
        test::require(window_.save_handover(win_blob).ok() && !win_blob.empty(),
                      "UnifiedWindowEngine::save_handover succeeded");
        return win_blob;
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
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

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

void verify_transcript_matches(const window::SessionTranscript* tx,
                               const std::vector<TranscriptSnapshot>& expected,
                               const char* label) {
    test::require(tx != nullptr && tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    test::require(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].kind &&
                          entries[i].closed == expected[i].closed &&
                          entries[i].text == expected[i].text,
                      label);
    }
}

void test_two_windows_steer_handover(const char* repo_root) {
    test::Scratch state("nexus-2w-st-ho");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    unsigned alpha_peer_steers = 0;
    std::string steer1_uuid;
    std::string steer2_uuid;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsh-m1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kPeer1Body) != std::string_view::npos) {
            ++alpha_peer_steers;
            steer1_uuid = extract_uuid(line);
            return {};
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsh-m3"}}})",
                test::make_text_delta(kTurn2Partial),
            };
        }
        if (line.find(kPeer2Body) != std::string_view::npos) {
            ++alpha_peer_steers;
            steer2_uuid = extract_uuid(line);
            return {};
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b997";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<TranscriptSnapshot> turn1_settled;
    std::vector<TranscriptSnapshot> all_settled;

    // Phases 1-3: Live server stays up across dual-window handover between Steered Turn 1 and Steered Turn 2.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        std::vector<std::uint8_t> blob_a;
        std::vector<std::uint8_t> blob_b;

        // Phases 1 & 2: Initial Window A + Window B -> Turn 1 + peer steer #1 -> settle (3 entries) -> save handover.
        {
            sync::MemoryChannelPair link_a;
            test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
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
            test::require(sync_b.start().is_ok(), "start Window B ServerSync");
            WindowPeer win_b(cfg_b);
            win_b.open(link_b.window_side());

            auto pump_all = [&](unsigned rounds = 8) {
                for (unsigned r = 0; r < rounds; ++r) {
                    (void)server.tick_bus();
                    server.pump_sync();
                    test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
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
                          "both initial windows reached ready state");

            const auto alpha_a = win_a.tab("alpha");
            const auto alpha_b = win_b.tab("alpha");
            test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                          "both windows bound to identical alpha session_id");
            alpha_id = alpha_a.session_id;
            const std::string alpha_sid = std::to_string(alpha_id);

            win_a.select(alpha_a, [&] { pump_all(3); });
            win_b.select(alpha_b, [&] { pump_all(3); });
            test::require(win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Grey,
                          "clean baseline cursors on both windows");
            win_a.verify_render_clean();
            win_b.verify_render_clean();

            // Phase 2: Window A submits Turn 1 -> beta sends mid-turn peer steer #1 -> settle (3 entries).
            win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
            test::require(pump_until([&] {
                              const auto* drv = server.drivers().session(alpha_sid);
                              const auto* ta = win_a.transcript(alpha_id);
                              const auto* tb = win_b.transcript(alpha_id);
                              return turn1_sends == 1u && drv && drv->open_turn == 1 &&
                                     win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                     win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                     ta && test::is_visible_stream_prefix(ta->streaming_text(), kTurn1Partial) &&
                                     tb && test::is_visible_stream_prefix(tb->streaming_text(), kTurn1Partial);
                          }),
                          "BOTH windows observed Turn 1 streaming prefix");

            bus::SendRequest sreq1;
            sreq1.from_ai = "beta";
            sreq1.to = "alpha";
            sreq1.subject = kPeer1Subject;
            sreq1.body = kPeer1Body;
            test::require(server.bus().send(sreq1).status.ok, "peer bus steer #1 beta -> alpha succeeded");
            test::require(pump_until([&] { return alpha_peer_steers == 1u && !steer1_uuid.empty(); }),
                          "peer steer #1 delivered to open Turn 1 with command uuid");

            test::enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Full);
            test::require(pump_until([&] {
                              const auto* drv = server.drivers().session(alpha_sid);
                              const auto* ta = win_a.transcript(alpha_id);
                              return drv && drv->open_turn == 1 &&
                                     ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2u;
                          }),
                          "pre-steer Turn 1 leg settled while open_turn == 1 awaited steer #1 reply");

            host.enqueue_stdout(
                "alpha",
                std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                    steer1_uuid + R"("})");
            host.enqueue_stdout(
                "alpha",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsh-m2"}}})");
            host.enqueue_stdout("alpha", test::make_text_delta(kPeer1ReplyPartial));
            test::require(pump_until([&] {
                              const auto* ta = win_a.transcript(alpha_id);
                              const auto* tb = win_b.transcript(alpha_id);
                              return ta && test::is_visible_stream_prefix(ta->streaming_text(), kPeer1ReplyPartial) &&
                                     tb && test::is_visible_stream_prefix(tb->streaming_text(), kPeer1ReplyPartial);
                          }),
                          "BOTH windows observed steer #1 reply streaming");

            host.enqueue_stdout(
                "alpha",
                std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                    steer1_uuid + R"("})");
            test::enqueue_completion(host, "alpha", kPeer1ReplySuffix, kPeer1ReplyFull);
            test::require(pump_until([&] {
                              const auto* drv = server.drivers().session(alpha_sid);
                              const auto* ta = win_a.transcript(alpha_id);
                              const auto* tb = win_b.transcript(alpha_id);
                              return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                                     win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                     win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                     ta && ta->streaming_text().empty() && ta->committed_entries().size() == 3u &&
                                     tb && tb->streaming_text().empty() && tb->committed_entries().size() == 3u &&
                                     ta->committed_entries()[2].text == kPeer1ReplyFull &&
                                     tb->committed_entries()[2].text == kPeer1ReplyFull;
                          }),
                          "BOTH initial windows settled steered Turn 1 identically (3 entries)");

            turn1_settled = snapshot_transcript(win_a.transcript(alpha_id));
            verify_transcript_matches(win_b.transcript(alpha_id), turn1_settled,
                                      "Window B Turn 1 transcript matches Window A verbatim");
            win_a.verify_render_clean();
            win_b.verify_render_clean();

            blob_a = win_a.save_handover();
            blob_b = win_b.save_handover();

            sync_b.stop();
            server.stop_sync_channel();
        }

        // Phase 3: Restore BOTH Window A' and Window B' from handover blobs onto live server ->
        // verify 3 entries preserved verbatim with zero replay -> Window B' submits Turn 2 + peer steer #2 -> 6 entries!
        {
            const std::string alpha_sid = std::to_string(alpha_id);
            sync::MemoryChannelPair link_a2;
            test::require(server.start_sync_channel(link_a2.server_side(), make_server_options()).ok(),
                          "restart Window A' sync channel for handover");
            WindowPeer win_a2(cfg_a);
            win_a2.open(link_a2.window_side(), /*await_handover=*/true);
            win_a2.restore_handover(blob_a);

            sync::MemoryChannelPair link_b2;
            sync::ServerSync sync_b2(server.store(), link_b2.server_side(), make_server_options());
            sync_b2.set_active_connection(3);
            sync_b2.set_command_handler(sync::make_submit_prompt_command_handler(
                [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                    if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                        return sync::Status::make(sync::Code::NotFound, "unknown session");
                    }
                    return sync::Status::ok();
                }));
            test::require(sync_b2.start().is_ok(), "restart Window B' ServerSync for handover");
            WindowPeer win_b2(cfg_b);
            win_b2.open(link_b2.window_side(), /*await_handover=*/true);
            win_b2.restore_handover(blob_b);

            auto pump_all = [&](unsigned rounds = 8) {
                for (unsigned r = 0; r < rounds; ++r) {
                    (void)server.tick_bus();
                    server.pump_sync();
                    test::require(sync_b2.tick().is_ok(), "tick handed-over Window B' ServerSync");
                    win_a2.render_frame();
                    win_b2.render_frame();
                }
            };
            auto pump_until = [&](auto&& pred, unsigned max_rounds = 48) {
                for (unsigned i = 0; i < max_rounds; ++i) {
                    if (pred()) return true;
                    pump_all(2);
                }
                return pred();
            };

            test::require(pump_until([&] { return win_a2.ready() && win_b2.ready(); }),
                          "both handed-over windows reached ready state");

            const auto alpha_a2 = win_a2.tab("alpha");
            const auto alpha_b2 = win_b2.tab("alpha");
            test::require(alpha_a2.session_id == alpha_id && alpha_b2.session_id == alpha_id,
                          "handed-over windows preserved alpha session_id");
            win_a2.select(alpha_a2, [&] { pump_all(3); });
            win_b2.select(alpha_b2, [&] { pump_all(3); });

            test::require(pump_until([&] {
                              const auto* ta = win_a2.transcript(alpha_id);
                              const auto* tb = win_b2.transcript(alpha_id);
                              return ta && ta->committed_entries().size() == 3u &&
                                     tb && tb->committed_entries().size() == 3u;
                          }),
                          "both handed-over windows preserved Turn 1 + steered reply");
            verify_transcript_matches(win_a2.transcript(alpha_id), turn1_settled,
                                      "handed-over Window A' preserved Turn 1 verbatim");
            verify_transcript_matches(win_b2.transcript(alpha_id), turn1_settled,
                                      "handed-over Window B' preserved Turn 1 verbatim");
            test::require(host.spawned_specs().size() == 1u && turn1_sends == 1u &&
                              alpha_peer_steers == 1u && turn2_sends == 0u,
                          "zero driver respawn or prompt replay across dual-window handover");
            win_a2.verify_render_clean();
            win_b2.verify_render_clean();

            // Handed-over Window B' submits Turn 2 with a second mid-turn peer steer (#2).
            win_b2.type_and_submit(alpha_b2, kTurn2Prompt, [&] { pump_all(4); });
            test::require(pump_until([&] {
                              const auto* drv = server.drivers().session(alpha_sid);
                              const auto* ta = win_a2.transcript(alpha_id);
                              const auto* tb = win_b2.transcript(alpha_id);
                              return turn2_sends == 1u && drv && drv->open_turn == 2 &&
                                     win_a2.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                     win_b2.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                     ta && test::is_visible_stream_prefix(ta->streaming_text(), kTurn2Partial) &&
                                     tb && test::is_visible_stream_prefix(tb->streaming_text(), kTurn2Partial);
                          }),
                          "BOTH handed-over windows observed Turn 2 streaming prefix");

            bus::SendRequest sreq2;
            sreq2.from_ai = "beta";
            sreq2.to = "alpha";
            sreq2.subject = kPeer2Subject;
            sreq2.body = kPeer2Body;
            test::require(server.bus().send(sreq2).status.ok, "peer bus steer #2 beta -> alpha succeeded");
            test::require(pump_until([&] { return alpha_peer_steers == 2u && !steer2_uuid.empty(); }),
                          "peer steer #2 delivered to open Turn 2 with command uuid");

            test::enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
            test::require(pump_until([&] {
                              const auto* drv = server.drivers().session(alpha_sid);
                              const auto* ta = win_a2.transcript(alpha_id);
                              return drv && drv->open_turn == 2 &&
                                     ta && ta->streaming_text().empty() && ta->committed_entries().size() == 5u;
                          }),
                          "pre-steer Turn 2 leg settled while open_turn == 2 awaited steer #2 reply");

            host.enqueue_stdout(
                "alpha",
                std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                    steer2_uuid + R"("})");
            host.enqueue_stdout(
                "alpha",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsh-m4"}}})");
            host.enqueue_stdout("alpha", test::make_text_delta(kPeer2ReplyPartial));
            test::require(pump_until([&] {
                              const auto* ta = win_a2.transcript(alpha_id);
                              const auto* tb = win_b2.transcript(alpha_id);
                              return ta && test::is_visible_stream_prefix(ta->streaming_text(), kPeer2ReplyPartial) &&
                                     tb && test::is_visible_stream_prefix(tb->streaming_text(), kPeer2ReplyPartial);
                          }),
                          "BOTH handed-over windows observed steer #2 reply streaming");

            host.enqueue_stdout(
                "alpha",
                std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                    steer2_uuid + R"("})");
            test::enqueue_completion(host, "alpha", kPeer2ReplySuffix, kPeer2ReplyFull);
            test::require(pump_until([&] {
                              const auto* drv = server.drivers().session(alpha_sid);
                              const auto* ta = win_a2.transcript(alpha_id);
                              const auto* tb = win_b2.transcript(alpha_id);
                              return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                                     win_a2.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                     win_b2.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                     ta && ta->streaming_text().empty() && ta->committed_entries().size() == 6u &&
                                     tb && tb->streaming_text().empty() && tb->committed_entries().size() == 6u &&
                                     ta->committed_entries()[5].text == kPeer2ReplyFull &&
                                     tb->committed_entries()[5].text == kPeer2ReplyFull;
                          }),
                          "BOTH handed-over windows settled steered Turn 2 identically (6 entries)");

            all_settled = snapshot_transcript(win_a2.transcript(alpha_id));
            verify_transcript_matches(win_b2.transcript(alpha_id), all_settled,
                                      "Window B' transcript matches Window A' verbatim");
            test::require(host.spawned_specs().size() == 1u && turn1_sends == 1u && turn2_sends == 1u &&
                              alpha_peer_steers == 2u && count_pending_outbox_rows(server.store()) == 0u,
                          "single driver spawn, exact 2 peer steers, and zero pending outbox rows");
            win_a2.verify_render_clean();
            win_b2.verify_render_clean();

            sync_b2.stop();
            server.stop_sync_channel();
        }
    }

    // Phase 4: Full server + both-window reopen preserves all 6 entries verbatim with zero spawns/replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start reopened Window A sync channel");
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
        test::require(sync_b.start().is_ok(), "start reopened Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick reopened Window B ServerSync");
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
                      "both reopened windows reached ready state");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "reopened windows preserved alpha session_id");

        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(alpha_b, [&] { pump_all(3); });

        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return ta && ta->committed_entries().size() == 6u &&
                                 tb && tb->committed_entries().size() == 6u;
                      }),
                      "both reopened windows loaded all 6 settled entries");

        verify_transcript_matches(win_a.transcript(alpha_id), all_settled,
                                  "reopened Window A transcript matches verbatim");
        verify_transcript_matches(win_b.transcript(alpha_id), all_settled,
                                  "reopened Window B transcript matches verbatim");
        test::require(host.spawned_specs().size() == spawns_before_reopen &&
                          turn1_sends == 1u && turn2_sends == 1u && alpha_peer_steers == 2u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "zero driver spawns or prompt replay across reopen");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_desktop_two_windows_steer_handover_test <repo_root>\n";
        return 2;
    }
    try {
        test_two_windows_steer_handover(argv[1]);
        std::cout << "app_engine_desktop_two_windows_steer_handover_test: PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_two_windows_steer_handover_test: FAIL: " << e.what() << "\n";
        return 1;
    }
}
