// An AI edits the game's scripts and the edit is refused: the last good version stays, nothing of it is drawn in the person's
// window, and the reason is in the answer of that AI's next nexus tool call, once, and in no other's (Glenn, 2026-12-05: "this
// goes to the AI who did the request only"; v1.0.80 docs/ui-configuration.md, "Changing the UI live"). An edit nobody of nexus
// made is in the log alone. Through the real engine and window; two made-up drivers, a clock set by hand, no network.
#include "desktop_test_harness.h"
#include "app/engine/seat_endpoints.h"

#include <algorithm>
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

bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

struct Room {
    explicit Room(const char* repo_root) {
        write_roster_fixtures(
            state.path,
            R"({"version":2,"ais":[{"name":"ada","accounts":["fixture"],"admin":true},{"name":"bo","accounts":["fixture"],"admin":true}]})");
        fs::create_directories(state.path / "game");
        fs::copy(fs::path(repo_root) / "scripts", state.path / "game" / "scripts", fs::copy_options::recursive);
        for (const char* name : {"window_tabs.star", "theme.star", "window_cards.star"}) by_hand(name, false);
        config.state_dir = state.path.string();
        config.game_dir = (state.path / "game").string();
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f4";
        config.clock_override = &clock;
        config.driver_process_host_override = &host;
        config.local_roster_window = true;
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        const auto opened = server->open();
        require(opened.ok(), opened.what.c_str());
        desktop = std::make_unique<Desktop>(*server, config);
        for (const char* ai : {"ada", "bo"}) {
            desktop->type_and_submit(desktop->tab(ai), "work");
            require(desktop->pump_until([&] { return snap(ai).open_turn != 0; }, 400), "both work");
        }
    }
    ~Room() {
        desktop.reset();
        server->close();
    }

    const drivers::SessionSnapshot& snap(const char* ai) const {
        return *server->drivers().session(std::to_string(desktop->tab(ai).session_id));
    }
    fs::path script(const char* name) const { return state.path / "game" / "scripts" / "views" / name; }
    static std::string marked(bool broken) { return broken ? "def broken(:" : "# whole"; }

    // Each script that is edited here ends in a line of its own, "# whole", which an edit makes "def broken(:" and back.
    void by_hand(const char* name, bool broken) {
        const auto file = script(name);
        const auto was = fs::last_write_time(file);
        std::string text;
        {
            std::ifstream in(file, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        const auto at = text.find(marked(!broken));
        if (at == std::string::npos) text += "\n" + marked(broken) + "\n";
        else text.replace(at, marked(!broken).size(), marked(broken));
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
        fs::last_write_time(file, was + std::chrono::seconds(2));
    }
    // What `ai`'s harness says of its own Edit: asked for, then done or not.
    std::string asks(const char* ai, const char* name, bool broken) {
        return asks_with(ai, "Edit", name, R"("old_string":")" + marked(!broken) + R"(","new_string":")" + marked(broken) + "\"");
    }
    std::string asks_with(const char* ai, const char* tool, const char* name, const std::string& input) {
        const auto before = snap(ai).transcript.size();
        const std::string n = std::to_string(++said);
        host.enqueue_stdout(ai, R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m)" + n +
                                    R"(","content":[{"type":"tool_use","id":"t)" + n + R"(","name":")" + tool + R"(","input":{"file_path":")" +
                                    script(name).generic_string() + "\"," + input + "}}]}}");
        require(desktop->pump_until([&] { return snap(ai).transcript.size() > before; }), "the tool is seen");
        return n;
    }
    void answered(const char* ai, const std::string& n, bool failed) {
        host.enqueue_stdout(ai, R"({"type":"user","parent_tool_use_id":null,"message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"t)" +
                                    n + R"(",)" + (failed ? R"("is_error":true,)" : "") + R"("content":"said"}]}})");
        desktop->pump();
    }
    void edits(const char* ai, const char* name, bool broken) {
        const auto n = asks(ai, name, broken);
        by_hand(name, broken);      // the harness's own hand
        answered(ai, n, false);
    }
    // A nexus tool, as the AI's harness calls it.
    std::string calls(const char* ai) {
        return server->seat_endpoints()->send_virtual_request(
            std::to_string(desktop->tab(ai).session_id), false,
            R"({"jsonrpc":"2.0","id":)" + std::to_string(++said) + R"(,"method":"tools/call","params":{"name":"nexus_own","arguments":{"action":"list"}}})");
    }
    bool told(const char* ai) {
        const std::string answer = calls(ai);
        require(has(answer, "\"result\""), "the call is answered");
        require(!has(answer, "starlark_error"), "and by no name of the engine's");
        return has(answer, "was refused");
    }
    void nothing_drawn() {
        desktop->pump();
        const auto& said_there = desktop->shell().diagnostics();
        require(std::none_of(said_there.begin(), said_there.end(), [](const auto& d) { return d.active; }), "nothing is drawn of it");
        require(!desktop->window().starlark_last_error().empty(), "though the window met it");
    }

    Scratch state{"nexus-script-author"};
    int said = 0;
    bus::ManualClock clock;
    PerSessionMockHost host{[](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") == std::string_view::npos) return {};
        return {make_text_delta("working ")};
    }};
    engine::EngineConfig config;
    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::unique_ptr<Desktop> desktop;
};

