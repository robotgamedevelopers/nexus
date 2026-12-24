#include "app/tests/spoken_entries.h"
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

constexpr char kTurn1Prompt[] = "Turn 1 from Window A: run a tool call before taking peer mail.";
constexpr char kPreToolText[] = "Running tool check ";
constexpr char kPostToolPartial[] = "Tool check finished: ";
constexpr char kPostToolSuffix[] = "all clear.";
constexpr char kPostToolFull[] = "Tool check finished: all clear.";

constexpr char kPeer1Subject[] = "mid-tool-ping";
constexpr char kPeer1Body[] = "peer-bus-message-arrived-during-tool-call";
constexpr char kPeer1ReplyPartial[] = "Acknowledged mid-tool peer ping: ";
constexpr char kPeer1ReplySuffix[] = "received.";
constexpr char kPeer1ReplyFull[] = "Acknowledged mid-tool peer ping: received.";

constexpr char kPeer2Subject[] = "post-tool-followup";
constexpr char kPeer2Body[] = "peer-bus-followup-after-turn-one";
const std::string kPeer1Shown = std::string("nexus/beta\n") + kPeer1Subject + "\n\n" + kPeer1Body;
const std::string kPeer2Shown = std::string("nexus/beta\n") + kPeer2Subject + "\n\n" + kPeer2Body;
constexpr char kPeer2Partial[] = "Alpha answered follow-up peer mail: ";
constexpr char kPeer2Suffix[] = "done.";
constexpr char kPeer2Full[] = "Alpha answered follow-up peer mail: done.";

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

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        window_.shell().set_hide_mode(false); // Inspect the complete bus envelope.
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

    const sync::SessionStatusRecord* session_status(std::uint64_t sid) const {
        return window_.shell().session_status_for(sid);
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
    out.reserve(nexus::app::test::spoken(*tx).size());
    for (const auto& entry : nexus::app::test::spoken(*tx)) {
        out.push_back(TranscriptSnapshot{entry.kind, entry.closed, entry.text});
    }
    return out;
}

void verify_transcript_matches(const window::SessionTranscript* tx,
                               const std::vector<TranscriptSnapshot>& expected,
                               const char* label) {
    test::require(tx != nullptr && tx->streaming_text().empty(), label);
    const auto& entries = nexus::app::test::spoken(*tx);
    test::require(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].kind &&
                          entries[i].closed == expected[i].closed &&
                          entries[i].text == expected[i].text,
                      label);
    }
}

