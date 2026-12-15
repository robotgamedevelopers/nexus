#include "desktop_test_harness.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

constexpr char kAlphaPrompt1[] = "Alpha churn turn 1.";
constexpr char kAlphaPartial1[] = "Alpha turn 1 ";
constexpr char kAlphaTail1[] = "settled disconnected.";
constexpr char kAlphaAnswer1[] = "Alpha turn 1 settled disconnected.";

constexpr char kBetaPrompt1[] = "Beta churn turn 1.";
constexpr char kBetaPartial1[] = "Beta turn 1 ";
constexpr char kBetaTail1[] = "after idle reconnect.";
constexpr char kBetaAnswer1[] = "Beta turn 1 after idle reconnect.";

constexpr char kAlphaPrompt2[] = "Alpha churn turn 2.";
constexpr char kAlphaPartial2[] = "Alpha turn 2 ";
constexpr char kAlphaTail2[] = "finished after reconnect.";
constexpr char kAlphaAnswer2[] = "Alpha turn 2 finished after reconnect.";

constexpr char kBetaPrompt2[] = "Beta churn turn 2.";
constexpr char kBetaPartial2[] = "Beta turn 2 ";
constexpr char kBetaTail2[] = "settled while disconnected.";
constexpr char kBetaAnswer2[] = "Beta turn 2 settled while disconnected.";

void pump_disconnected(engine::UnifiedServerEngine& server, unsigned rounds = 8) {
    require(server.server_sync() == nullptr, "disconnected server released sync channel");
    for (unsigned i = 0; i < rounds; ++i) {
        server.pump_sync();
        (void)server.tick_bus();
    }
}

void require_entries(const Desktop& desktop,
                     std::uint64_t sid,
                     const std::vector<std::pair<std::string_view, std::string_view>>& turns,
                     const char* context) {
    const auto* view = desktop.transcript(sid);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == turns.size() * 2, context);
    for (std::size_t i = 0; i < turns.size(); ++i) {
        require(entries[i * 2].kind == window::TranscriptEntryKind::Person &&
                    entries[i * 2].text == turns[i].first,
                context);
        require(entries[i * 2 + 1].kind == window::TranscriptEntryKind::Ai &&
                    entries[i * 2 + 1].closed &&
                    entries[i * 2 + 1].text == turns[i].second,
                context);
    }
}

