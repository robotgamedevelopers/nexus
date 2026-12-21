#include "desktop_test_harness.h"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_fixture;

constexpr char kTurn1Prompt[] = "Turn 1 before slash command suite.";
constexpr char kTurn1Partial[] = "Turn 1 partial ";
constexpr char kTurn1Suffix[] = "settled.";
constexpr char kTurn1Answer[] = "Turn 1 partial settled.";
constexpr char kTurn2PathPrompt[] = "/tmp/example check after slash commands";
constexpr char kTurn2Partial[] = "Path prompt ";
constexpr char kTurn2Suffix[] = "answered.";
constexpr char kTurn2Answer[] = "Path prompt answered.";

void test_desktop_slash_command_suite(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    const auto binary = (state.path.root_path() / "fixture/bin/claude").generic_string();
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sc-t1"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Partial + R"("}}})",
            };
        }
        if (line.find(kTurn2PathPrompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sc-t2"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Partial + R"("}}})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b802";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::size_t expected_entries_on_reopen = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");

        // 1. Complete Turn 1 baseline.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return sends == 1 && view && is_visible_stream_prefix(view->streaming_text(), kTurn1Partial);
                }),
                "turn 1 displayed visible streaming prefix");

        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Suffix + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn1Answer + R"("})");
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Answer;
                }),
                "turn 1 completed cleanly before slash command suite");

        auto submit_expecting_notice = [&](std::string_view cmd, std::string_view expected_substr,
                                           const char* label) {
            const auto* before = desktop.transcript(alpha_id);
            const std::size_t prev_count = before ? before->committed_entries().size() : 0;
            desktop.type_and_submit(alpha, cmd);
            require(desktop.pump_until([&] {
                        const auto* view = desktop.transcript(alpha_id);
                        return view && view->committed_entries().size() == prev_count + 1 &&
                               view->committed_entries().back().kind == window::TranscriptEntryKind::Notice &&
                               view->committed_entries().back().text.find(expected_substr) != std::string::npos;
                    }),
                    label);
        };

        // 2. Valid slash commands: /info, /usage, /model (query & set), /effort (query), /stop (idle).
        submit_expecting_notice("/info", "alpha", "/info appended session info notice");
        // This mock has no quota reading. The next command is a barrier
        // that verifies /usage neither added a card nor opened a turn.
        desktop.type_and_submit(alpha, "/usage");
        submit_expecting_notice("/Extra-Usage now", "nexus never buys usage",
                                "purchase command refused locally after silent usage query");
        submit_expecting_notice("/model", "Model: default", "/model query reported default");
        const auto before_model = desktop.transcript(alpha_id)->committed_entries().size();
        desktop.type_and_submit(alpha, "/model sonnet high");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(std::to_string(alpha_id));
                    const auto* settings = desktop.shell().agents_for_session(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->config.model == "sonnet" && drv->config.effort == "high" &&
                           settings && settings->parent_model == "sonnet" && settings->parent_effort == "high" &&
                           drv->transcript.size() == before_model && view && view->streaming_text().empty() &&
                           view->committed_entries().size() == before_model &&
                           view->committed_entries().back().text == "Model: default";
                }),
                "/model sonnet high silently updated both driver and window settings");
        submit_expecting_notice("/effort", "Effort: high", "/effort query reported high");
        desktop.type_and_submit(alpha, "/stop");
        desktop.pump();
        require(sends == 1, "valid slash commands did not send prompts to driver");

        // 3. Malformed / unavailable / hint slash commands never crash or wedge the session.
        submit_expecting_notice("/model a b c", "Use /model [model [effort]]",
                                "malformed /model with extra args produced usage notice");
        submit_expecting_notice("/info extra", "Use /info",
                                "malformed /info with extra arg produced usage notice");
        submit_expecting_notice("/select example", "Use /account <email>.",
                                "/select produced account hint notice");

        // Help is local and modal, even over tabs. No command submission,
        // transcript entry, or change to a message held before opening it.
        namespace ci = nexus::core::interface;
        const auto before_help = desktop.transcript(alpha_id)->committed_entries().size();
        auto& shell = desktop.shell();
        shell.draft_for_session(alpha_id).held_text = "still composing";
        desktop.type_and_submit(alpha, "/help");
        require(shell.help_open() && !desktop.selected_session(), "Help took focus");
        const auto frame = shell.render_active_frame(1000, desktop.window_sync());
        bool title = false;
        bool help_key = false;
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            title |= frame.cmds[i].text == "nexus help";
            help_key |= frame.cmds[i].text == "/help";
        }
        require(title && help_key && !frame.arena_overflow, "Help drew the live sheet");
        auto key = [&](std::uint32_t sym, bool repeated = false) {
            ci::Input input;
            input.kind = ci::InputKind::key_down;
            input.key_sym = sym;
            input.repeated = repeated;
            desktop.window().route_input(input);
        };
        key(32);
        require(shell.help_scroll() > 0, "Space pages down inside Help");
        key(0xff55u);
        require(shell.help_scroll() == 0, "Page Up returns to first row");
        ci::Input event;
        event.kind = ci::InputKind::scroll;
        event.dy = -44;
        desktop.window().route_input(event);
        require(shell.help_scroll() > 0, "wheel scrolls Help");
        event.kind = ci::InputKind::pointer_down;
        event.x = event.y = 1;
        desktop.window().route_input(event);
        event.kind = ci::InputKind::text;
        event.text = "/help";
        desktop.window().route_input(event);
        key(13);
        key(27, true);
        desktop.pump();
        require(shell.help_open() && shell.draft_for_session(alpha_id).text.empty() &&
                    shell.draft_for_session(alpha_id).held_text == "still composing",
                "Help swallowed typing, submit, click and repeated Escape");
        key(27);
        desktop.pump();
        require(!shell.help_open() && desktop.selected_session() == alpha_id,
                "Escape restored focus to prompt");
        require(desktop.transcript(alpha_id)->committed_entries().size() == before_help &&
                    shell.draft_for_session(alpha_id).held_text == "still composing",
                "Help preserved conversation and held message");
        shell.draft_for_session(alpha_id).held_text.clear();

        const auto* after_slash = server.drivers().session(alpha_sid);
        require(after_slash && after_slash->open_turn == 0 &&
                    after_slash->config.model == "sonnet" && after_slash->config.effort == "high",
                "malformed slash commands left valid model/effort intact and session idle");
        require(sends == 1, "malformed/unavailable slash commands did not send prompts to driver");

        // 4. Path-like non-slash prompt (/tmp/example ...) routes as a normal Turn 2 prompt.
        const std::size_t before_t2 = desktop.transcript(alpha_id)->committed_entries().size();
        desktop.type_and_submit(alpha, kTurn2PathPrompt);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return sends == 2 && view && is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                }),
                "turn 2 path-like prompt dispatched and streamed cleanly after slash suite");

        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Suffix + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn2Answer + R"("})");
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == before_t2 + 2 &&
                           view->committed_entries()[before_t2].text == kTurn2PathPrompt &&
                           view->committed_entries()[before_t2 + 1].text == kTurn2Answer;
                }),
                "turn 2 completed cleanly after slash command suite");
        expected_entries_on_reopen = desktop.transcript(alpha_id)->committed_entries().size();
        require(sends == 2 && host.spawned_specs().size() == 1,
                "exact send count (2) on single live driver");
    }

    // 5. Reopen server + desktop window: config + both turns + all notices survive with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() &&
                    view->committed_entries().size() == expected_entries_on_reopen &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Answer &&
                    view->committed_entries()[expected_entries_on_reopen - 2].text == kTurn2PathPrompt &&
                    view->committed_entries().back().text == kTurn2Answer,
                "reopened window transcript preserved both turns and all slash notices in exact order");
        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                    durable->config.model == "sonnet" && durable->config.effort == "high" &&
                    durable->transcript.size() == expected_entries_on_reopen,
                "reopened driver store preserved updated model/effort and full transcript");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "reopen did not replay any prompts or slash commands");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_slash_command_suite(argv[1]);
        std::cout << "desktop slash command suite: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
