// A window on another machine (roadmap row 4.9; app/engine/window_door.h, remote_link.h): the real server and window
// engines, the window's link on its own thread, a stand-in for ssh that runs the real `core link`, and UDP on loopback.
// The window opens before there is a server, finds it, shows and does what core's own window beside it does, is told when
// its server ends, finds the next one by itself, and sends once what was sent meanwhile. The clock is the system's, moved
// on by hand where a silence is played.
#include "desktop_test_harness.h"
#include "reply_image_id.h"

#include "app/engine/remote_link.h"
#include "app/engine/window_door.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;
namespace cl = nexus::core::link;
namespace fs = std::filesystem;

class SkippingClock final : public cl::Clock {
public:
    std::int64_t now_ms() override { return cl::system_clock().now_ms() + skipped_.load(); }
    void skip(std::int64_t ms) { skipped_ += ms; }

private:
    std::atomic<std::int64_t> skipped_{0};
};

// ssh, as far as core/link/bootstrap.cpp asks it: `-G` says the host and its algorithms, and the other call runs its last
// word in a shell. Each call that reaches the far side leaves a line in `calls`.
fs::path make_ssh(const fs::path& dir) {
    const auto path = dir / "ssh";
    write_fixture(path, std::string("#!/bin/sh\nif [ \"$1\" = -G ]; then\n  echo 'hostname 127.0.0.1'\n  echo 'kexalgorithms ") +
                            cl::kPqKexAlgorithms + "'\n  echo 'ciphers " + cl::kPqSshCiphers +
                            "'\n  exit 0\nfi\necho call >> '" + (dir / "calls").string() +
                            "'\nfor last; do :; done\nexec sh -c \"$last\"\n");
    fs::permissions(path, fs::perms::owner_all);
    return path;
}

struct World {
    explicit World(const char* repo_root) : state("nexus-remote-window"), away("nexus-remote-away") {
        write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
        fs::create_directories(state.path / "core");
        config.state_dir = state.path.string();
        config.game_dir = repo_root;
        config.repo_root = repo_root;
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2d7c1";
        config.clock_override = &bus_clock;
        config.driver_process_host_override = &host;
        config.local_roster_window = true;
        window_config.game_dir = repo_root;
        window_config.repo_root = repo_root;
        window_config.composer_checkpoint_path = (away.path / "composers.bin").string();
        window_config.roster_selection_path = (away.path / "selection.bin").string();
        ssh = make_ssh(away.path);
    }

    void start_server() {
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        if (const auto st = server->open(); !st.ok()) throw std::runtime_error("server open: " + st.what);
        door = std::make_unique<engine::WindowDoor>(*server, clock);
        if (const auto st = door->open(config.state_dir); !st.ok()) throw std::runtime_error("door: " + st.what);
    }
    void stop_server() {
        door->close();
        door.reset();
        server.reset();
    }

    void open_window() {
        engine::RemoteLink::Options options;
        options.bootstrap.target = "studio";
        options.bootstrap.ssh_program = ssh.string();
        options.bootstrap.remote_command = std::string("'") + NEXUS_CORE_BIN + "' link '" + (state.path / "core").string() + "'";
        options.clock = &clock;
        link = std::make_unique<engine::RemoteLink>(std::move(options));
        window = std::make_unique<engine::UnifiedWindowEngine>(window_config);
        if (const auto st = window->open(link.get()); !st.ok()) throw std::runtime_error("window open: " + st.what);
    }

    void step() {
        if (server) {
            (void)server->tick_bus();
            door->pump();
        }
        if (window) {
            std::vector<std::uint8_t> rgba;
            require(window->render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", ++frame, 320,
                                                180, rgba, 1.0f, nullptr, true)
                        .ok(),
                    "a frame is drawn, whatever the link");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    template <class Done>
    bool until(Done&& done, int most_ms = 15000) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(most_ms);
        while (!done()) {
            if (std::chrono::steady_clock::now() > end) return false;
            step();
        }
        return true;
    }