void test_two_windows_peer_during_tool_call(const char* repo_root) {
    test::Scratch state("nexus-2w-peer-tc");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_human_sends = 0;
    unsigned alpha_peer1_steers = 0;
    unsigned alpha_peer2_sends = 0;
    unsigned beta_sends = 0;
    std::string peer1_steer_uuid;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wptc-m1"}}})",
                test::make_text_delta(kPreToolText),
            };
        }
        if (line.find(kPeer1Body) != std::string_view::npos) {
            ++alpha_peer1_steers;
            const auto pos = line.find(R"("uuid":")");
            if (pos != std::string_view::npos) {
                const auto start = pos + 8;
                const auto end = line.find('"', start);
                if (end != std::string_view::npos) {
                    peer1_steer_uuid.assign(line.substr(start, end - start));
                }
            }
            return {};
        }
        if (line.find(kPeer2Body) != std::string_view::npos) {
            ++alpha_peer2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wptc-m4"}}})",
                test::make_text_delta(kPeer2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b994";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<TranscriptSnapshot> alpha_settled;

    // Phases 1-3: Two simultaneous windows observing alpha mid-tool-call + beta -> alpha peer steer + settlement.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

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

        auto pump_until = [&](auto&& predicate, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (predicate()) return true;
                pump_all(2);
            }
            return predicate();
        };

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached ready state");

        const auto alpha_a = win_a.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        alpha_id = alpha_a.session_id;
        beta_id = beta_a.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id &&
                          alpha_b.session_id == alpha_id && beta_b.session_id == beta_id,
                      "both windows resolved identical distinct alpha and beta session ids");
        const std::string alpha_sid = std::to_string(alpha_id);

        // Phase 1: Window A views alpha, Window B views beta; clean baseline on both.
        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });
        test::require(win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(beta_id) == sync::CursorLook::Grey,
                      "clean baseline cursors on both windows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 on alpha -> pre-tool text + tool_use -> beta sends peer msg mid-tool-call.
        win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          return alpha_human_sends == 1u && alpha_peer1_steers == 0u &&
                                 drv && drv->open_turn == 1 &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kPreToolText) &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse;
                      }),
                      "Turn 1 displayed pre-tool streaming prefix on Window A");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"2wptc-tool","content":[{"type":"tool_use","id":"toolu_2wptc_1","name":"Bash","input":{"command":"git status"}}]}})");
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          return drv && drv->open_turn == 1 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && ta->streaming_text().empty() &&
                                 nexus::app::test::spoken(*ta).size() == 2u &&
                                 nexus::app::test::spoken(*ta)[0].text == kTurn1Prompt &&
                                 nexus::app::test::spoken(*ta)[1].text == kPreToolText;
                      }),
                      "ToolCall sealed pre-tool text while holding open_turn == 1");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        bus::SendRequest sreq1;
        sreq1.from_ai = "beta";
        sreq1.to = "alpha";
        sreq1.subject = kPeer1Subject;
        sreq1.body = kPeer1Body;
        const auto receipt1 = server.bus().send(sreq1);
        test::require(receipt1.status.ok, "peer bus send beta -> alpha succeeded mid-tool-call");

        test::require(pump_until([&] { return alpha_peer1_steers == 1u; }),
                      "mid-tool-call peer message steered cleanly to alpha's open turn");
        pump_all(2);

        {
            const auto* mid_drv = server.drivers().session(alpha_sid);
            const auto* mid_ta = win_a.transcript(alpha_id);
            const auto* mid_sa = win_a.session_status(alpha_id);
            test::require(mid_drv && mid_drv->open_turn == 1 &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                              alpha_human_sends == 1u && alpha_peer1_steers == 1u &&
                              alpha_peer2_sends == 0u && beta_sends == 0u &&
                              host.spawned_specs().size() == 1u &&
                              mid_ta && mid_ta->streaming_text().empty() &&
                              nexus::app::test::spoken(*mid_ta).size() == 2u &&
                              (!mid_sa || (!mid_sa->has_terminal_error && !mid_sa->driver_down)),
                          "mid-tool-call peer steer did not interrupt, corrupt, or respawn alpha");
        }
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Finish tool_result + post-tool reply, then command_lifecycle + steered peer reply -> Turn 1 settles.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_2wptc_1","is_error":false,"content":"clean"}]}})");
        pump_all(2);
        test::require(server.drivers().session(alpha_sid)->open_turn == 1 && alpha_peer1_steers == 1u,
                      "Turn 1 remained open after tool_result with zero duplicate peer delivery");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wptc-m2"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(kPostToolPartial));
        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          return ta && test::is_visible_stream_prefix(ta->streaming_text(), kPostToolPartial);
                      }),
                      "post-tool streaming prefix visible on Window A");
        win_a.verify_render_clean();

        test::enqueue_completion(host, "alpha", kPostToolSuffix, kPostToolFull);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          return drv && drv->open_turn == 1 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && ta->streaming_text().empty() &&
                                 nexus::app::test::spoken(*ta).size() == 3u &&
                                 nexus::app::test::spoken(*ta)[2].text == kPostToolFull;
                      }),
                      "tool-call leg settled while turn stayed open for steered peer reply");
        win_a.verify_render_clean();

        test::require(!peer1_steer_uuid.empty(), "mid-tool-call peer steer carried a Claude command uuid");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer1_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wptc-m3"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta(kPeer1ReplyPartial));
        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          return ta && test::is_visible_stream_prefix(ta->streaming_text(), kPeer1ReplyPartial);
                      }),
                      "steered peer reply streaming prefix visible on Window A");
        win_a.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer1_steer_uuid + R"("})");
        test::enqueue_completion(host, "alpha", kPeer1ReplySuffix, kPeer1ReplyFull);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() &&
                                 tb && tb->streaming_text().empty() &&
                                 nexus::app::test::spoken(*ta).size() == 4u &&
                                 nexus::app::test::spoken(*ta)[0].text == kTurn1Prompt &&
                                 nexus::app::test::spoken(*ta)[1].text == kPreToolText &&
                                 nexus::app::test::spoken(*ta)[2].text == kPostToolFull &&
                                 nexus::app::test::spoken(*ta)[3].text == kPeer1ReplyFull &&
                                 nexus::app::test::spoken(*tb).size() == 4u;
                      }),
                      "Turn 1 settled cleanly on BOTH windows after tool call + steered peer reply");

        // Follow-up peer bus message beta -> alpha while idle -> Turn 2 settles on BOTH windows.
        bus::SendRequest sreq2;
        sreq2.from_ai = "beta";
        sreq2.to = "alpha";
        sreq2.subject = kPeer2Subject;
        sreq2.body = kPeer2Body;
        const auto receipt2 = server.bus().send(sreq2);
        test::require(receipt2.status.ok, "follow-up peer bus send beta -> alpha succeeded");

        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          return alpha_peer2_sends == 1u && drv && drv->open_turn == 2 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                                 ta && test::is_visible_stream_prefix(ta->streaming_text(), kPeer2Partial);
                      }, 64),
                      "follow-up peer bus message opened Turn 2 cleanly on alpha");

        test::enqueue_completion(host, "alpha", kPeer2Suffix, kPeer2Full);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                                 win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                                 ta && ta->streaming_text().empty() &&
                                 tb && tb->streaming_text().empty() &&
                                 nexus::app::test::spoken(*ta).size() == 5u &&
                                 nexus::app::test::spoken(*ta)[4].text == kPeer2Full &&
                                 nexus::app::test::spoken(*tb).size() == 5u &&
                                 nexus::app::test::shows_message(*ta, kPeer1Shown) && nexus::app::test::shows_message(*ta, kPeer2Shown) &&
                                 nexus::app::test::shows_message(*tb, kPeer1Shown) && nexus::app::test::shows_message(*tb, kPeer2Shown);
                      }),
                      "Turn 2 settled cleanly on BOTH windows");

        // Cross-check both alpha and beta tabs on both windows.
        win_b.select(alpha_b, [&] { pump_all(3); });
        win_a.select(beta_a, [&] { pump_all(3); });
        alpha_settled = snapshot_transcript(win_a.transcript(alpha_id));
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "Window B alpha transcript matches Window A verbatim");
        const auto* ta_beta = win_a.transcript(beta_id);
        const auto* tb_beta = win_b.transcript(beta_id);
        test::require((!ta_beta || nexus::app::test::spoken(*ta_beta).empty()) &&
                          (!tb_beta || nexus::app::test::spoken(*tb_beta).empty()) &&
                          win_a.cursor_look(beta_id) == sync::CursorLook::Grey &&
                          win_b.cursor_look(beta_id) == sync::CursorLook::Grey &&
                          alpha_human_sends == 1u && alpha_peer1_steers == 1u &&
                          alpha_peer2_sends == 1u && beta_sends == 0u &&
                          count_pending_outbox_rows(server.store()) == 0u,
                      "beta tab remained clean with zero bleed and zero pending outbox rows");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves all entries verbatim with zero spawns/replay.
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

        auto pump_until = [&](auto&& predicate, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (predicate()) return true;
                pump_all(2);
            }
            return predicate();
        };

        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both reopened windows reached ready state");

        const auto alpha_a = win_a.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_b = win_b.tab("beta");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id &&
                          beta_a.session_id == beta_id && beta_b.session_id == beta_id,
                      "reopened windows preserved both alpha and beta session ids");

        win_a.select(alpha_a, [&] { pump_all(3); });
        win_b.select(beta_b, [&] { pump_all(3); });

        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return ta && nexus::app::test::spoken(*ta).size() == alpha_settled.size() &&
                                 tb && nexus::app::test::spoken(*tb).size() == alpha_settled.size();
                      }),
                      "both reopened windows loaded full alpha transcript");

        verify_transcript_matches(win_a.transcript(alpha_id), alpha_settled,
                                  "reopened Window A alpha transcript matches verbatim");
        verify_transcript_matches(win_b.transcript(alpha_id), alpha_settled,
                                  "reopened Window B alpha transcript matches verbatim");
        const auto* ta_beta = win_a.transcript(beta_id);
        const auto* tb_beta = win_b.transcript(beta_id);
        test::require((!ta_beta || nexus::app::test::spoken(*ta_beta).empty()) &&
                          (!tb_beta || nexus::app::test::spoken(*tb_beta).empty()) &&
                          host.spawned_specs().size() == spawns_before_reopen &&
                          alpha_human_sends == 1u && alpha_peer1_steers == 1u &&
                          alpha_peer2_sends == 1u && beta_sends == 0u &&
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
        std::cerr << "usage: app_engine_desktop_two_windows_peer_during_tool_call_test <repo_root>\n";
        return 2;
    }
    try {
        test_two_windows_peer_during_tool_call(argv[1]);
        std::cout << "app_engine_desktop_two_windows_peer_during_tool_call_test: PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_two_windows_peer_during_tool_call_test: FAIL: " << e.what() << "\n";
        return 1;
    }
}
