// The person's acts on a session, from the key to the driver, through the real window and server (row 4.12, piece D3):
// Command-Escape, the empty Enter, and the model and effort, each a named sync command (app/sync/session_action.h).
#include "desktop_test_harness.h"
#include "app/sync/session_action.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;
namespace ci = nexus::core::interface;

constexpr char kResult[] = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";
constexpr char kStart[] =
    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m"}}})";

std::string field(std::string_view line, std::string_view key) {
    const std::string open = "\"" + std::string(key) + "\":\"";
    const auto at = line.find(open);
    if (at == std::string_view::npos) return {};
    const auto from = at + open.size();
    return std::string(line.substr(from, line.find('"', from) - from));
}

void press(Desktop& desktop, std::uint32_t key_sym, std::uint32_t modifiers = 0) {
    ci::Input key;
    key.kind = ci::InputKind::key_down;
    key.key_sym = key_sym;
    key.modifiers = modifiers;
    desktop.window().route_input(key);
    require(desktop.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
}

#if defined(__APPLE__)
constexpr auto kCommand = ci::mod::super;
#else
constexpr auto kCommand = ci::mod::alt;
#endif
constexpr std::uint32_t kEnter = 13;
constexpr std::uint32_t kEscape = 27;

void edit(const fs::path& file, const std::string& from, const std::string& to) {
    std::ifstream in(file);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    in.close();
    const auto at = text.find(from);
    require(at != std::string::npos, "the text to edit is in the script");
    text.replace(at, from.size(), to);
    const auto before = fs::last_write_time(file);
    write_fixture(file, text);
    fs::last_write_time(file, before + std::chrono::seconds(5));
}

void run(const char* repo_root) {
    Scratch state("nexus-session-actions");
    write_roster_fixtures(
        state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    const fs::path game = state.path / "game";
    fs::create_directories(game);
    fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);

    std::vector<std::string> lines;     // the person's words written to the driver
    std::string last_uuid;
    unsigned interrupts = 0;
    PerSessionMockHost host([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"interrupt\"") != std::string_view::npos) {
            ++interrupts;
            return {kResult};
        }
        if (field(line, "type") != "user" && line.find("\"role\":\"user\"") == std::string_view::npos) return {};
        lines.emplace_back(line);
        last_uuid = field(line, "uuid");
        return {kStart, make_text_delta("working ")};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d3";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open the server");
    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    const std::string sid = std::to_string(alpha.session_id);
    desktop.select(alpha);
    const auto snap = [&] { return server.drivers().session(sid); };
    const auto working = [&] {
        return snap()->open_turn != 0 &&
               desktop.shell().cursor_for_session(alpha.session_id).state().look == sync::CursorLook::Pulse;
    };

    // 1. An empty Enter with nothing queued sends nothing; with two prompts queued, both go into the turn as one message.
    desktop.type_and_submit(alpha, "first");
    require(desktop.pump_until(working), "the AI works");
    press(desktop, kEnter);
    desktop.pump();
    require(lines.size() == 1 && interrupts == 0, "an empty Enter with nothing queued sends nothing");
    desktop.type_and_submit(alpha, "second");
    desktop.type_and_submit(alpha, "third");
    require(snap()->queue.size() == 2 && lines.size() == 1, "both wait");
    press(desktop, kEnter);
    require(desktop.pump_until([&] { return lines.size() == 2; }), "the queue reached the driver");
    require(lines[1].find(R"(second\n\nthird)") != std::string::npos, "as one message, joined as v1 joins");
    require(snap()->queue.empty() && interrupts == 0, "and nothing was stopped");
    host.enqueue_stdout("alpha", R"({"type":"command_lifecycle","state":"completed","command_uuid":")" + last_uuid + R"("})");
    host.enqueue_stdout("alpha", kResult);
    require(desktop.pump_until([&] { return snap()->open_turn == 0; }), "the turn ends");
    require(lines.size() == 2, "nothing was sent again");

    // 2. The person's rule changed in its script while nexus runs: the next empty Enter joins with it.
    edit(game / "scripts/policy/take_queue.star", R"(JOIN = "\n\n")", R"(JOIN = " / ")");
    bool changed = false;
    require(server.reload_starlark_if_changed(&changed).ok && changed, "the edited script is taken");
    desktop.type_and_submit(alpha, "fourth");
    require(desktop.pump_until(working), "the AI works again");
    desktop.type_and_submit(alpha, "fifth");
    desktop.type_and_submit(alpha, "sixth");
    press(desktop, kEnter);
    require(desktop.pump_until([&] { return lines.size() == 4; }), "the queue reached the driver again");
    require(lines[3].find("fifth / sixth") != std::string::npos, "joined by the edited text");

    // 3. Command-Escape: the blank slate, once, though the window never heard the answer and asks again.
    desktop.type_and_submit(alpha, "dropped");
    require(snap()->queue.size() == 1, "one waits");
    press(desktop, kEscape, kCommand);
    require(desktop.window().tick_window_sync().is_ok(), "the stop is sent");
    server.pump_sync();
    require(interrupts == 1 && snap()->queue.empty() && snap()->stopped_by_person, "stopped, its queue cleared");
    desktop.link().drop_channel_queues(sync::kChannelCmd);
    require(server.drivers().submit_prompt(sid, "a later turn").is_ok(), "a later prompt");
    require(desktop.window_sync()->pending_command_count() == 1, "the window still waits for the stop's answer");
    desktop.window_sync()->on_link_reconnected();
    require(desktop.pump_until([&] { return desktop.window_sync()->pending_command_count() == 0; }),
            "the answer comes on the new link");
    require(interrupts == 1 && !snap()->stopped_by_person, "and the stop was not done a second time");

    // 4. The model and effort: taken without a word; one that is no setting is refused in the conversation.
    const auto entries = snap()->transcript.size();
    require(desktop.window().send_session_action(sync::kCmdSessionSetModel, alpha.session_id, "opus").is_ok() &&
                desktop.window().send_session_action(sync::kCmdSessionSetEffort, alpha.session_id, "high").is_ok(),
            "send the settings");
    require(desktop.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    require(desktop.pump_until([&] { return snap()->config.effort == "high"; }), "the settings are taken");
    require(snap()->config.model == "opus" && snap()->transcript.size() == entries, "and nothing is said");
    require(desktop.window().send_session_action(sync::kCmdSessionSetModel, alpha.session_id, std::string(65, 'm')).is_ok(),
            "send one too long");
    require(desktop.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    require(desktop.pump_until([&] {
                return !snap()->transcript.empty() &&
                       snap()->transcript.back().text ==
                           "The model was not changed: a setting is at most 64 printable characters.";
            }), "the refusal is said");
    require(snap()->config.model == "opus", "and the model is as it was");
    require(desktop.window().send_session_action(sync::kCmdSessionSetEffort, alpha.session_id, "banana").is_ok(),
            "send an effort Claude does not have");
    require(desktop.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    require(desktop.pump_until([&] {
                return snap()->transcript.back().text.find("banana is not a level Claude has") != std::string::npos;
            }), "that refusal is said too");
    require(snap()->config.effort == "high", "and the effort is as it was");
    desktop.type_and_submit(alpha, "/effort bananas");
    require(snap()->config.effort == "high" &&
                snap()->transcript.back().text.find("bananas is not a level Claude has") != std::string::npos,
            "a typed one is judged the same");

    // 5. A session this window was not given is not its to act on.
    require(desktop.window().send_session_action(sync::kCmdSessionStop, alpha.session_id + 1000).is_ok(), "ask it");
    require(desktop.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    require(desktop.pump_until([&] { return desktop.window_sync()->pending_command_count() == 0; }), "it is answered");
    require(!snap()->stopped_by_person, "nothing was stopped");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop session actions: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