    bool connected() const { return link->standing()->connected && window->window_sync()->ready(); }
    std::uint64_t session() const {
        for (const auto& tab : window->shell().tab_strip().tabs()) {
            if (tab.group == window::TabGroup::Ai && tab.title == "alpha") return tab.session_id;
        }
        return 0;
    }
    std::size_t calls() const {
        std::ifstream in(away.path / "calls");
        std::string line;
        std::size_t n = 0;
        while (std::getline(in, line)) ++n;
        return n;
    }
    void type_and_send(const std::string& prompt) {
        for (const auto& tab : window->shell().tab_strip().tabs()) {
            if (tab.session_id == session()) require(window->shell().select_tab(tab.tab_id, 0).is_ok(), "select the AI");
        }
        step();
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = prompt;
        window->route_input(text);
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        send_with_enter(*window, enter);
    }
    bool shows(const std::string& words) const {
        const auto* t = window->shell().find_transcript_for_session(session());
        if (t == nullptr) return false;
        for (const auto& entry : t->rendered_entries()) {
            if (entry.text.find(words) != std::string::npos) return true;
        }
        return false;
    }

    Scratch state, away;
    SkippingClock clock;
    bus::ManualClock bus_clock;
    std::vector<std::string> sent;      // each prompt the driver was given
    PerSessionMockHost host{[this](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") != std::string_view::npos) sent.emplace_back(line);
        return {};
    }};
    engine::EngineConfig config, window_config;
    fs::path ssh;
    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::unique_ptr<engine::WindowDoor> door;
    std::unique_ptr<engine::RemoteLink> link;
    std::unique_ptr<engine::UnifiedWindowEngine> window;
    std::uint64_t frame = 0;
};

void link_life(const char* repo_root) {
    World w(repo_root);

    // No server: the window is there, says why, and goes on asking.
    w.open_window();
    require(w.until([&] { return !w.link->standing()->problem.empty(); }), "an attempt failed, with why");
    require(!w.link->standing()->connected && w.session() == 0, "nothing is linked");
    require(w.until([&] { return w.calls() >= 2; }), "it asks again by itself");

    // A server starts, with a window of its own.
    w.start_server();
    sync::MemoryChannelPair near;
    sync::ServerOptions options;
    options.expose_kind = engine::local_window_record_kind;
    require(w.server->start_sync_channel(near.server_side(), std::move(options)).ok(), "core's own window");
    require(w.until([&] { return w.connected() && w.session() != 0; }), "the window finds the server and shows its AI");
    require(w.link->standing()->problem.empty() && w.door->windows() == 1, "one window, and no problem left");
    const auto identity = w.window->window_sync()->get(engine::kServerIdentityKind, engine::kServerIdentityKey);
    require(identity && std::string(identity->value.begin(), identity->value.end()) == w.config.server_guid,
            "it knows which server it is on");

    // What it sends the AI is given once, and the reply comes back.
    w.type_and_send("hello from away");
    require(w.until([&] { return w.sent.size() == 1; }), "the AI has the prompt");
    enqueue_completion(w.host, "alpha", "Glad you called.", "Glad you called.");
    require(w.until([&] { return w.shows("Glad you called."); }), "the reply shows");

    // An image of its AI's folder, asked for by this window and not by core's own: it is given here.
    const auto picture = w.state.path / "work" / "alpha" / "plot.png";
    fs::create_directories(picture.parent_path());
    const std::string bytes("\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\0\x01\0\0\0\x01\x08\x02\0\0\0\x90wS\xde\0\0\0\x0c"
                            "IDAT\x08\xd7\x63\xf8\xcf\xc0\0\0\x03\x01\x01\0\x18\xdd\x8d\xb0\0\0\0\0IEND\xae\x42\x60\x82", 69);
    write_fixture(picture, bytes);
    auto& images = w.window->shell().image_cache();
    const auto shown = [&] {
        const auto* slot = images.find(picture.string());
        return slot != nullptr && slot->state == window::ReplyImageState::Shown;
    };
    (void)images.want(picture.string(), picture.string(), sync::reply_image_blob_id(std::to_string(w.session()), picture.string()), "", 1);
    require(w.until([&] {
                (void)w.server->drain_async_completions();
                return shown();
            }),
            "an image it asks for comes to it");

    // The server goes: told at once, not after a silence. The transcript stays, and what is sent waits.
    const auto first = w.link->connection_id();
    require(w.link->sessions_made() == 1, "one session so far");
    w.server->stop_sync_channel();
    w.stop_server();
    const auto gone = std::chrono::steady_clock::now();
    require(w.until([&] { return !w.link->standing()->connected; }, 4000), "it hears that its server ended");
    require(std::chrono::steady_clock::now() - gone < std::chrono::seconds(4), "sooner than a silence would say");
    require(w.shows("Glad you called."), "what it showed stays");
    w.type_and_send("typed while away");
    for (int i = 0; i < 20; ++i) w.step();
    require(w.sent.size() == 1, "nobody has it yet");

    // The next server, on the same state: found with nothing asked of the person, and given the prompt once.
    w.start_server();
    require(w.until([&] { return w.connected() && w.sent.size() == 2; }), "the next server has the prompt");
    require(w.sent[1].find("typed while away") != std::string::npos, "the one typed meanwhile");
    require(w.link->sessions_made() == 2 && w.link->connection_id() == first + 1, "over one new session");
    enqueue_completion(w.host, "alpha", "Back again.", "Back again.");
    require(w.until([&] { return w.shows("Back again."); }), "and its reply shows");
    for (int i = 0; i < 50; ++i) w.step();
    require(w.sent.size() == 2, "nothing was sent twice");

    // A silence of the network: lost after kQuietMs, and linked again by itself.
    w.clock.skip(static_cast<std::int64_t>(sync::kQuietMs) + 1);
    require(!w.link->standing()->connected, "a server not heard for six seconds is lost");
    require(w.until([&] { return w.connected(); }), "and found again");

    // The window ends: its server lets it go at once.
    w.window.reset();
    std::thread leaving([&] { w.link.reset(); });
    const bool let_go = w.until([&] { return w.door->windows() == 0; });
    leaving.join();
    require(let_go, "a window that ends is let go of");
    w.stop_server();
}

