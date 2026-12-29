#include "desktop_test_harness.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

constexpr char kAlphaPartial[] = "Alpha draft ";
constexpr char kAlphaTail[] = "accepted.";
constexpr char kAlphaAnswer[] = "Alpha draft accepted.";

constexpr char kBetaPartial[] = "Beta draft ";
constexpr char kBetaTail[] = "accepted.";
constexpr char kBetaAnswer[] = "Beta draft accepted.";

constexpr char kGammaPartial[] = "Gamma draft ";
constexpr char kGammaTail[] = "accepted.";
constexpr char kGammaAnswer[] = "Gamma draft accepted.";

window::TabState find_group_tab(const Desktop& desktop, window::TabGroup group) {
    for (const auto& t : desktop.shell().tab_strip().tabs()) {
        if (t.group == group) return t;
    }
    throw std::runtime_error("expected tab group did not appear");
}

void require_single_turn(const Desktop& desktop,
                         std::uint64_t sid,
                         std::string_view prompt,
                         std::string_view answer,
                         const char* context) {
    const auto* view = desktop.transcript(sid);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == answer,
            context);
}

void test_desktop_rapid_tab_cycle(const char* repo_root) {
    Scratch state("nexus-tab-cycle");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[)"
        R"({"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"],"admin":true},)"
        R"({"name":"gamma","accounts":["fixture"],"admin":true}]})");

    const std::string draft_a = "alpha-draft-0123";
    const std::string draft_b = "beta-draft-4567";
    const std::string draft_c = "gamma-draft-89ab";

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    unsigned gamma_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(draft_a) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-a1"}}})",
                make_text_delta(kAlphaPartial),
            };
        }
        if (seat == "beta" && line.find(draft_b) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-b1"}}})",
                make_text_delta(kBetaPartial),
            };
        }
        if (seat == "gamma" && line.find(draft_c) != std::string_view::npos) {
            ++gamma_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tc-g1"}}})",
                make_text_delta(kGammaPartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7fe";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t gamma_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);
        desktop.open_board();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const auto gamma = desktop.tab("gamma");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        gamma_id = gamma.session_id;
        require(alpha_id != 0 && beta_id != 0 && gamma_id != 0 &&
                    alpha_id != beta_id && beta_id != gamma_id && alpha_id != gamma_id,
                "3 distinct AI sessions provisioned");

        const auto dashboard = find_group_tab(desktop, window::TabGroup::Dashboard);
        window::TabState term_tab;
        term_tab.tab_id = 9001;
        term_tab.group = window::TabGroup::Terminal;
        term_tab.title = "Terminal";
        require(desktop.shell().open_tab(term_tab).is_ok(), "opened Terminal tab");
        const auto terminal = find_group_tab(desktop, window::TabGroup::Terminal);

        // Rapidly cycle 20 times across all 5 tabs while incrementally typing distinct drafts on alpha/beta/gamma.
        const std::array<window::TabState, 5> ring = {alpha, dashboard, beta, terminal, gamma};
        const std::array<std::string_view, 4> chunks_a = {"alpha-", "draft-", "01", "23"};
        const std::array<std::string_view, 4> chunks_b = {"beta-", "draft-", "45", "67"};
        const std::array<std::string_view, 4> chunks_c = {"gamma-", "draft-", "89", "ab"};
        std::string built_a;
        std::string built_b;
        std::string built_c;

        for (std::size_t step = 0; step < 20; ++step) {
            const auto& t = ring[step % ring.size()];
            require(desktop.shell().select_tab(t.tab_id, 0).is_ok(), "rapid select_tab succeeded");
            desktop.render_once();
            desktop.verify_render_clean();

            if (t.group == window::TabGroup::Ai) {
                require(desktop.selected_session() == t.session_id,
                        "AI tab owns exact focused_composer_session");
                const std::size_t round = step / ring.size();
                ci::Input text;
                text.kind = ci::InputKind::text;
                if (t.session_id == alpha_id) {
                    text.text = std::string(chunks_a[round]);
                    built_a += chunks_a[round];
                } else if (t.session_id == beta_id) {
                    text.text = std::string(chunks_b[round]);
                    built_b += chunks_b[round];
                } else if (t.session_id == gamma_id) {
                    text.text = std::string(chunks_c[round]);
                    built_c += chunks_c[round];
                }
                desktop.window().route_input(text);
                desktop.verify_render_clean();
            } else {
                require(desktop.selected_session() == 0u,
                        "non-AI tab (Dashboard/Terminal) clears focused_composer_session to 0");
            }

            require(desktop.shell().draft_for_session(alpha_id).text == built_a &&
                        desktop.shell().draft_for_session(beta_id).text == built_b &&
                        desktop.shell().draft_for_session(gamma_id).text == built_c,
                    "zero draft bleed across rapid 5-tab cycling");
        }

        require(built_a == draft_a && built_b == draft_b && built_c == draft_c,
                "all 3 drafts assembled verbatim across 20 cycles");
        require(alpha_sends == 0 && beta_sends == 0 && gamma_sends == 0,
                "rapid cycling and typing produced zero premature sends");

        // Submit all 3 preserved drafts cleanly via Enter.
        auto submit_existing_draft = [&](const window::TabState& t) {
            desktop.select(t);
            ci::Input enter;
            enter.kind = ci::InputKind::key_down;
            enter.key_sym = 13;
            nexus::app::test::send_with_enter(desktop.window(), enter);
            desktop.pump();
            require(desktop.shell().draft_for_session(t.session_id).text.empty(),
                    "submitted preserved draft cleared");
        };

        submit_existing_draft(alpha);
        submit_existing_draft(beta);
        submit_existing_draft(gamma);
        require(alpha_sends == 1 && beta_sends == 1 && gamma_sends == 1 &&
                    host.spawned_specs().size() == 3,
                "submitting all 3 preserved drafts launched each AI once");

        const auto* a1 = wait_for_stream(desktop, alpha_id);
        const auto* b1 = wait_for_stream(desktop, beta_id);
        const auto* g1 = wait_for_stream(desktop, gamma_id);
        require(a1 && is_visible_stream_prefix(a1->streaming_text(), kAlphaPartial) &&
                    b1 && is_visible_stream_prefix(b1->streaming_text(), kBetaPartial) &&
                    g1 && is_visible_stream_prefix(g1->streaming_text(), kGammaPartial),
                "all 3 AIs streamed partial replies");

        enqueue_completion(host, "alpha", kAlphaTail, kAlphaAnswer);
        enqueue_completion(host, "beta", kBetaTail, kBetaAnswer);
        enqueue_completion(host, "gamma", kGammaTail, kGammaAnswer);
        desktop.pump();
        desktop.verify_render_clean();

        require_single_turn(desktop, alpha_id, draft_a, kAlphaAnswer, "alpha settled cleanly");
        require_single_turn(desktop, beta_id, draft_b, kBetaAnswer, "beta settled cleanly");
        require_single_turn(desktop, gamma_id, draft_c, kGammaAnswer, "gamma settled cleanly");
    }

    // Reopen server + desktop -> all 3 transcripts persist verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id &&
                    desktop.tab("beta").session_id == beta_id &&
                    desktop.tab("gamma").session_id == gamma_id,
                "reopened roster retained all 3 AI session identities");
        require_single_turn(desktop, alpha_id, draft_a, kAlphaAnswer, "reopened alpha verbatim");
        require_single_turn(desktop, beta_id, draft_b, kBetaAnswer, "reopened beta verbatim");
        require_single_turn(desktop, gamma_id, draft_c, kGammaAnswer, "reopened gamma verbatim");
        require(alpha_sends == 1 && beta_sends == 1 && gamma_sends == 1 &&
                    host.spawned_specs().size() == 3,
                "reopen caused zero replay or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_rapid_tab_cycle(argv[1]);
        std::cout << "desktop rapid 5-tab 20-cycle draft isolation, submit, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
