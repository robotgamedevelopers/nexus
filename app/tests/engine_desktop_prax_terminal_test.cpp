// The window's terminal tabs, whole (row 4.19): a desktop window engine given the Prax painter over the real server
// engine, whose terminals are real shells read by Prax's own emulator. Command-T opens a tab that fills the page; what
// is typed, before its shell is there too, reaches the shell; its output, its colours and its scrollback are on the
// window; the shell has the view's size; Command-W takes the tab and keeps the shell, Command-Shift-T brings it back in
// its place; a shell that exits takes its tab; a program that reads the mouse is told of it; another window has the same
// terminals; a locked window shows and takes nothing; and a word, a colour, a size and a key changed in Starlark or in
// the layer while it runs are the next frame's.
#include "desktop_test_harness.h"

#include "app/engine/ui_layer_store.h"
#include "app/terminals/vterm/vterm_module.h"
#include "app/window_prax/prax_painter.h"

#include <poll.h>
#include <stdlib.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

namespace core = nexus::core;
namespace ci = nexus::core::interface;
using namespace nexus::app;
using namespace nexus::app::test;
using terminals::TerminalRef;

// Command, which is Alt where there is no such key (v1.0.80: src/window_app.cpp).
#if defined(__APPLE__)
constexpr std::uint32_t kCommand = ci::mod::super;
#else
constexpr std::uint32_t kCommand = ci::mod::alt;
#endif
constexpr std::uint32_t kW = 800, kH = 500;

struct Rig {
    engine::UnifiedServerEngine& server;
    Desktop& desktop;
    std::vector<std::uint8_t> rgba;
    std::uint64_t frame = 5000;

    void step() {
        server.pump_sync();
        require(desktop.window().tick_window_sync().is_ok(), "the window ticks");
        const auto drawn = desktop.window().render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                                "", ++frame, kW, kH, rgba, 1.0f, nullptr, true);
        require(drawn.ok(), "the window draws");
    }
    bool until(const std::function<bool()>& done) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        for (;;) {
            step();
            if (done()) return true;
            if (std::chrono::steady_clock::now() >= end) return false;
            pollfd p{server.terminals_ready_fd(), POLLIN, 0};
            (void)::poll(&p, p.fd >= 0 ? 1 : 0, 10);
        }
    }
    void key(std::uint32_t sym, std::uint32_t modifiers = 0) {
        ci::Input in;
        in.kind = ci::InputKind::key_down;
        in.key_sym = sym;
        in.modifiers = modifiers;
        desktop.window().route_input(in);
        in.kind = ci::InputKind::key_up;
        desktop.window().route_input(in);
    }
    void type(const std::string& text) {
        ci::Input in;
        in.kind = ci::InputKind::text;
        in.text = text;
        desktop.window().route_input(in);
    }
    void run(const std::string& line) {
        type(line);
        key(13);
    }
    std::vector<window::TabState> tabs() const {
        std::vector<window::TabState> out;
        for (const auto& t : desktop.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Terminal) out.push_back(t);
        }
        return out;
    }
    TerminalRef screen(std::uint64_t tab) const {
        for (const auto& v : desktop.window().window_terminals()->terminals()) {
            for (const auto& t : tabs()) {
                if (t.tab_id == tab && t.session_id == v->id) return v;
            }
        }
        return nullptr;
    }
    bool shows(std::uint64_t tab, const std::string& text) {
        const bool ok = until([&] {
            const auto v = screen(tab);
            if (!v) return false;
            for (const auto& line : v->lines) {
                if (line->find(text) != std::string::npos) return true;
            }
            return false;
        });
        if (!ok) {
            std::cerr << "no '" << text << "' in:\n";
            if (const auto v = screen(tab)) {
                for (const auto& line : v->lines) std::cerr << *line << "\n";
            }
        }
        return ok;
    }
    std::uint64_t active() const { return desktop.shell().tab_strip().active_tab_id(); }
    std::size_t near(int r, int g, int b, std::uint32_t from_row = 60) const {
        std::size_t n = 0;
        for (std::size_t i = std::size_t{from_row} * kW * 4u; i + 3 < rgba.size(); i += 4) {
            n += std::abs(rgba[i] - r) <= 6 && std::abs(rgba[i + 1] - g) <= 6 && std::abs(rgba[i + 2] - b) <= 6;
        }
        return n;
    }
};

