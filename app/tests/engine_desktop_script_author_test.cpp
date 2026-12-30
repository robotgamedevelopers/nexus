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

    // What `ai`'s harness says it does with a file.
    void uses(const char* ai, const char* tool, const fs::path& file) {
        const auto before = snap(ai).transcript.size();
        const std::string n = std::to_string(++said);
        host.enqueue_stdout(ai, R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m)" + n +
                                    R"(","content":[{"type":"tool_use","id":"t)" + n + R"(","name":")" + tool +
                                    R"(","input":{"file_path":")" + file.generic_string() + R"("}}]}})");
        require(desktop->pump_until([&] { return snap(ai).transcript.size() > before && snap(ai).transcript.back().text == tool + (": " + file.generic_string()); }),
                "the tool is seen");
    }
    void write(const char* name, bool broken) {
        const auto file = script(name);
        const auto was = fs::last_write_time(file);
        std::string text;
        {
            std::ifstream in(file, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        const std::string mark = "\ndef broken(:";
        if (const auto at = text.find(mark); at != std::string::npos) text.resize(at);
        text += broken ? mark + std::string(static_cast<std::size_t>(++said), ' ') + "\n" : "\n# whole again " + std::to_string(++said) + "\n";
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
        fs::last_write_time(file, was + std::chrono::seconds(2));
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
    r.uses("bo", "Read", r.script("window_tabs.star"));
    r.uses("ada", "Edit", r.script("window_tabs.star"));
    r.write("window_tabs.star", true);
    require(!r.told("bo"), "one that only read it is not told");
    const std::string answer = r.calls("ada");
    require(has(answer, "was refused") && has(answer, "window_tabs.star") && has(answer, "last good version"), answer.c_str());
    require(!r.told("ada"), "once");
    require(!r.told("bo"), "and still no other");
    r.nothing_drawn();

    // Refused again with another reason, she is told that one; whole again, nothing.
    r.uses("ada", "Edit", r.script("window_tabs.star"));
    r.write("window_tabs.star", false);
    r.write("theme.star", true);
    r.uses("ada", "Write", r.script("theme.star"));
    require(!r.told("bo") && r.told("ada") && !r.told("ada"), "the next refusal");
    r.write("theme.star", false);
    require(!r.told("ada") && r.server->starlark_last_error().empty(), "whole again");

    // One by hand, by git or by the person, after her edits were taken: nobody of nexus made it.
    r.write("window_tabs.star", true);
    require(!r.told("ada") && !r.told("bo"), "an edit of no AI is told to none");
    r.nothing_drawn();
}

// Two wrote scripts, and the reason names one's: that one is told. Where it names neither's, it cannot be known whose it is.
void two_authors(const char* root) {
    Room r(root);
    r.uses("ada", "Edit", r.script("window_tabs.star"));
    r.uses("bo", "Edit", r.script("theme.star"));
    r.write("theme.star", true);
    require(!r.told("ada") && r.told("bo"), "the one whose script it is");
}

void neither_of_two(const char* root) {
    Room r(root);
    r.uses("ada", "Edit", r.script("window_tabs.star"));
    r.uses("bo", "Edit", r.script("theme.star"));
    r.write("window_cards.star", true);
    require(!r.told("ada") && !r.told("bo"), "nobody is told on a guess");
}

}  // namespace

int main(int argc, char** argv) {
    int failed = argc == 2 ? 0 : 2;
    using Phase = void (*)(const char*);
    for (const auto& [name, phase] : std::vector<std::pair<const char*, Phase>>{
             {"its_author_alone", its_author_alone}, {"two_authors", two_authors}, {"neither_of_two", neither_of_two}}) {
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