std::string ask(World& w, const std::string& line) {
    namespace cp = nexus::core::platform;
    cp::Handle to;
    require(cp::connect_local(engine::window_door_path(w.config.state_dir), to).ok(), "the door takes a caller");
    require(cp::write_all(to, line.data(), line.size()).ok(), "a line to the door");
    std::string said;
    for (int i = 0; i < 500 && said.find('\n') == std::string::npos; ++i) {
        w.door->pump();
        char buffer[256];
        std::size_t got = 0;
        const auto st = cp::read_some_timeout(to, buffer, sizeof buffer, 10, got);
        if (st.ok() && got == 0) break;
        if (st.ok()) said.append(buffer, got);
    }
    return said;
}

void door(const char* repo_root) {
    World w(repo_root);
    w.start_server();
    for (const char* bad : {"LINK 0.0.0.0 window-1\n", "LINK :: window-1\n", "LINK studio window-1\n", "LINK 127.0.0.1 ../x\n",
                            "LINK 127.0.0.1 \n", "LINK 127.0.0.1\n", "PLEASE 127.0.0.1 window-1\n"}) {
        const auto said = ask(w, bad);
        require(said.rfind("ERROR ", 0) == 0 && said.find("CONNECT") == std::string::npos, "refused, with why");
    }
    require(ask(w, std::string(1000, 'x')).empty(), "a line without an end is let go of");
    require(w.door->windows() == 0, "nobody was given a session");

    const auto one = ask(w, "LINK 127.0.0.1 window-1\n");
    const auto two = ask(w, "LINK 127.0.0.1 window-2\n");
    cl::ConnectInfo a, b;
    require(cl::parse_connect(one, a).ok() && cl::parse_connect(two, b).ok(), "each window is given its line");
    require(a.key != b.key && a.port != b.port, "with a key and a port of its own");
    require(w.door->windows() == 2, "two windows");
    require(ask(w, "LINK 127.0.0.1 window-1\n") != one && w.door->windows() == 2, "one that asks again has one session");

    // Neither ever spoke.
    w.clock.skip(engine::kWindowSilentMs + 1);
    w.door->pump();
    require(w.door->windows() == 0, "a window silent for thirty seconds is gone");
    w.stop_server();
}

void choice() {
    using engine::read_server_choice;
    require(read_server_choice("").host.empty(), "no file: this machine");
    require(read_server_choice("server localhost\n").host.empty(), "localhost is this machine");
    const auto c = read_server_choice("# mine\n  server   studio \nserver other\nserver-command run this there\nnova-config /x\n");
    require(c.host == "studio" && c.command == "run this there" && c.problem.empty(), "v1's file as v1 reads it");
    require(read_server_choice("server -oProxyCommand=x\n").host.empty() &&
                !read_server_choice("server -oProxyCommand=x\n").problem.empty(),
            "a host ssh would read as an option is refused");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_desktop_remote_window_test <repo-root>\n";
        return 2;
    }
    try {
        choice();
        door(argv[1]);
        link_life(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_remote_window_test: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_remote_window_test: passed\n";
    return 0;
}