std::string read_file(const std::filesystem::path& p) {
    std::ifstream in(p);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void test_terminals(const char* repo_root) {
    Scratch state("nexus-prax-terminal"), home("nexus-prax-terminal-home"), game("nexus-prax-terminal-game");
    ::setenv("SHELL", "/bin/sh", 1);
    ::setenv("HOME", home.path.c_str(), 1);
    ::setenv("PS1", "$ ", 1);
    std::filesystem::copy(std::filesystem::path(repo_root) / "scripts", game.path / "scripts",
                          std::filesystem::copy_options::recursive);
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.path.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b844";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.window_painter = window_prax::make_prax_painter();
    config.terminal_screens = terminals::vterm_screens();

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
    std::uint64_t kept_tab = 0;
    {
        Desktop desktop(server, config);
        Rig w{server, desktop, {}};
        w.step();
        const auto ai = w.active();

        // /terminal, typed to an AI, is Command-T: a terminal's tab, selected, that fills the page. Typed ahead of its shell.
        w.step();
        w.run("/terminal");
        require(w.tabs().size() == 1 && w.active() == w.tabs()[0].tab_id, "/terminal opens a terminal and shows it");
        require(desktop.shell().draft_for_session(desktop.tab("alpha").session_id).text.empty(), "and leaves the AI's prompt");
        const auto first = w.tabs()[0].tab_id;
        w.step();
        w.run("echo ahead-$((6*7)); stty size");
        require(w.shows(first, "ahead-42"), "what was typed before the shell was there ran");
        // The shell has the view's size: 800 px less the gutter, under the strip.
        const auto v = w.screen(first);
        require(v->columns > 40 && v->columns < 100 && v->rows > 8 && v->rows < 30, "the terminal has the view's size");
        require(w.until([&] {
            const auto now = w.screen(first);
            w.run("stty size");
            for (const auto& l : now->lines) {
                if (*l == std::to_string(now->rows) + " " + std::to_string(now->columns)) return true;
            }
            return false;
        }), "and so has its program");

        // Its colours are the window's: a whole line of a colour of its own.
        w.run("clear; printf '\\033[48;2;200;30;160m%*s\\033[0m\\n' 30 ''; printf '\\033]2;my title\\007'; echo drawn-$((6*7))");
        require(w.shows(first, "drawn-42"), "drawn");
        require(w.until([&] { return w.near(200, 30, 160) > 2000; }), "the program's colours are on the window");
        require(w.until([&] { return w.tabs()[0].title == "my title"; }), "its title is its tab's");

        // A title no state could carry as it is: the window goes on.
        w.run("t=$(printf '%0600d' 0 | sed 's/0/\xC3\xA9/g'); printf '\\033]2;x%s\\007' \"$t\"; echo long-$((6*7))");
        require(w.shows(first, "long-42"), "a long title");
        const bool cut = w.until([&] { return w.tabs()[0].title.size() == 511; });
        if (!cut) std::cerr << "its tab has " << w.tabs()[0].title.size() << " bytes: " << w.tabs()[0].title << "\n";
        require(cut, "is cut between two characters");
        w.run("clear; printf '\\033]2;my title\\007'");
        require(w.until([&] { return w.tabs()[0].title == "my title"; }), "and the window still follows");

        // Several lines pasted at a prompt are asked about first, as v1's view does.
        w.type("echo one-$((6*7))\necho two-$((6*7))\n");
        for (int i = 0; i < 5; ++i) w.step();
        const auto lines_with = [&](const std::string& text) {
            std::size_t n = 0;
            for (const auto& line : w.screen(first)->lines) n += line->find(text) != std::string::npos;
            return n;
        };
        require(lines_with("one-") == 0 && desktop.window().window_terminals()->unanswered() == 0, "nothing ran by itself");
        w.key(13);
        require(w.shows(first, "one-42") && w.shows(first, "two-42"), "Enter pastes them");
        w.run("clear");

        // A second one; Command-W takes it, its neighbour is selected, and its shell is kept.
        w.key('t', kCommand);
        const auto second = w.active();
        require(second != first && w.tabs().size() == 2, "a second terminal");
        w.run("echo second-$((6*7))");
        require(w.shows(second, "second-42"), "it runs");
        w.key('t', kCommand);
        const auto third = w.active();
        require(w.until([&] { return w.screen(third) != nullptr; }), "a third");
        require(desktop.shell().select_tab(second, 0.0).is_ok(), "back to the second");
        const auto shell = w.screen(second)->id;
        w.step();
        w.run("sleep 0.2; echo meanwhile-$((6*7))");
        w.key('w', kCommand);
        require(w.tabs().size() == 2 && w.active() == first, "Command-W closes it and shows the one before it");
        w.key('T', kCommand | ci::mod::shift);      // at once: the server may never show the window it was gone
        require(w.until([&] { return w.tabs().size() == 3; }), "Command-Shift-T brings it back");
        require(w.tabs()[1].session_id == shell && w.active() == w.tabs()[1].tab_id, "in its place, selected");
        const auto back = w.active();
        require(w.shows(back, "second-42") && w.shows(back, "meanwhile-42"), "with its screen, and what it did since");

        // A shell that exits takes its tab.
        w.run("exit");
        require(w.until([&] { return w.tabs().size() == 2; }) && w.active() == first, "an ended shell's tab goes");

        // The scrollback, by the wheel; and a program that reads the mouse gets it instead.
        w.run("clear; printf '\\033[48;2;20;200;60m%*s\\033[0m\\n' 30 ''; i=0; while [ $i -lt 60 ]; do echo row-$i;"
              " i=$((i+1)); done; echo rows-$((6*7))");
        require(w.shows(first, "rows-42"), "sixty rows");
        w.step();
        require(w.near(20, 200, 60) == 0, "the first left the screen");
        ci::Input wheel;
        wheel.kind = ci::InputKind::scroll;
        wheel.x = 400;
        wheel.y = 300;
        wheel.dy = 4000;
        require(w.until([&] {
            desktop.window().route_input(wheel);
            return w.near(20, 200, 60) > 2000;
        }), "the wheel shows what left the screen");
        w.run("printf '\\033[?1000h\\033[?1006h'; stty -echo raw; dd bs=1 count=6 2>/dev/null | od -c | head -2; stty sane;"
              " printf '\\033[?1000l'; echo mouse-$((6*7))");
        require(w.until([&] { return w.screen(first)->modes == "1000,1006"; }), "a program asks for the mouse");
        ci::Input press;
        press.kind = ci::InputKind::pointer_down;
        press.x = 200;
        press.y = 200;
        desktop.window().route_input(press);
        press.kind = ci::InputKind::pointer_up;
        desktop.window().route_input(press);
        require(w.shows(first, "mouse-42") && w.shows(first, "033   [   <"), "and is told of a click");
        w.run("clear");

        // Edited while it runs: a colour and the text's size from the layer, a key and a word from the script.
        const auto layer = [&](const std::string& settings) {
            std::string error;
            require(engine::ui_layer_store::save(server.store(), "{\"version\":1,\"settings\":" + settings + "}", "[]", error),
                    error.c_str());
        };
        const auto before = w.screen(first)->columns;
        layer(R"({"ui_colors":{"background":"#103050"},"ui_palette":{"bg0":"#103050"},"ui_style":{"terminal_size":42}})");
        require(w.until([&] { return w.near(0x10, 0x30, 0x50) > kW * 200u; }), "the layer's colour is the terminal's");
        require(w.until([&] { return w.screen(first)->columns < before * 2 / 3; }), "and its size the text's");
        const auto script = game.path / "scripts/views/window_terminal.star";
        std::string source = read_file(script);
        const std::string word = "This terminal ended when nexus-server restarted.";
        require(source.find(word) != std::string::npos, "the script's own");
        const auto keys = game.path / "scripts/views/window_config.star";
        source = read_file(keys);
        const std::string open_key = R"("Command+T": "open_terminal",)";
        require(source.find(open_key) != std::string::npos, "the keys");
        source.replace(source.find(open_key), open_key.size(), open_key + R"( "Command+J": "open_terminal",)");
        write_fixture(keys, source);
        const auto count = w.tabs().size();
        require(w.until([&] {
            w.key('j', kCommand);
            return w.tabs().size() == count + 1;
        }), "a key added to the script opens a terminal, with no restart");
        require(w.until([&] { return w.screen(w.active()) != nullptr; }), "and its shell is there");
        kept_tab = w.screen(first)->id;

        // An AI's tab has its page back.
        require(desktop.shell().select_tab(ai, 0.0).is_ok(), "an AI's tab");
        w.step();
        const auto typed = desktop.window().window_terminals()->unanswered();
        w.type("to the AI");
        require(desktop.window().window_terminals()->unanswered() == typed, "what is typed there is not a terminal's");
    }
    // Another window: the same terminals, in tabs of their own, the selection where it was.
    {
        Desktop desktop(server, config);
        Rig w{server, desktop, {}};
        require(w.until([&] { return w.tabs().size() == 3; }), "a new window has every terminal");
        require(w.tabs()[0].session_id == kept_tab && w.active() != w.tabs()[0].tab_id, "and goes on where it is");
        require(desktop.shell().select_tab(w.tabs()[0].tab_id, 0.0).is_ok(), "one of them");
        w.step();
        w.run("printf '\\033[48;2;200;30;160m%*s\\033[0m\\n' 30 ''; echo other-$((6*7))");
        require(w.shows(w.tabs()[0].tab_id, "other-42"), "types into it");
        require(w.until([&] { return w.near(200, 30, 160) > 2000; }), "and sees it");
        // Locked, it shows none of it and types nothing.
        desktop.shell().client_lock() = window::ClientLock(60.0, true);
        desktop.shell().set_authenticator(window::make_platform_authenticator(
            window::PlatformAuthKind::LinuxPamPolkit, [](std::uint64_t attempt, window::LockAuthenticator::Callback cb) {
                cb(attempt, window::LockAnswer::Cancelled, "cancelled");
            }));
        w.step();
        require(w.near(200, 30, 160) == 0, "a locked window shows no terminal");
        w.run("echo locked");
        require(desktop.window().window_terminals()->unanswered() == 0, "and takes no key");
    }
}

// A launch after another: the shell of each terminal tab starts where the last one worked, in the tab's place, selected.
void test_next_launch(const char* repo_root) {
    Scratch state("nexus-prax-launch"), home("nexus-prax-launch-home"), kept("nexus-prax-launch-window");
    ::setenv("SHELL", "/bin/sh", 1);
    ::setenv("HOME", home.path.c_str(), 1);
    ::setenv("PS1", "$ ", 1);
    const auto sub = std::filesystem::canonical(home.path) / "a place";
    std::filesystem::create_directories(sub);
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b845";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.window_painter = window_prax::make_prax_painter();
    config.terminal_screens = terminals::vterm_screens();
    config.roster_selection_path = (kept.path / "roster-selection").string();
    std::uint64_t tab = 0;
    for (const bool first : {true, false}) {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("server: " + opening.what);
        Desktop desktop(server, config);
        Rig w{server, desktop, {}};
        w.step();
        if (first) {
            w.key('t', kCommand);
            require(w.tabs().size() == 1, "a terminal");
            tab = w.active();
            w.run("cd 'a place'; echo there-$((6*7))");
            require(w.shows(tab, "there-42"), "it goes to a directory");
            require(w.until([&] { return read_file(kept.path / "terminals.json").find("a place") != std::string::npos; }),
                    "which the window keeps");
            // The last thing done before the window ends counts too: a terminal closed is not one to open again.
            w.key('t', kCommand);
            require(w.until([&] { return w.tabs().size() == 2 && w.screen(w.active()) != nullptr; }), "another");
            for (int i = 0; i < 3; ++i) w.step();
            w.key('w', kCommand);
            require(w.tabs().size() == 1 && w.active() == tab, "closed at once");
        } else {
            require(w.until([&] { return w.tabs().size() == 1 && w.screen(w.tabs()[0].tab_id) != nullptr; }),
                    "the next launch has the terminal again");
            require(w.tabs()[0].tab_id == tab && w.active() == tab, "under its number, selected");
            w.run("pwd");
            require(w.shows(tab, "a place"), "and its shell is where the last one was");
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_terminals(argv[1]);
        test_next_launch(argv[1]);
        std::cout << "engine_desktop_prax_terminal_test: ok\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
