// PORT.md piece D2: which sessions want the person reaches the window's Starlark through the real engine, ServerSync
// and WindowSync: a turn that ends in a question marks its session, a window that views it clears the mark, the window
// reads what the server holds it to view, and a window whose link ends views nothing.
#include "desktop_test_harness.h"
#include "app/sync/attention_record.h"
#include "app/sync/session_action.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::write_fixture;
using nexus::app::test::write_roster_fixtures;

constexpr char kNotices[] = "scripts/views/window_notices.star";
constexpr char kProbe[] = "scripts/views/attention_probe.star";
constexpr char kPrompt[] = "Look at the two fixes.";
constexpr char kBreak[] = "Now break.";
constexpr char kQuestion[] = "Which one should I land?";

std::string call(Desktop& desktop, const char* fn) {
    const auto result = desktop.window().call_view(kProbe, fn);
    if (!result.ok) throw std::runtime_error(std::string(fn) + " failed: " + result.error);
    return result.result_json;
}

void test_attention(const char* repo_root) {
    Scratch state("nexus-attention");
    write_roster_fixtures(state.path,
                          R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    const fs::path game = state.path / "game-copy";
    fs::create_directories(game);
    fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);
    write_fixture(game / kProbe,
                  "def marks():\n"
                  "    return [r[\"facts\"][\"reason\"] + \"/\" + r[\"facts\"][\"text\"] for r in sync_facts(\"session_attention\")]\n"
                  "def views():\n"
                  "    return [r[\"facts\"][\"session_id\"] for r in sync_facts(\"window_view\")]\n"
                  "def runs():\n"
                  "    return [r[\"facts\"][\"run\"] > 0 for r in sync_facts(\"server_run\")]\n");
    // The settings of the notifications cannot be read at first. (The script's own tests, which would refuse it, are left out.)
    std::ifstream shipped(game / kNotices);
    const std::string notices{std::istreambuf_iterator<char>(shipped), {}};
    const std::string head = "def settings(layer = {}):\n";
    require(notices.find(head) != std::string::npos, "the notifications' settings are where this test breaks them");
    std::string broken = notices.substr(0, notices.find("def test_"));
    broken.insert(broken.find(head) + head.size(), "    return {}\n");
    write_fixture(game / kNotices, broken);
    PerSessionMockHost host([](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find(kBreak) != std::string_view::npos) {
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"at-2"}}})",
                make_text_delta("Shall I try again?"),
                R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"the harness broke"})",
            };
        }
        if (line.find(kPrompt) == std::string_view::npos) return {};
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"at-1"}}})",
            make_text_delta(kQuestion),
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
            std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kQuestion + R"("})",
        };
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f6";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

    std::uint64_t id = 0;
    std::string client;
    {
        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        id = alpha.session_id;
        client = desktop.window_sync()->client_id();
        require(desktop.pump_until([&] { return call(desktop, "runs") == "[true]"; }), "the window reads the server's run");
        require(call(desktop, "marks") == "[]" && call(desktop, "views") == "[]", "no mark and no view at first");
        // It says so too: a view of the window before it may still be on its way to the server.
        require(desktop.pump_until([&] { return desktop.window_sync()->acked_command_watermark() == 1; }),
                "a window that nobody looks at says that once");
        desktop.pump(16);
        require(desktop.window_sync()->acked_command_watermark() == 1, "and no more");

        // A mark of a session that no window has holds up no other's.
        require(server.store().transact([](store::Transaction& tx) {
                    return tx.put(sync::kKindAttention, "999", sync::encode_attention_record(
                        {999, {sync::AttentionLevel::NeedsYou, sync::AttentionReason::Failed, 1, "gone"}, {}}));
                }).is_ok(), "a mark that was left behind");
        const auto asks = [&] { return call(desktop, "marks").find(std::string("\"question/") + kQuestion + "\"") != std::string::npos; };
        namespace nc = engine::notice_channel;
        std::vector<nc::Notice> said;
        const auto heard = [&](std::size_t many) {
            for (const auto& channel : desktop.window().notices().take()) {
                nc::Notice notice;
                require(nc::decode(channel, notice), "what the window asks of the app is read");
                said.push_back(notice);
            }
            return said.size() == many;
        };

        // With settings that cannot be read, and none read before, nothing is posted: the person may have turned them off.
        desktop.type_and_submit(desktop.tab("beta"), kPrompt);
        require(desktop.pump_until(asks), "a question marks its session");
        desktop.pump(16);
        require(heard(0), "and is not posted");
        write_fixture(game / kNotices, notices);
        bool changed = false;
        require(desktop.window().reload_starlark_if_changed(&changed).ok && changed, "the settings can be read again");

        // A session that is closed with its mark takes the mark with it, and the notification.
        const auto close = [&] {
            require(desktop.window().send_session_action(sync::kCmdSessionClose, desktop.tab("beta").session_id).is_ok(), "close it");
            return desktop.pump_until([&] { return !asks(); });
        };
        require(close(), "a closed session wants nobody");
        desktop.type_and_submit(desktop.tab("beta"), kPrompt);
        require(desktop.pump_until([&] { return heard(1); }) && said[0].title == "Beta has a question", "its AI's next session is told of");
        const auto closed = said[0].session;
        require(close() && desktop.pump_until([&] { return heard(2); }) && said[1].withdraw && said[1].session == closed,
                "and closed, its notification is taken away");
        said.clear();

        // Nobody looks: one notification, in v1's words.
        desktop.type_and_submit(alpha, kPrompt);
        require(desktop.pump_until(asks), "the question marks the session, with its text");
        require(desktop.pump_until([&] { return heard(1); }), "a notification is asked for");
        std::cout << said[0].title << ": " << said[0].body << '\n';
        require(said[0].session == id && !said[0].withdraw && said[0].title == "Alpha has a question" && said[0].body == kQuestion &&
                    said[0].sound && said[0].when_active,
                "with the AI's name and its own last line");
        desktop.pump(16);
        require(heard(1), "once");

        // The window gets the keyboard, on that tab.
        const auto keyboard = [&](bool has) {
            nexus::core::interface::Input input;
            input.kind = nexus::core::interface::InputKind::focus;
            input.focused = has;
            desktop.window().route_input(input);
        };
        const auto commands = [&] { return desktop.window_sync()->acked_command_watermark(); };
        const auto before = commands();
        keyboard(true);
        require(desktop.pump_until([&] {
                    return call(desktop, "marks") == "[\"failed/gone\"]" && call(desktop, "views") == "[" + std::to_string(id) + "]";
                }),
                "the mark is cleared, and the window reads what it is held to view");
        require(desktop.pump_until([&] { return heard(2); }) && said[1].withdraw && said[1].session == id, "and its notification taken away");
        desktop.pump(16);
        require(commands() == before + 1, "and the server is told once what the window looks at");
        for (const auto& record : server.store().list(sync::kKindWindowView))
            require(record.key != client, "a window's own id is in no record that others read");

        // A turn that breaks marks nothing, whatever it said last: the real driver manager shows the session idle again.
        keyboard(false);
        require(desktop.pump_until([&] { return call(desktop, "views") == "[]"; }), "the window looks away");
        desktop.type_and_submit(alpha, kBreak);
        require(desktop.pump_until([&] {
                    const auto* snap = server.drivers().session(std::to_string(id));
                    return snap->last_turn_errored && snap->open_turn == 0;
                }),
                "the turn broke");
        desktop.pump(16);
        require(call(desktop, "marks") == "[\"failed/gone\"]" && heard(2), "a broken turn is no question to the person");

        // A click shows the session's tab, from any other.
        const auto beta = desktop.tab("beta");
        require(desktop.window().shell().select_tab(beta.tab_id, 1.0).is_ok(), "another tab is in front");
        desktop.window().show_session(id);
        require(desktop.pump_until([&] { return desktop.window().shell().tab_strip().active_tab()->session_id == id; }),
                "a click on the notification shows its session");
        keyboard(true);
        require(desktop.pump_until([&] { return server.attention().desk().viewers() == 1; }), "the window views it again");

        // Its commands go under another name (its file could not be written): what it said under the first is gone with that.
        const auto named = desktop.window_sync()->client_epoch();
        desktop.window_sync()->rejoin_checkpoint();
        require(desktop.pump_until([&] { return desktop.window_sync()->leave_checkpoint(); }) &&
                    desktop.window_sync()->client_epoch() != named, "the window has another name");
        keyboard(false);
        require(desktop.pump_until([&] { return server.attention().desk().viewers() == 0; }), "and looks away under it");
        keyboard(true);
        require(desktop.pump_until([&] { return server.attention().desk().viewers() == 1; }), "and looks again");
    }
    server.stop_sync_channel();
    require(server.attention().desk().viewers() == 0, "a window whose link ended views nothing");
    require(server.store().list(sync::kKindWindowView).empty(), "and its record is gone");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_attention(argv[1]);
        std::cout << "desktop attention: passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
