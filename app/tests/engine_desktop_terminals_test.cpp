// The server's terminals through the real engines (row 4.19): a window asks UnifiedServerEngine for a shell over its
// own link, types, resizes and closes; the shell outlives the window's link and not the server; nothing typed or shown
// reaches a file of the server's state; and a link that is not the owner's gets no shell. Real shells on real
// pseudoterminals, each wait bounded. (The emulator is the test's own: Prax's has app_terminals_vterm_test.)
#include "desktop_test_harness.h"

#include <poll.h>
#include <signal.h>
#include <stdlib.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace core = nexus::core;
using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::require;
using nexus::app::test::write_fixture;
using nexus::app::test::write_roster_fixtures;

// Everything a program wrote, on one row.
class OneRow final : public terminals::TerminalScreen {
public:
    void write(const char* data, std::size_t size) override {
        for (std::size_t i = 0; i < size; ++i) {
            text_ += static_cast<unsigned char>(data[i]) < 0x20 ? ' ' : data[i];
        }
        ++revision_;
    }
    void resize(std::uint32_t, std::uint32_t) override { ++revision_; }
    void take_answer(std::string&) override {}
    std::uint64_t revision() const override { return revision_; }
    Extent extent() const override { return {80, 24}; }
    Cursor cursor() const override { return {}; }
    std::string title() const override { return {}; }
    std::uint64_t row_revision(std::uint32_t row) const override { return row == 0 ? revision_ : 1; }
    std::string row(std::uint32_t row) const override { return row == 0 ? text_ : std::string(); }

private:
    std::string text_;
    std::uint64_t revision_ = 1;
};

bool wait(engine::UnifiedServerEngine& server, Desktop& desktop, const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        pollfd p{server.terminals_ready_fd(), POLLIN, 0};
        (void)::poll(&p, p.fd >= 0 ? 1 : 0, 10);
        server.tick_terminals();
        require(desktop.window().tick_window_sync().is_ok(), "the window's end ticks");
        server.tick_terminals();
        require(desktop.window().tick_window_sync().is_ok(), "the window's end ticks");
    }
    return true;
}

terminals::TerminalRef opened_by(Desktop& desktop, const std::string& opener) {
    for (const auto& v : desktop.window().window_terminals()->terminals()) {
        if (v->opener == opener) return v;
    }
    return nullptr;
}

bool shows(engine::UnifiedServerEngine& server, Desktop& desktop, const std::string& opener, const std::string& text) {
    return wait(server, desktop, [&] {
        const auto v = opened_by(desktop, opener);
        return v && v->lines[0]->find(text) != std::string::npos;
    });
}

bool any_file_holds(const std::filesystem::path& root, const std::string& text) {
    for (const auto& e : std::filesystem::recursive_directory_iterator(root)) {
        if (!e.is_regular_file()) continue;
        std::ifstream in(e.path(), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (bytes.find(text) != std::string::npos) return true;
    }
    return false;
}

// In v1.0.80 the desktop owns its shell (src/main.cpp:24-26,227), so updating the server leaves
// a foreground program alone. Quitting the desktop is a separate case and starts a fresh shell.
// Probe the running program after a window handover, then after the server asks to hand over.
// Its answers include its own PID. Neither PTY echo nor a restored picture can supply them.
void test_upgrade_with_program(const engine::EngineConfig& config, const std::filesystem::path& home) {
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "open before the terminal upgrade");
    std::vector<std::uint8_t> window_state, server_state;
    terminals::TerminalId id = 0;
    int pid = 0;
    {
        Desktop desktop(server, config);
        auto& link = *desktop.window().window_terminals();
        link.create("tab-3", home.string(), 100, 30);
        require(wait(server, desktop, [&] { return opened_by(desktop, "tab-3") != nullptr; }), "upgrade terminal opens");
        id = opened_by(desktop, "tab-3")->id;
        link.input(id, "/bin/sh -c 'echo $$ > job.pid; echo armed-$((6*7)); "
                       "while read word; do echo answered-$word-$$-ok; done'\r");
        require(shows(server, desktop, "tab-3", "armed-42"), "foreground job is waiting for input");
        std::ifstream(home / "job.pid") >> pid;
        require(pid > 0, "record the waiting program's PID");
        require(desktop.window().save_handover(window_state).ok(), "hand over the window with a program waiting");
    }
    const auto probe = [&](engine::UnifiedServerEngine& owner, Desktop& desktop, const std::string& word) {
        auto& link = *desktop.window().window_terminals();
        require(wait(owner, desktop, [&] { return link.current(); }), "terminal list after handover");
        const auto terminal = opened_by(desktop, "tab-3");
        require(terminal && terminal->id == id, "update lost the terminal with a running foreground job");
        link.input(id, word + "\r");
        require(shows(owner, desktop, "tab-3", "answered-" + word + "-" + std::to_string(pid) + "-ok"),
                "the original foreground job still answers new input");
    };
    {
        Desktop desktop(server, config, &window_state);
        probe(server, desktop, "window");
        const auto drain = server.drain_for_upgrade(server_state);
        if (!drain.ok()) {
            require(drain.code == core::platform::Code::busy && drain.what.find("terminal") != std::string::npos,
                    "only a live terminal should defer this otherwise idle update");
            probe(server, desktop, "deferred");
            return;
        }
    }
    // The server's nexus.runtime.drain handler closes the old engine before passing on the payload.
    server.close();
    engine::UnifiedServerEngine next(config);
    require(next.open(true).ok() && next.restore_handover(server_state).ok(), "open the replacement server");
    Desktop desktop(next, config);
    probe(next, desktop, "updated");
}