void its_author_alone(const char* root) {
    Room r(root);
    require(!r.told("ada") && !r.told("bo"), "nothing yet");
    r.edits("ada", "window_tabs.star", true);
    require(!r.told("bo"), "another AI is not told");
    const std::string answer = r.calls("ada");
    require(has(answer, "was refused") && has(answer, "window_tabs.star") && has(answer, "last good version"), answer.c_str());
    require(!r.told("ada") && !r.told("bo"), "once, and still no other");
    r.nothing_drawn();

    r.edits("ada", "window_tabs.star", false);
    require(!r.told("ada") && r.server->starlark_last_error().empty(), "whole again");
    r.edits("ada", "theme.star", true);
    require(!r.told("bo") && r.told("ada") && !r.told("ada"), "the next one refused");
    r.edits("ada", "theme.star", false);

    // By hand, by git or by the person, in a script she edited and in one she did not: nobody of nexus made this version.
    for (const char* name : {"theme.star", "window_cards.star"}) {
        r.by_hand(name, true);
        require(!r.told("ada") && !r.told("bo"), "an edit of no AI is told to none");
        r.nothing_drawn();
        r.by_hand(name, false);
        require(!r.told("ada"), "whole again");
    }
}

// The same words of refusal, of another's version: that one hears them.
void the_same_words_again(const char* root) {
    Room r(root);
    const auto write = [&](const char* ai, const char* more) {
        const auto asked = r.asks_with(ai, "Write", "a_new_one.star", R"("content":"def one(:\n# )" + std::string(more) + "\"");
        write_fixture(r.script("a_new_one.star"), "def one(:\n# " + std::string(more));
        r.answered(ai, asked, false);
    };
    write("ada", "hers");
    require(r.told("ada") && !r.told("ada") && !r.told("bo"), "hers");
    const auto why = r.server->starlark_last_error();
    write("bo", "his own");
    require(r.server->starlark_last_error() == why, "refused in the same words");
    require(!r.told("ada") && r.told("bo") && !r.told("bo"), "his");
}

// A script saved after the look that refused hers is no part of what she is told, nor she of it.
void saved_since(const char* root) {
    Room r(root);
    r.edits("ada", "window_tabs.star", true);
    r.by_hand("window_cards.star", true);
    r.by_hand("window_cards.star", false);
    require(r.told("ada"), "hers alone again");
    r.by_hand("window_tabs.star", false);
    require(!r.told("ada"), "whole again");
    r.edits("bo", "window_tabs.star", true);
    require(!r.told("ada") && r.told("bo"), "his, though it is to the byte what hers was");
}

// Neither calls nexus in between.
void one_right_one_wrong(const char* root) {
    for (const char* first : {"theme.star", "window_tabs.star"}) {
        Room r(root);
        r.by_hand(first, true);
        r.edits("ada", first, false);    // rightly: she mends it
        r.edits("bo", "theme.star", true);
        require(!r.told("ada") && r.told("bo") && !r.told("ada"), "the one whose version it is");
    }
}

void where_it_is_not_sure(const char* root) {
    {
        Room r(root);
        r.edits("ada", "window_tabs.star", true);
        r.edits("bo", "window_tabs.star", false);
        r.edits("bo", "theme.star", true);
        require(r.told("bo") && !r.told("ada"), "hers was mended by another, and the version refused now is his");
    }
    {
        Room r(root);
        r.edits("ada", "window_tabs.star", true);
        r.edits("bo", "theme.star", true);
        require(!r.told("ada") && !r.told("bo"), "a version of two");
    }
    {
        Room r(root);
        r.edits("ada", "window_tabs.star", true);
        r.by_hand("window_cards.star", true);
        require(!r.told("ada") && !r.told("bo"), "a version of hers and a hand's");
    }
    {
        Room r(root);
        r.answered("ada", r.asks("ada", "window_tabs.star", true), true);
        r.by_hand("window_tabs.star", true);
        require(!r.told("ada"), "an edit that failed is no edit");
    }
    {
        Room r(root);
        (void)r.asks("ada", "window_tabs.star", true);
        r.by_hand("window_tabs.star", true);
        require(!r.told("ada"), "nor one that is not done");
    }
    {
        Room r(root);
        const auto n = r.asks("ada", "window_tabs.star", true);
        r.by_hand("window_tabs.star", true);
        std::ofstream(r.script("window_tabs.star"), std::ios::binary | std::ios::app) << "# a hand's\n";
        r.answered("ada", n, false);
        require(!r.told("ada"), "nor is one with a hand's word in it hers");
    }
}

// The other two of Claude's tools that write a file: Write, the whole of it, and MultiEdit, more than one part.
void its_other_tools(const char* root) {
    Room r(root);
    const auto write = [&](const char* text) { write_fixture(r.script("a_new_one.star"), text); };
    const auto asked = r.asks_with("ada", "Write", "a_new_one.star", R"("content":"def one(:\n# two two\n")");
    write("def one(:\n# two two\n");
    r.answered("ada", asked, false);
    require(!r.told("bo") && r.told("ada"), "a script written whole");
    const auto more = r.asks_with("ada", "MultiEdit", "a_new_one.star",
                                  R"("edits":[{"old_string":"one","new_string":"three"},{"old_string":"two","new_string":"four","replace_all":true}])");
    write("def three(:\n# four four\n");
    r.answered("ada", more, false);
    require(!r.told("bo") && r.calls("ada").find("a_new_one.star") != std::string::npos, "and edited in parts");
}

// What asks the scripts something says nothing of it either, to whoever asks, granted or refused.
void a_game_call(const char* root) {
    Room r(root);
    r.edits("ada", "window_tabs.star", true);
    for (const char* fn : {"resolve_theme", "no_such"}) {
        const std::string answer = r.server->seat_endpoints()->send_virtual_request(
            std::to_string(r.desktop->tab("bo").session_id), false,
            R"({"jsonrpc":"2.0","id":7001,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"scripts/views/theme.star","fn":")" +
                std::string(fn) + R"(","args":[]}}})");
        require(has(answer, "7001") && !has(answer, "starlark_error") && !has(answer, "window_tabs.star"), answer.substr(0, 400).c_str());
    }
}

}  // namespace

int main(int argc, char** argv) {
    int failed = argc == 2 ? 0 : 2;
    using Phase = void (*)(const char*);
    for (const auto& [name, phase] : std::vector<std::pair<const char*, Phase>>{
             {"its_author_alone", its_author_alone}, {"one_right_one_wrong", one_right_one_wrong},
             {"the_same_words_again", the_same_words_again}, {"saved_since", saved_since},
             {"where_it_is_not_sure", where_it_is_not_sure}, {"its_other_tools", its_other_tools},
             {"a_game_call", a_game_call}}) {
        if (argc != 2) break;
        try {
            phase(argv[1]);
        } catch (const std::exception& error) {
            std::cerr << name << ": " << error.what() << '\n';
            failed = 1;
        }
    }
    if (failed == 0) std::cout << "desktop script author passed\n";
    return failed;
}
