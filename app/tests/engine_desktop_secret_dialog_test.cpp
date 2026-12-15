#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

// Clearly synthetic dummy string for masked secret-dialog testing (never a real credential).
constexpr char kDummySecret[] = "DUMMY_DIALOG_VALUE_1234";
constexpr char kDummyKeyName[] = "DUMMY_TEST_KEY";

constexpr char kTurn1Prompt[] = "Turn 1 before secret dialog flow.";
constexpr char kTurn1Partial[] = "Turn 1 partial ";
constexpr char kTurn1Suffix[] = "settled.";
constexpr char kTurn1Answer[] = "Turn 1 partial settled.";

constexpr char kTurn2Prompt[] = "Turn 2 after secret dialog submit.";
constexpr char kTurn2Partial[] = "Turn 2 partial ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Answer[] = "Turn 2 partial settled.";

void require_no_secret_in_draw_cmds(const window::RenderedFrame& frame, std::string_view secret,
                                    const char* label) {
    require(!frame.arena_overflow && frame.node_count > 0u && frame.cmd_count > 0u, label);
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        if (!frame.cmds[i].text.empty()) {
            require(frame.cmds[i].text.find(secret) == std::string_view::npos, label);
        }
    }
}

void require_no_secret_in_transcript(const Desktop& desktop, std::uint64_t sid,
                                     std::string_view secret, const char* label) {
    const auto* view = desktop.transcript(sid);
    if (!view) return;
    require(view->streaming_text().find(secret) == std::string::npos, label);
    for (const auto& entry : view->committed_entries()) {
        require(entry.text.find(secret) == std::string::npos, label);
    }
}

void test_secret_dialog_masked_cancel_submit_and_reopen(const char* repo_root) {
    Scratch state("nexus-secdlg");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sd-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sd-t2"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b809";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t anim_step = 1;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        require(alpha_id != 0, "alpha has a valid primary session");
        desktop.select(alpha);

        // 1. Complete Turn 1 baseline (2 entries).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 1 && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Answer);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Answer;
                }),
                "turn 1 settled cleanly (2 entries)");
        desktop.verify_render_clean();

        // 2a. Open secret dialog, paste dummy value, verify masked render + zero DrawCmd leak, then cancel.
        require(desktop.shell().open_secret_prompt(alpha.tab_id, "alpha", "fixture", kDummyKeyName).is_ok(),
                "open user secret prompt");
        require(desktop.shell().secret_dialog().is_open(), "secret dialog is open");
        require(desktop.shell().paste_into_secret_dialog(kDummySecret).is_ok(),
                "paste dummy value into secret dialog");
        const auto masked_display = desktop.shell().secret_dialog().card().pill.masked_display();
        require(!masked_display.empty() && masked_display.find(kDummySecret) == std::string::npos,
                "secret dialog pill masked_display hides raw dummy value");

        const auto open_frame = desktop.shell().render_active_frame(anim_step++, desktop.window_sync());
        require_no_secret_in_draw_cmds(open_frame, kDummySecret,
                                       "open secret dialog DrawCmds never leak raw dummy value");

        const auto cancel_notice = desktop.shell().cancel_secret_dialog(false);
        require(cancel_notice.outcome == window::SecretPromptOutcome::Cancelled &&
                    !desktop.shell().secret_dialog().is_open() &&
                    desktop.shell().secret_dialog().card().pill.secret_bytes.empty(),
                "cancel closed secret dialog and wiped buffer");
        desktop.pump();
        require(sends == 1, "cancelling secret dialog did not submit prompt to driver");

        // 2b. Re-open AI vault prompt, paste dummy value, verify masked render, then submit cleanly.
        require(desktop.shell().open_ai_vault_prompt(
                    alpha.tab_id, "alpha", "fixture", kDummyKeyName, "req-dummy-1").is_ok(),
                "open AI vault secret prompt");
        require(desktop.shell().paste_into_secret_dialog(kDummySecret).is_ok(),
                "paste dummy value into AI vault prompt");

        const auto open_frame2 = desktop.shell().render_active_frame(anim_step++, desktop.window_sync());
        require_no_secret_in_draw_cmds(open_frame2, kDummySecret,
                                       "AI vault dialog DrawCmds never leak raw dummy value");

        unsigned save_calls = 0;
        std::string saved_key;
        std::string saved_value;
        const auto outcome = desktop.shell().submit_secret_dialog(
            [&](const std::string&, const std::string& key_name, const std::string& secret_value) {
                ++save_calls;
                saved_key = key_name;
                saved_value = secret_value;
                return store::Status::ok();
            });
        require(outcome == window::SecretPromptOutcome::Stored && save_calls == 1 &&
                    saved_key == kDummyKeyName && saved_value == kDummySecret,
                "submit_secret_dialog invoked save handler once with exact key/value");
        require(!desktop.shell().secret_dialog().is_open() &&
                    desktop.shell().secret_dialog().card().pill.secret_bytes.empty(),
                "submit closed secret dialog and wiped buffer");

        const auto post_submit_frame = desktop.shell().render_active_frame(anim_step++, desktop.window_sync());
        require_no_secret_in_draw_cmds(post_submit_frame, kDummySecret,
                                       "post-submit DrawCmds never leak raw dummy value");
        require_no_secret_in_transcript(desktop, alpha_id, kDummySecret,
                                        "alpha transcript never contains raw dummy value after submit");
        require(sends == 1, "submitting secret dialog did not dispatch unintended driver prompt");

        // 3. Turn 2 submits, streams, and settles cleanly after secret dialog flow.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        const auto* t2_stream = wait_for_stream(desktop, alpha_id);
        require(sends == 2 && t2_stream &&
                    is_visible_stream_prefix(t2_stream->streaming_text(), kTurn2Partial),
                "turn 2 streamed cleanly after secret dialog");
        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Answer);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return view && view->streaming_text().empty() && view->committed_entries().size() == 4 &&
                           view->committed_entries()[2].text == kTurn2Prompt &&
                           view->committed_entries()[3].text == kTurn2Answer;
                }),
                "turn 2 settled cleanly (4 entries)");
        require_no_secret_in_transcript(desktop, alpha_id, kDummySecret,
                                        "alpha transcript clean after turn 2");
        const auto post_t2_frame = desktop.shell().render_active_frame(anim_step++, desktop.window_sync());
        require_no_secret_in_draw_cmds(post_t2_frame, kDummySecret,
                                       "post-turn-2 DrawCmds never leak raw dummy value");
    }

    // 4. Full server + desktop reopen: both turns survive verbatim with zero replay and zero secret leak.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 4 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Answer &&
                    view->committed_entries()[2].text == kTurn2Prompt &&
                    view->committed_entries()[3].text == kTurn2Answer,
                "reopened desktop window preserved both Turn 1 and Turn 2 verbatim");
        require_no_secret_in_transcript(desktop, alpha_id, kDummySecret,
                                        "reopened transcript never contains raw dummy value");
        const auto reopen_frame = desktop.shell().render_active_frame(anim_step++, desktop.window_sync());
        require_no_secret_in_draw_cmds(reopen_frame, kDummySecret,
                                       "reopened DrawCmds never leak raw dummy value");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "reopen did not replay Turn 1 or Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_secret_dialog_masked_cancel_submit_and_reopen(argv[1]);
        std::cout << "desktop secret dialog flow: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
