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

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName ||
               kind == sync::kKindSessionAgents;
    };
    return options;
}

void put_session_agents(store::Store& store, const sync::SessionAgentsRecord& rec) {
    auto tx = store.begin();
    const auto encoded = sync::encode_session_agents_record(rec);
    test::require(tx->put(sync::kKindSessionAgents, std::to_string(rec.session_id), encoded).is_ok(),
                  "put session_agents record");
    test::require(tx->commit().is_ok(), "commit session_agents record");
}

sync::SessionAgentsRecord make_agents_rec(std::uint64_t sid,
                                          std::vector<sync::ChildAgentRun> children) {
    sync::SessionAgentsRecord rec;
    rec.session_id = sid;
    rec.harness = "claude";
    rec.parent_model = "sonnet";
    rec.parent_effort = "high";
    rec.child_count = static_cast<std::uint32_t>(children.size());
    rec.total_agents = 1u + rec.child_count;
    rec.children = std::move(children);
    return rec;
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
        window_.route_input(enter);
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) {
        return &window_.shell().transcript_for_session(sid);
    }

    const sync::SessionAgentsRecord* agents(std::uint64_t sid) const {
        return window_.shell().agents_for_session(sid);
    }

    std::string format_agents(std::uint64_t sid) const {
        return window_.shell().format_agents_for_session(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void require_two_turns(WindowPeer& peer, std::uint64_t sid,
                       std::string_view p1, std::string_view a1,
                       std::string_view p2, std::string_view a2,
                       const char* context) {
    const auto* view = peer.transcript(sid);
    test::require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    test::require(entries.size() == 4 &&
                      entries[0].kind == window::TranscriptEntryKind::Person &&
                      entries[0].text == p1 &&
                      entries[1].kind == window::TranscriptEntryKind::Ai &&
                      entries[1].closed && entries[1].text == a1 &&
                      entries[2].kind == window::TranscriptEntryKind::Person &&
                      entries[2].text == p2 &&
                      entries[3].kind == window::TranscriptEntryKind::Ai &&
                      entries[3].closed && entries[3].text == a2,
                  context);
}

void test_two_windows_child_agents(const char* repo_root) {
    test::Scratch state("nexus-two-win-children");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    constexpr char kTurn1Prompt[] = "Alpha, delegate audit to child workers and report back.";
    constexpr char kTurn1Partial[] = "Delegating audit to ";
    constexpr char kTurn1Tail[] = "child workers — complete.";
    constexpr char kTurn1Answer[] = "Delegating audit to child workers — complete.";

    constexpr char kTurn2Prompt[] = "Window B follow-up after child agents completed.";
    constexpr char kTurn2Partial[] = "Follow-up confirmed ";
    constexpr char kTurn2Tail[] = "across both windows.";
    constexpr char kTurn2Answer[] = "Follow-up confirmed across both windows.";

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twc-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"twc-t2"}}})",
                test::make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig base_cfg;
    base_cfg.state_dir = state.path.string();
    base_cfg.roster_selection_path = (state.path / "selection-server.bin").string();
    base_cfg.game_dir = repo_root;
    base_cfg.day1_bridge_nova_clis = false;
    base_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80d";
    base_cfg.clock_override = &clock;
    base_cfg.driver_process_host_override = &host;
    base_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;

    // Phases 1-4 (live): 1 server + 2 simultaneous windows (window-a, window-b).
    {
        engine::UnifiedServerEngine server(base_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        engine::EngineConfig cfg_a = base_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = base_cfg;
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

        // Phase 1: Baseline ready & clean on both windows.
        test::require(pump_until([&] { return win_a.ready() && win_b.ready(); }),
                      "both windows reached ready sync state");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        const auto beta_a = win_a.tab("beta");
        alpha_id = alpha_a.session_id;
        beta_id = beta_a.session_id;
        test::require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id &&
                          alpha_b.session_id == alpha_id,
                      "both windows share identical alpha session identity");
        win_a.select(alpha_a, [&] { pump_all(4); });
        win_b.select(alpha_b, [&] { pump_all(4); });
        test::require(win_a.agents(alpha_id) == nullptr && win_b.agents(alpha_id) == nullptr,
                      "both windows start with zero child agents");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 + active child agents replicate to BOTH windows.
        win_a.type_and_enter(alpha_a, kTurn1Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return sends == 1u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn1Partial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn1Partial);
                      }),
                      "both windows observed Turn 1 live stream on alpha");

        put_session_agents(server.store(), make_agents_rec(alpha_id, {
            {"worker-1", "sonnet", "high"},
            {"worker-2", "opus", "max"},
        }));
        test::require(pump_until([&] {
                          const auto* aga = win_a.agents(alpha_id);
                          const auto* agb = win_b.agents(alpha_id);
                          return aga && aga->child_count == 2u && aga->total_agents == 3u &&
                                 aga->children.size() == 2u &&
                                 agb && agb->child_count == 2u && agb->total_agents == 3u &&
                                 agb->children.size() == 2u;
                      }),
                      "both windows replicated 2 active child agents on alpha");
        test::require(win_a.agents(alpha_id)->children[0].label == "worker-1" &&
                          win_a.agents(alpha_id)->children[1].label == "worker-2" &&
                          win_b.agents(alpha_id)->children[0].label == "worker-1" &&
                          win_b.agents(alpha_id)->children[1].label == "worker-2" &&
                          win_a.agents(beta_id) == nullptr && win_b.agents(beta_id) == nullptr,
                      "exact child labels replicated to both windows with zero bleed onto beta");
        test::require(win_a.format_agents(alpha_id).find("opus") != std::string::npos &&
                          win_b.format_agents(alpha_id).find("opus") != std::string::npos,
                      "both windows formatted active child agent models");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Remove the first worker while the second is still active.
        put_session_agents(server.store(), make_agents_rec(alpha_id, {{"worker-2", "opus", "max"}}));
        test::require(pump_until([&] {
                          for (const auto* agents : {win_a.agents(alpha_id), win_b.agents(alpha_id)}) {
                              if (!agents || agents->child_count != 1u || agents->total_agents != 2u ||
                                  agents->children.size() != 1u || agents->children.front().label != "worker-2")
                                  return false;
                          }
                          return true;
                      }),
                      "both windows retained only the surviving child");

        // The last child finishes and Turn 1 settles on both windows.
        test::enqueue_completion(host, "alpha", kTurn1Tail, kTurn1Answer);
        put_session_agents(server.store(), make_agents_rec(alpha_id, {}));
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          const auto* aga = win_a.agents(alpha_id);
                          const auto* agb = win_b.agents(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 2 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 2 &&
                                 aga && aga->child_count == 0u && aga->children.empty() && aga->total_agents == 1u &&
                                 agb && agb->child_count == 0u && agb->children.empty() && agb->total_agents == 1u;
                      }),
                      "both windows converged to settled Turn 1 and 0 active child agents");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 4a: Window B submits follow-up Turn 2 -> settles identically on both windows.
        win_b.type_and_enter(alpha_b, kTurn2Prompt);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return sends == 2u &&
                                 va && test::is_visible_stream_prefix(va->streaming_text(), kTurn2Partial) &&
                                 vb && test::is_visible_stream_prefix(vb->streaming_text(), kTurn2Partial);
                      }),
                      "both windows observed Window B Turn 2 live stream");
        test::enqueue_completion(host, "alpha", kTurn2Tail, kTurn2Answer);
        test::require(pump_until([&] {
                          const auto* va = win_a.transcript(alpha_id);
                          const auto* vb = win_b.transcript(alpha_id);
                          return va && va->streaming_text().empty() && va->committed_entries().size() == 4 &&
                                 vb && vb->streaming_text().empty() && vb->committed_entries().size() == 4;
                      }),
                      "both windows settled Turn 2 identically");
        require_two_turns(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                          "Window A settled both turns");
        require_two_turns(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                          "Window B settled both turns");
        test::require(sends == 2u && host.spawned_specs().size() == 1u,
                      "both turns ran on 1 live driver process");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }

    // Phase 4b: Full server + both-window reopen -> verbatim turns + completed child state, zero spawns/replay.
    {
        test::PerSessionMockHost reopen_host(
            [&](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
        engine::EngineConfig rcfg = base_cfg;
        rcfg.driver_process_host_override = &reopen_host;

        engine::UnifiedServerEngine server(rcfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine");

        engine::EngineConfig cfg_a = rcfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = rcfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "reopen Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        test::require(sync_b.start().is_ok(), "reopen Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick reopened Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };
        for (unsigned i = 0; i < 32 && !(win_a.ready() && win_b.ready()); ++i) pump_all(2);
        test::require(win_a.ready() && win_b.ready(), "both reopened windows reached ready sync state");
        pump_all(4);

        test::require(win_a.tab("alpha").session_id == alpha_id &&
                          win_b.tab("alpha").session_id == alpha_id,
                      "both reopened windows retained alpha session identity");
        require_two_turns(win_a, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                          "reopened Window A preserved both turns verbatim");
        require_two_turns(win_b, alpha_id, kTurn1Prompt, kTurn1Answer, kTurn2Prompt, kTurn2Answer,
                          "reopened Window B preserved both turns verbatim");
        const auto* aga = win_a.agents(alpha_id);
        const auto* agb = win_b.agents(alpha_id);
        test::require(aga && aga->child_count == 0u && aga->children.empty() && aga->total_agents == 1u &&
                          agb && agb->child_count == 0u && agb->children.empty() && agb->total_agents == 1u,
                      "both reopened windows preserved completed child-agent state (0 children)");
        test::require(reopen_host.spawned_specs().empty() && sends == 2u,
                      "reopen caused zero driver spawns or duplicate sends");
        win_a.verify_render_clean();
        win_b.verify_render_clean();
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_two_windows_child_agents_test <repo-root>");
        }
        test_two_windows_child_agents(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_two_windows_child_agents_test: PASS\n";
    return 0;
}
