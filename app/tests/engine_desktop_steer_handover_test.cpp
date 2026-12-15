#include "desktop_test_harness.h"

#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;

constexpr char kTurn1Prompt[] = "Turn 1: live window handover while mid-turn peer steer is in flight.";
constexpr char kTurn1Partial[] = "Turn 1 partial before handover ";
constexpr char kTurn1Suffix[] = "and boundary settled.";
constexpr char kTurn1Full[] = "Turn 1 partial before handover and boundary settled.";

constexpr char kPeerSubject[] = "mid-turn-steer-handover";
constexpr char kPeerBody[] = "peer-bus-steer-in-flight-across-window-handover";
constexpr char kPeerReplyPartial[] = "Steered peer reply on Window 2: ";
constexpr char kPeerReplySuffix[] = "acknowledged.";
constexpr char kPeerReplyFull[] = "Steered peer reply on Window 2: acknowledged.";

constexpr char kTurn2Prompt[] = "Turn 2: follow-up submitted on Window 2 after handover.";
constexpr char kTurn2Partial[] = "Turn 2 on Window 2 ";
constexpr char kTurn2Suffix[] = "done.";
constexpr char kTurn2Full[] = "Turn 2 on Window 2 done.";

sync::ServerOptions make_sync_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName ||
               kind == sync::kKindSessionAgents || kind == sync::kKindSessionMeter ||
               kind == sync::kKindSessionWaits;
    };
    return options;
}

class HandoverDesktop {
public:
    HandoverDesktop(engine::UnifiedServerEngine& server,
                    const engine::EngineConfig& config,
                    const std::vector<std::uint8_t>& handover_blob)
        : server_(server), window_(config) {
        require(server_.start_sync_channel(link_.server_side(), make_sync_options()).ok(),
                "restart local WindowSync server for handed-over window");
        require(window_.open(&link_.window_side(), /*await_handover=*/true).ok(),
                "open handed-over desktop window awaiting handover");
        require(window_.restore_handover(handover_blob).ok(),
                "restore window handover blob");
        pump();
        require(window_.window_sync() && window_.window_sync()->ready(),
                "handed-over desktop WindowSync became ready");
    }
    ~HandoverDesktop() { server_.stop_sync_channel(); }