void test_desktop_reconnect_churn(const char* repo_root) {
    Scratch state("nexus-reconn-churn");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt1) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rc-a1"}}})",
                make_text_delta(kAlphaPartial1),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt1) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rc-b1"}}})",
                make_text_delta(kBetaPartial1),
            };
        }
        if (seat == "alpha" && line.find(kAlphaPrompt2) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rc-a2"}}})",
                make_text_delta(kAlphaPartial2),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt2) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rc-b2"}}})",
                make_text_delta(kBetaPartial2),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.sync_client_id = "desktop-churn-client";
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7fb";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);

        // --- Cycle 1: disconnect mid-stream on alpha, pump disconnected, settle alpha Turn 1, reconnect ---
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            const auto beta = desktop.tab("beta");
            alpha_id = alpha.session_id;
            beta_id = beta.session_id;
            require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                    "alpha and beta have distinct primary sessions");

            desktop.type_and_submit(alpha, kAlphaPrompt1);
            require(alpha_sends == 1 && host.spawned_specs().size() == 1,
                    "cycle 1 launched alpha once");
            const auto* st = wait_for_stream(desktop, alpha_id);
            require(st && is_visible_stream_prefix(st->streaming_text(), kAlphaPartial1),
                    "cycle 1 alpha streamed partial before disconnect");
        }
        // Desktop is destroyed (transport freed); pump_sync + tick_bus must be UAF-free.
        pump_disconnected(server, 6);
        enqueue_completion(host, "alpha", kAlphaTail1, kAlphaAnswer1);
        pump_disconnected(server, 8);

        // --- Cycle 2: reconnect catch-up, then disconnect while idle, pump disconnected, reconnect & run beta Turn 1 ---
        {
            Desktop desktop(server, config);
            desktop.verify_render_clean();
            require_entries(desktop, alpha_id, {{kAlphaPrompt1, kAlphaAnswer1}},
                            "cycle 1 reconnect caught up to settled alpha Turn 1");
            require(alpha_sends == 1 && beta_sends == 0, "cycle 1 reconnect caused zero replay");
        }
        // Disconnect while idle and pump server.
        pump_disconnected(server, 8);

        {
            Desktop desktop(server, config);
            desktop.verify_render_clean();
            const auto beta = desktop.tab("beta");
            require(beta.session_id == beta_id, "cycle 2 retained beta session identity");
            desktop.type_and_submit(beta, kBetaPrompt1);
            require(beta_sends == 1 && host.spawned_specs().size() == 2,
                    "cycle 2 launched beta once");
            const auto* st = wait_for_stream(desktop, beta_id);
            require(st && is_visible_stream_prefix(st->streaming_text(), kBetaPartial1),
                    "cycle 2 beta streamed partial");
            enqueue_completion(host, "beta", kBetaTail1, kBetaAnswer1);
            desktop.pump();
            require_entries(desktop, beta_id, {{kBetaPrompt1, kBetaAnswer1}},
                            "cycle 2 settled beta Turn 1");

            // --- Cycle 3: start alpha Turn 2 & beta Turn 2 simultaneously, disconnect mid-stream ---
            const auto alpha = desktop.tab("alpha");
            desktop.type_and_submit(alpha, kAlphaPrompt2);
            require(alpha_sends == 2, "cycle 3 submitted alpha Turn 2");
            const auto* a2 = wait_for_stream(desktop, alpha_id);
            require(a2 && is_visible_stream_prefix(a2->streaming_text(), kAlphaPartial2),
                    "cycle 3 alpha Turn 2 streaming before disconnect");

            desktop.type_and_submit(beta, kBetaPrompt2);
            require(beta_sends == 2 && host.spawned_specs().size() == 2,
                    "cycle 3 submitted beta Turn 2 on existing driver");
            const auto* b2 = wait_for_stream(desktop, beta_id);
            require(b2 && is_visible_stream_prefix(b2->streaming_text(), kBetaPartial2),
                    "cycle 3 beta Turn 2 streaming before disconnect");
        }

        // Complete ONLY beta Turn 2 while disconnected; alpha Turn 2 stays open.
        pump_disconnected(server, 4);
        enqueue_completion(host, "beta", kBetaTail2, kBetaAnswer2);
        pump_disconnected(server, 8);

        // Reconnect: verify beta Turn 2 settled while alpha Turn 2 is still open, then settle alpha Turn 2.
        {
            Desktop desktop(server, config);
            desktop.verify_render_clean();
            require_entries(desktop, beta_id,
                            {{kBetaPrompt1, kBetaAnswer1}, {kBetaPrompt2, kBetaAnswer2}},
                            "cycle 3 reconnect caught up to settled beta Turn 2");
            const auto* a2_open = wait_for_stream(desktop, alpha_id);
            require(a2_open && is_visible_stream_prefix(a2_open->streaming_text(), kAlphaPartial2),
                    "cycle 3 reconnect preserved open alpha Turn 2 stream");

            enqueue_completion(host, "alpha", kAlphaTail2, kAlphaAnswer2);
            desktop.pump();
            desktop.verify_render_clean();
            require_entries(desktop, alpha_id,
                            {{kAlphaPrompt1, kAlphaAnswer1}, {kAlphaPrompt2, kAlphaAnswer2}},
                            "cycle 3 settled alpha Turn 2 after reconnect");
            require(alpha_sends == 2 && beta_sends == 2 && host.spawned_specs().size() == 2,
                    "cycles 1-3 had zero duplicate sends or extra spawns");
        }
    }

    // --- Cycle 4: full server + desktop reopen -> all 4 turns persist verbatim, zero replay ---
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.verify_render_clean();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "cycle 4 reopen retained alpha and beta session identities");
        require_entries(desktop, alpha_id,
                        {{kAlphaPrompt1, kAlphaAnswer1}, {kAlphaPrompt2, kAlphaAnswer2}},
                        "cycle 4 reopen preserved both alpha turns verbatim");
        require_entries(desktop, beta_id,
                        {{kBetaPrompt1, kBetaAnswer1}, {kBetaPrompt2, kBetaAnswer2}},
                        "cycle 4 reopen preserved both beta turns verbatim");
        require(alpha_sends == 2 && beta_sends == 2 && host.spawned_specs().size() == 2,
                "cycle 4 reopen caused zero replay or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_reconnect_churn(argv[1]);
        std::cout << "desktop 4-cycle disconnect/pump_sync/reconnect churn across 2 AIs passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
