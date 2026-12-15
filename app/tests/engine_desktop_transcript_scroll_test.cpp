#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

std::string make_turn_prompt(unsigned n) {
    return "Scroll turn " + std::to_string(n) + " prompt.";
}

std::string make_multiline_answer(unsigned n) {
    std::string out;
    for (unsigned line = 1; line <= 8; ++line) {
        if (line > 1) out += "\\n";
        out += "Turn " + std::to_string(n) + " line " + std::to_string(line) +
               ": verifying transcript viewport scrolling and pin-to-bottom behavior.";
    }
    return out;
}

std::string make_multiline_answer_decoded(unsigned n) {
    std::string out;
    for (unsigned line = 1; line <= 8; ++line) {
        if (line > 1) out += '\n';
        out += "Turn " + std::to_string(n) + " line " + std::to_string(line) +
               ": verifying transcript viewport scrolling and pin-to-bottom behavior.";
    }
    return out;
}

constexpr char kTurn5Prompt[] = "Scroll turn 5 prompt while scrolled up.";
constexpr char kTurn5Partial[] = "Turn 5 streaming while unpinned ";
constexpr char kTurn5Suffix[] = "and completed cleanly.";
constexpr char kTurn5Answer[] = "Turn 5 streaming while unpinned and completed cleanly.";

void test_transcript_scroll_pin_unpin_repin_and_reopen(const char* repo_root) {
    Scratch state("nexus-tscroll");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        for (unsigned n = 1; n <= 4; ++n) {
            if (line.find(make_turn_prompt(n)) != std::string_view::npos) {
                ++sends;
                const std::string ans = make_multiline_answer(n);
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ts-m)" +
                        std::to_string(n) + R"("}}})",
                    make_text_delta(ans),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + ans + R"("})",
                };
            }
        }
        if (line.find(kTurn5Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ts-m5"}}})",
                make_text_delta(kTurn5Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b80a";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        require(alpha_id != 0, "alpha has a valid primary session");
        desktop.select(alpha);

        // 1. Complete 4 multi-line turns so transcript exceeds viewport height.
        for (unsigned n = 1; n <= 4; ++n) {
            desktop.type_and_submit(alpha, make_turn_prompt(n));
            require(desktop.pump_until([&] {
                        const auto* view = desktop.transcript(alpha_id);
                        return sends == n && view && view->streaming_text().empty() &&
                               view->committed_entries().size() == static_cast<std::size_t>(n) * 2u;
                    }),
                    "multi-line turn completed cleanly");
        }
        desktop.verify_render_clean();

        // 2. Verify transcript overflows viewport height and is pinned to bottom (auto-follow).
        const auto* t4 = desktop.transcript(alpha_id);
        require(t4 != nullptr, "alpha transcript exists after 4 turns");
        const auto vp_before = t4->viewport(window::HideModeConfig{}, 600.0f, 180.0f);
        require(vp_before.max_scroll_y > 100.0f,
                "4 multi-line turns overflow the 180pt viewport height");
        require(t4->scroll_y() <= vp_before.max_scroll_y && !t4->has_unread_tail(),
                "transcript is pinned cleanly at bottom after turn 4");

        // Deliver user scroll-up input via WindowShell::scroll_transcript_at (positive delta_y scrolls up).
        require(desktop.shell().scroll_transcript_at(320.0f, 160.0f, 240.0f, 1.0),
                "first upward scroll_transcript_at handled");
        const float scroll_after_up1 = desktop.transcript(alpha_id)->scroll_y();
        require(desktop.shell().scroll_transcript_at(320.0f, 160.0f, 240.0f, 1.1),
                "second upward scroll_transcript_at handled");
        desktop.render_once();
        desktop.verify_render_clean();

        const float unpinned_scroll_y = desktop.transcript(alpha_id)->scroll_y();
        require(unpinned_scroll_y >= 0.0f && unpinned_scroll_y < scroll_after_up1,
                "scroll-up moved viewport up monotonically within [0, max_scroll_y)");

        // Stream Turn 5 while scrolled up -> renders cleanly without corrupting entries.
        desktop.type_and_submit(alpha, kTurn5Prompt);
        const auto* t5_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 5 && t5_stream &&
                    is_visible_stream_prefix(t5_stream->streaming_text(), kTurn5Partial),
                "turn 5 streamed cleanly while viewport was scrolled up");
        require(t5_stream->scroll_y() >= 0.0f && t5_stream->scroll_y() <= unpinned_scroll_y + 1.0f,
                "live streaming did not unexpectedly jump scroll_y while unpinned");
        desktop.verify_render_clean();

        // 3. Scroll back to bottom (re-pin), complete Turn 5, and verify clean render.
        const bool scrolled_down = desktop.shell().scroll_transcript_at(320.0f, 160.0f, -100000.0f, 2.0);
        require(scrolled_down, "scroll_transcript_at handled downward scroll back to bottom");
        desktop.render_once();

        enqueue_completion(host, "alpha", kTurn5Suffix, kTurn5Answer);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return view && view->streaming_text().empty() && view->committed_entries().size() == 10 &&
                           view->committed_entries()[8].text == kTurn5Prompt &&
                           view->committed_entries()[9].text == kTurn5Answer;
                }),
                "turn 5 settled cleanly (10 total entries)");
        desktop.verify_render_clean();
        require(sends == 5 && host.spawned_specs().size() == 1,
                "single live driver handled all 5 turns with exact send count");
    }

    // 4. Full server + desktop reopen: all 5 turns (10 entries) persist verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 10,
                "reopened desktop window preserved all 10 entries across 5 turns");
        for (unsigned n = 1; n <= 4; ++n) {
            const std::size_t idx = static_cast<std::size_t>(n - 1) * 2u;
            require(view->committed_entries()[idx].text == make_turn_prompt(n) &&
                        view->committed_entries()[idx + 1].text == make_multiline_answer_decoded(n),
                    "reopened multi-line turn preserved verbatim");
        }
        require(view->committed_entries()[8].text == kTurn5Prompt &&
                    view->committed_entries()[9].text == kTurn5Answer,
                "reopened turn 5 preserved verbatim");
        desktop.verify_render_clean();
        require(sends == 5 && host.spawned_specs().size() == 1,
                "reopen did not replay any of the 5 turns");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_transcript_scroll_pin_unpin_repin_and_reopen(argv[1]);
        std::cout << "desktop transcript scroll pin/unpin/repin and reopen: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