    void render_once() {
        require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                            "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true)
                    .ok(),
                "render handed-over desktop frame");
    }

    void pump(unsigned rounds = 8) {
        for (unsigned i = 0; i < rounds; ++i) {
            server_.pump_sync();
            render_once();
        }
    }

    template <class Pred>
    bool pump_until(Pred&& pred, unsigned max_rounds = 48) {
        for (unsigned i = 0; i < max_rounds; ++i) {
            if (pred()) return true;
            server_.pump_sync();
            render_once();
        }
        return pred();
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear in handed-over window");
    }

    void select(const window::TabState& t) {
        auto& sh = window_.shell();
        require(sh.select_tab(t.tab_id, 0).is_ok(), "select AI tab on handed-over window");
        pump();
        require(sh.focused_composer_session() == t.session_id,
                "selected tab composer owns focus on handed-over window");
    }

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
        auto& sh = window_.shell();
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(sh.draft_for_session(t.session_id).text == prompt,
                "typed text reached draft on handed-over window");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        window_.route_input(enter);
        pump();
        require(sh.draft_for_session(t.session_id).text.empty(),
                "accepted command cleared draft on handed-over window");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                    frame.node_count > 0u && frame.cmd_count > 0u,
                "handed-over render_active_frame clean");
    }

    window::WindowShell& shell() { return window_.shell(); }
    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void test_steer_live_window_handover_and_reopen(const char* repo_root) {
    Scratch state("nexus-steer-ho");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_human_sends = 0;
    unsigned alpha_peer_steers = 0;
    unsigned beta_sends = 0;
    std::string peer_steer_uuid;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sh-t1"}}})",
                make_text_delta(kTurn1Partial),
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
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sh-t2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b827";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        auto window1 = std::make_unique<Desktop>(server, config);

        const auto alpha = window1->tab("alpha");
        const auto beta = window1->tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");
        window1->select(alpha);
        window1->verify_render_clean();

        // Phase 1: Submit Turn 1 on alpha -> observe open partial stream (open_turn == 1, Pulse).
        window1->type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(*window1, alpha_id);
        require(alpha_human_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix on Window 1");
        require(window1->pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = window1->shell().cursor_for_session(alpha_id).state();
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse;
                }),
                "turn 1 is open with CursorLook::Pulse on Window 1");
        window1->verify_render_clean();

        // Phase 2: Send peer bus steer beta -> alpha mid-turn, then live handover Window 1 -> Window 2.
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        const auto receipt = server.bus().send(sreq);
        require(receipt.status.ok, "peer bus send beta -> alpha succeeded");

        require(window1->pump_until([&] {
                    (void)server.tick_bus();
                    return alpha_peer_steers == 1u;
                }),
                "peer bus message steered mid-turn to alpha");
        require(!peer_steer_uuid.empty() && server.drivers().session(alpha_sid)->open_turn == 1,
                "mid-turn peer steer carried Claude command uuid while turn 1 stayed open");
        window1->verify_render_clean();

        std::vector<std::uint8_t> sync_blob;
        require(window1->window().window_sync()->save_handover(sync_blob).is_ok() && !sync_blob.empty(),
                "WindowSync::save_handover succeeded mid-steer");
        std::vector<std::uint8_t> window_blob;
        require(window1->window().save_handover(window_blob).ok() && !window_blob.empty(),
                "UnifiedWindowEngine::save_handover succeeded mid-steer");

        window1.reset();
        require(server.server_sync() == nullptr, "Window 1 detached cleanly before handover restore");

        HandoverDesktop window2(server, config, window_blob);
        const auto alpha2 = window2.tab("alpha");
        const auto beta2 = window2.tab("beta");
        require(alpha2.session_id == alpha_id && beta2.session_id == beta_id,
                "Window 2 preserved alpha and beta session identities");
        require(window2.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = window2.shell().cursor_for_session(alpha_id).state();
                    const auto* view = window2.transcript(alpha_id);
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse &&
                           view && is_visible_stream_prefix(view->streaming_text(), kTurn1Partial) &&
                           view->committed_entries().size() == 1 &&
                           view->committed_entries()[0].text == kTurn1Prompt;
                }),
                "Window 2 preserved open Turn 1, Pulse cursor, and partial stream across handover");
        require(alpha_human_sends == 1u && alpha_peer_steers == 1u && beta_sends == 0u &&
                    host.spawned_specs().size() == 1u,
                "live handover did not replay Turn 1 or peer steer");
        window2.verify_render_clean();

        // Phase 3: Complete Turn 1 on Window 2 (pre-steer boundary -> command_lifecycle -> steered reply -> result).
        enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Full);
        require(window2.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = window2.shell().cursor_for_session(alpha_id).state();
                    const auto* view = window2.transcript(alpha_id);
                    return drv && drv->open_turn == 1 && cs.look == sync::CursorLook::Pulse &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Full;
                }),
                "pre-steer boundary settled on Window 2 while keeping turn open for steered peer reply");
        window2.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sh-steer"}}})");
        host.enqueue_stdout("alpha", make_text_delta(kPeerReplyPartial));
        require(window2.pump_until([&] {
                    const auto* view = window2.transcript(alpha_id);
                    return view && is_visible_stream_prefix(view->streaming_text(), kPeerReplyPartial);
                }),
                "steered peer reply streaming prefix visible on Window 2");
        window2.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer_steer_uuid + R"("})");
        enqueue_completion(host, "alpha", kPeerReplySuffix, kPeerReplyFull);
        require(window2.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = window2.shell().cursor_for_session(alpha_id).state();
                    const auto* view = window2.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 3 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Full &&
                           view->committed_entries()[2].text == kPeerReplyFull;
                }),
                "Turn 1 settled cleanly on Window 2 after steered peer reply");
        window2.verify_render_clean();

        // Submit & settle Turn 2 directly on Window 2.
        window2.type_and_submit(alpha2, kTurn2Prompt);
        require(window2.pump_until([&] {
                    const auto* view = window2.transcript(alpha_id);
                    return alpha_human_sends == 2u && view &&
                           is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                }),
                "turn 2 streamed cleanly on Window 2");
        window2.verify_render_clean();

        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        require(window2.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto cs = window2.shell().cursor_for_session(alpha_id).state();
                    const auto* view = window2.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           cs.look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 5 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Full &&
                           view->committed_entries()[2].text == kPeerReplyFull &&
                           view->committed_entries()[3].text == kTurn2Prompt &&
                           view->committed_entries()[4].text == kTurn2Full;
                }),
                "turn 2 settled cleanly on Window 2");
        const auto* beta_view = window2.transcript(beta_id);
        require((!beta_view || (beta_view->committed_entries().empty() && beta_view->streaming_text().empty())) &&
                    beta_sends == 0u,
                "zero cross-session bleed onto beta");
        window2.verify_render_clean();
    }

    // Phase 4: Full server + desktop reopen preserves all 5 entries verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopen kept alpha and beta session identities");
        desktop.select(alpha);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        const auto* view = desktop.transcript(alpha_id);
        const auto* status = desktop.shell().session_status_for(alpha_id);
        require(view && view->streaming_text().empty() &&
                    view->committed_entries().size() == 5 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Full &&
                    view->committed_entries()[2].text == kPeerReplyFull &&
                    view->committed_entries()[3].text == kTurn2Prompt &&
                    view->committed_entries()[4].text == kTurn2Full &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || !status->has_terminal_error),
                "reopen preserved settled history verbatim");
        const auto* beta_view = desktop.transcript(beta_id);
        require(!beta_view || (beta_view->committed_entries().empty() && beta_view->streaming_text().empty()),
                "reopen kept beta clean with zero bleed");
        require(alpha_human_sends == 2u && alpha_peer_steers == 1u && beta_sends == 0u &&
                    host.spawned_specs().size() == 1u,
                "reopen did not replay Turn 1, peer steer, or Turn 2");
        desktop.verify_render_clean();
    }

    std::cout << "desktop steer live handover: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_steer_live_window_handover_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