void test_terminals(const char* repo_root) {
    Scratch state("nexus-terminals"), home("nexus-terminals-home");
    ::setenv("SHELL", "/bin/sh", 1);
    ::setenv("HOME", home.path.c_str(), 1);
    ::setenv("PS1", "$ ", 1);
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) -> std::vector<std::string> { return {}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8f4";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    // The window's checkpoint, where sync keeps commands it has not been answered: a key must not be there either.
    config.composer_checkpoint_path = (state.path / "composers.bin").string();
    config.terminal_screens = [](std::uint32_t, std::uint32_t, std::string&) { return std::make_unique<OneRow>(); };

    terminals::TerminalId id = 0;
    {
        engine::UnifiedServerEngine server(config);
        if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
        {
            Desktop desktop(server, config);
            auto& link = *desktop.window().window_terminals();
            require(link.served() && link.terminals().empty(), "the owner's window is served, with no terminal yet");
            require(server.terminals_ready_fd() == -1, "no terminal, no thread");
            link.create("tab-1", home.path.string(), 100, 30);
            link.create("tab-2", "", 80, 24);
            require(wait(server, desktop, [&] { return opened_by(desktop, "tab-1") && opened_by(desktop, "tab-2"); }),
                    "both terminals appear");
            id = opened_by(desktop, "tab-1")->id;
            link.input(id, "echo typed-marker-$((6*7)); echo $$ > pid\r");
            require(shows(server, desktop, "tab-1", "typed-marker-42"), "what was typed ran, and is shown");
            link.resize(id, 91, 17);
            link.input(id, "stty size; echo sized-$((6*7))\r");
            require(shows(server, desktop, "tab-1", "17 91"), "the shell has the new size");
            require(shows(server, desktop, "tab-1", "sized-42"), "and goes on");
            desktop.pump();
            require(desktop.window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
            require(!any_file_holds(state.path, "typed-marker"), "nothing typed or shown is in a file of the server's");
        }
        // The window is gone; the shells are not. The next one finds them as they were.
        {
            Desktop desktop(server, config);
            auto& link = *desktop.window().window_terminals();
            require(shows(server, desktop, "tab-1", "typed-marker-42"), "a new window is shown the terminal whole");
            require(opened_by(desktop, "tab-1")->id == id, "the same terminal");
            link.input(id, "echo again-$((6*7))\r");
            require(shows(server, desktop, "tab-1", "again-42"), "and types into it");
            const auto second = opened_by(desktop, "tab-2")->id;
            link.close(second);
            require(wait(server, desktop, [&] { return !opened_by(desktop, "tab-2"); }), "a closed terminal goes");
            link.input(second, "x");
            require(wait(server, desktop, [&] { return link.unanswered() == 0; }), "input to a closed one is answered");
            require(link.terminals().size() == 1, "and changes nothing");
        }
    }
    int pid = 0;
    std::ifstream(home.path / "pid") >> pid;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (pid > 0 && ::kill(pid, 0) == 0 && std::chrono::steady_clock::now() < end) (void)::poll(nullptr, 0, 10);
    require(pid > 0 && ::kill(pid, 0) != 0, "the server's end ended its shells");
    // The server's next run: another epoch, no terminal, and the old one's fate is told.
    {
        engine::UnifiedServerEngine server(config);
        if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
        Desktop desktop(server, config);
        auto& link = *desktop.window().window_terminals();
        require(wait(server, desktop, [&] { return link.current(); }), "the new run's state");
        require(link.terminals().empty() && link.epoch() != terminals::epoch_of(id), "a new run holds none");
        require(terminals::terminal_fate(id, terminals::epoch_of(id), link.epoch(), link.terminals()) ==
                    terminals::TerminalFate::Restarted, "the lost terminal is told as lost");
    }
    // A link that is not the owner's.
    {
        auto other = config;
        other.local_roster_window = false;
        engine::UnifiedServerEngine server(other);
        if (const auto o = server.open(); !o.ok()) throw std::runtime_error("open: " + o.what);
        Desktop desktop(server, other);
        auto& link = *desktop.window().window_terminals();
        require(!link.served(), "a link that is not the owner's is not served");
        link.create("tab-9", "", 80, 24);
        require(wait(server, desktop, [&] { return link.unanswered() == 0; }) && link.terminals().empty(),
                "and gets no shell");
        require(server.terminals_ready_fd() == -1, "no shell started");
    }
    test_upgrade_with_program(config, home.path);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_terminals(argv[1]);
        std::cout << "engine_desktop_terminals_test: ok\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
