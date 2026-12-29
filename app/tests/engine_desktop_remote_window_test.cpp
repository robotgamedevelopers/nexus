// A window on another machine (roadmap row 4.9; app/engine/window_door.h, remote_link.h): the real server and window
// engines, the window's link on its own thread, a stand-in for ssh that runs the real `core link`, and UDP on loopback.
// The window opens before there is a server, finds it, shows and does what core's own window beside it does, is told when
// its server ends, finds the next one by itself, and sends once what was sent meanwhile. The clock is the system's, moved
// on by hand where a silence is played.
#include "desktop_test_harness.h"
#include "reply_image_id.h"

#include "app/common/one_line.h"
#include "app/engine/remote_link.h"
#include "app/engine/window_door.h"
#include "app/engine/window_secrets.h"
#include "app/engine/window_state.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <functional>
#include <memory>
#include <mutex>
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
            server->tick_terminals();
            door->pump();
        }
        if (beside) beside();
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
    std::function<void()> beside;       // what else a turn does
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
    engine::EngineConfig near_config;
    near_config.game_dir = w.config.game_dir;
    auto own = std::make_unique<engine::UnifiedWindowEngine>(near_config);
    require(own->open(&near.window_side()).ok(), "core's own window opens");
    w.beside = [&] {
        w.server->pump_sync();
        (void)own->tick_window_sync();
    };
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

    // Beside core's own window, each with its own channel for secrets.
    require(w.until([&] { return own->window_sync()->ready() && w.window->secrets()->linked() && own->secrets()->linked(); }),
            "both windows are there, and each can be asked for a secret");
    require(w.until([&] { return w.window->window_terminals()->served(); }), "and the server runs terminals for this one too");

    // A file it sends is answered here, whatever became of it, and so are three at once.
    std::vector<std::uint64_t> files(3);
    for (std::size_t i = 0; i < files.size(); ++i) {
        const store::Bytes bytes(300000, static_cast<std::uint8_t>(i));
        require(w.window->window_sync()->send_upload(std::to_string(w.session()), "notes" + std::to_string(i) + ".txt", bytes,
                                                     &files[i]).is_ok(),
                "a file is taken to be sent");
    }
    require(w.until([&] {
                (void)w.server->drain_async_completions();
                for (const auto id : files) {
                    const auto answer = w.window->window_sync()->upload_answer(id);
                    if (!answer) return false;
                    if (!answer->placed) throw std::runtime_error("a file was refused: " + answer->text);
                }
                return true;
            }),
            "each file is put in its AI's folder, and this window told where");

    // A reply can name an image by a path longer than any there is. Each window that shows it is told so, core's own too,
    // and nobody's link or server ends for it.
    const std::string endless = sync::reply_image_blob_id(w.session(), "/" + std::string(5000, 'p'));
    require(own->window_sync()->request_blob(endless).is_ok() && w.window->window_sync()->request_blob(endless).is_ok(), "asked for");
    require(w.until([&] {
                if (const auto st = w.server->server_sync()->tick(); !st.is_ok()) throw std::runtime_error("the server's own window's sync failed: " + st.message);
                return own->window_sync()->blob_refusal(endless) == "path-too-long" &&
                       w.window->window_sync()->blob_refusal(endless) == "path-too-long";
            }),
            "both are told the path is too long");
    require(w.door->windows() == 1 && w.connected(), "and both go on");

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
    (void)images.want(picture.string(), picture.string(), sync::reply_image_blob_id(w.session(), picture.string()), "", 1);
    require(w.until([&] {
                (void)w.server->drain_async_completions();
                return shown();
            }),
            "an image it asks for comes to it");

    // The server goes: told at once, not after a silence. The transcript stays, and what is sent waits.
    const auto first = w.link->connection_id();
    require(w.link->sessions_made() == 1, "one session so far");
    const auto terminals_of = w.window->window_terminals()->epoch();
    w.beside = {};
    own.reset();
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
    const auto terminals = [&] {
        const auto& t = *w.window->window_terminals();
        return ": epoch " + std::to_string(t.epoch()) + ", linked " + std::to_string(t.linked()) + ", served " +
               std::to_string(t.served()) + ", current " + std::to_string(t.current()) + ", taken " + std::to_string(t.taken());
    };
    const bool anew = w.until([&] { return w.window->window_terminals()->epoch() != terminals_of && w.window->window_terminals()->current(); });
    require(anew, ("its terminals are the next server's, with no key pressed: before " + std::to_string(terminals_of) + terminals()).c_str());
    enqueue_completion(w.host, "alpha", "Back again.", "Back again.");
    require(w.until([&] { return w.shows("Back again."); }), "and its reply shows");
    for (int i = 0; i < 50; ++i) w.step();
    require(w.sent.size() == 2, "nothing was sent twice");

    // A silence of the network: lost after kQuietMs, and linked again by itself.
    w.clock.skip(static_cast<std::int64_t>(sync::kQuietMs) + 1);
    const auto heard = w.window->window_terminals()->taken();
    require(!w.link->standing()->connected, "a server not heard for six seconds is lost");
    require(w.until([&] { return w.connected(); }), "and found again");
    require(w.until([&] { return w.window->window_terminals()->taken() > heard && w.window->window_terminals()->current(); }),
            "and its terminals with it, with no key pressed");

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

// A server of this test's own, one session at a time, so that it can do what a good one never does.
class OddServer final : public cl::CommandRunner {
public:
    cl::Status run(const std::vector<std::string>& argv, std::int64_t, cl::Clock&, int& code, std::string& output) override {
        code = 0;
        if (argv.size() > 1 && argv[1] == "-G") {
            output = std::string("hostname 127.0.0.1\nkexalgorithms ") + cl::kPqKexAlgorithms + "\nciphers " + cl::kPqSshCiphers + "\n";
            return {};
        }
        ++asked;
        std::lock_guard<std::mutex> lock(mutex);
        if (refuses) {
            code = 255;
            output = words;
            return {};
        }
        bridge.reset();
        session.reset();
        const std::vector<std::uint8_t> key(cl::kAes256KeyBytes, static_cast<std::uint8_t>(asked.load()));
        cl::Status st = cl::Aes256OcbCipher::create(key, cipher);
        udp.close();
        if (st.ok()) st = udp.open_bound("127.0.0.1", 0);
        if (!st.ok()) return st;
        epochs = std::make_unique<cl::MemoryEpochStore>();
        cl::SessionOptions options;
        options.role = cl::Role::server;
        options.pacing_ms = 1;
        options.epochs = epochs.get();
        session = std::make_unique<cl::Session>(options, cipher, udp, cl::system_clock());
        bridge = std::make_unique<engine::SspSyncBridge>(*session);
        output = cl::format_connect_line(udp.local_port(), key);
        return {};
    }
    std::mutex mutex;
    std::atomic<int> asked{0};
    bool refuses = false;
    std::string words = "some banner\nHost key verification failed.\n";
    int ended = 0;      // the session it has put out last
    cl::Aes256OcbCipher cipher;
    cl::UdpSocket udp;
    std::unique_ptr<cl::MemoryEpochStore> epochs;
    std::unique_ptr<cl::Session> session;
    std::unique_ptr<engine::SspSyncBridge> bridge;
};

std::unique_ptr<engine::RemoteLink> link_to(OddServer& server) {
    engine::RemoteLink::Options options;
    options.bootstrap.target = "studio";
    options.runner = &server;
    return std::make_unique<engine::RemoteLink>(std::move(options));
}

template <class Done>
bool within(int ms, Done&& done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!done()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

// ssh's own last words reach the window, and a server that puts the window out is not asked without end.
void odd_servers() {
    {
        OddServer server;
        server.refuses = true;
        const auto link = link_to(server);
        require(within(5000, [&] { return !link->standing()->problem.empty(); }), "ssh failed");
        const auto problem = link->standing()->problem;
        require(problem.find("Host key verification failed.") != std::string::npos &&
                    problem.find("check that `ssh studio` works") != std::string::npos,
                "the window says what ssh said, and what to do");
    }
    {
        // Heard, and ended at once, each time; and after the end one more datagram, which nobody will read.
        OddServer server;
        const auto link = link_to(server);
        std::uint64_t greeted = 0;
        const auto began = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - began < std::chrono::milliseconds(2500)) {
            {
                std::lock_guard<std::mutex> lock(server.mutex);
                if (server.session) {
                    (void)server.session->tick();
                    if (server.session->connected() && server.ended != server.asked) {
                        server.ended = server.asked;
                        cl::ChannelId id = 0;
                        (void)server.session->open_channel("sync.cmd", id);
                        (void)server.session->close_channel(id);
                        for (int i = 0; i < 20; ++i) {
                            (void)server.session->tick();
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        }
                        const std::uint8_t late[4] = {1, 2, 3, 4};
                        (void)server.udp.send(server.session->peer(), late, sizeof late);
                    }
                }
            }
            // As a window says hello on each new session.
            if (const auto now = link->connection_id(); now != greeted && link->send("sync.state", "hello", 5).is_ok()) greeted = now;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        require(server.asked >= 2, "it asks again");
        const auto counts = " (asked " + std::to_string(server.asked) + ", turns " + std::to_string(link->turns()) + ")";
        if (server.asked > 5) throw std::runtime_error("but later each time" + counts);
        if (link->turns() >= 2500) throw std::runtime_error("its thread rests between" + counts);
    }
    {
        // A server whose sync the window cannot read: said in the window, which stays, and not asked again.
        OddServer server;
        const auto link = link_to(server);
        store::MemFs fs;
        std::unique_ptr<store::Store> kept;
        require(store::Store::open(fs, "odd", store::OpenOptions{}, kept).is_ok(), "a store");
        engine::UnifiedWindowEngine window{engine::EngineConfig{}};
        require(window.open(link.get()).ok(), "the window opens");
        std::unique_ptr<sync::ServerSync> sync;
        require(within(8000, [&] {
                    std::lock_guard<std::mutex> lock(server.mutex);
                    if (server.session) {
                        (void)server.bridge->tick_link();
                        if (server.session->connected() && !sync) {
                            sync::ServerOptions options;
                            options.version.min_reader_major = 99;
                            sync = std::make_unique<sync::ServerSync>(*kept, *server.bridge, std::move(options));
                            (void)sync->start();
                        }
                        if (sync) (void)sync->tick();
                    }
                    (void)window.tick_window_sync();
                    return link->standing()->problem.find("update the window") != std::string::npos;
                }),
                "the window says which side to update");
        require(!link->standing()->connected, "and is not linked");
        const int asked = server.asked;
        for (int i = 0; i < 100; ++i) {
            (void)window.tick_window_sync();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        require(server.asked == asked, "it does not ask again");
        sync.reset();
    }
}

// A linked window that is no good one: only its own link ends.
void hostile(const char* repo_root) {
    World w(repo_root);
    w.start_server();
    const auto attach = [&](const std::string& name, cl::Aes256OcbCipher& cipher, cl::UdpSocket& udp, cl::MemoryEpochStore& epochs) {
        cl::ConnectInfo to;
        require(cl::parse_connect(ask(w, "LINK 127.0.0.1 " + name + "\n"), to).ok(), "a session");
        require(cl::Aes256OcbCipher::create(to.key, cipher).ok() && udp.open_client().ok(), "the window's end");
        cl::SessionOptions options;
        options.peer = {"127.0.0.1", to.port};
        options.pacing_ms = 1;
        options.epochs = &epochs;
        return std::make_unique<cl::Session>(options, cipher, udp, cl::system_clock());
    };
    cl::Aes256OcbCipher c1, c2, c3;
    cl::UdpSocket u1, u2, u3;
    cl::MemoryEpochStore e1, e2, e3;
    const auto good = attach("window-good", c1, u1, e1), odd = attach("window-odd", c2, u2, e2), twice = attach("window-twice", c3, u3, e3);
    cl::ChannelId id = 0;
    require(good->open_channel("sync.state", id).ok() && odd->open_channel("anything", id).ok(), "channels");
    require(twice->open_channel("sync.state", id).ok() && twice->open_channel("sync.state", id).ok(), "one name twice");
    require(w.door->windows() == 3, "three windows");
    require(within(5000, [&] {
                (void)good->tick();
                (void)odd->tick();
                (void)twice->tick();
                w.door->pump();
                return w.door->windows() == 1 && good->connected();
            }),
            "the two that open what they may not are let go of, and the good one stays");
    w.stop_server();
}

// Two links that say they are one window: the newer has it, and each command ran once. What others may read of a
// window's commands does not tell its id.
void one_window(const char* repo_root) {
    World w(repo_root);
    w.start_server();
    sync::MemoryChannelPair first, second, own;
    std::uint64_t a = 0, b = 0;
    require(w.server->attach_window(first.server_side(), a).ok() && w.server->attach_window(second.server_side(), b).ok(), "two links");
    sync::WindowOptions same;
    same.client_id = "window-secret-id";
    same.client_epoch = 0x1234567890abcdefull;
    sync::WindowSync one(first.window_side(), same), again(second.window_side(), same);
    const auto turn = [&](sync::WindowSync& window, std::uint64_t name) {
        for (int i = 0; i < 6; ++i) {
            (void)window.tick();
            if (auto* sync = w.server->window_sync(name)) (void)sync->tick();
            (void)w.server->tick_bus();
        }
    };
    const std::string ai = "alpha";
    const store::ByteSpan payload(reinterpret_cast<const std::uint8_t*>(ai.data()), ai.size());
    const auto made = [&] { return w.server->store().list("roster", "created:").size() + w.server->store().list("roster", "failed:").size(); };
    require(one.send_command("session.create", payload).is_ok(), "a command");
    turn(one, a);
    require(made() == 1, "it ran");
    require(again.send_command("session.create", payload).is_ok(), "the same one, said again on the new link");
    turn(again, b);
    require(made() == 1, "it did not run twice");
    require(w.server->window_sync(a) == nullptr && w.server->window_sync(b) != nullptr, "and the old link has ended");
    sync::WindowSync unnamed(first.window_side()), unnamed_too(first.window_side());
    require(unnamed.client_id() != unnamed_too.client_id() && unnamed.client_id().size() >= 32 + 7, "an id is 128 random bits");
    for (const auto& row : w.server->store().list("roster")) {
        require(row.key.find("secret") == std::string::npos && row.key.find("1234567890abcdef") == std::string::npos,
                "no row every window reads tells a window's id");
    }
    sync::ServerOptions options;
    require(w.server->start_sync_channel(own.server_side(), std::move(options)).ok(), "core's own window");
    sync::WindowOptions mine;
    mine.client_id = "own";
    mine.client_epoch = 5;
    sync::WindowSync home(own.window_side(), mine);
    turn(home, 0);
    sync::MemoryChannelPair third;
    std::uint64_t c = 0;
    require(w.server->attach_window(third.server_side(), c).ok(), "a third link");
    sync::WindowSync claims_home(third.window_side(), mine);
    turn(claims_home, c);
    require(home.ready() && !claims_home.ready(), "core's own window is put out by nobody");
    w.stop_server();
}

// Words from ssh or a server cannot take the drawn window away, whatever bytes they are.
void bad_words(const char* repo_root) {
    using common::one_line;
    const std::string mark = "\xEF\xBF\xBD";
    require(one_line("a\nb\t c\r\n") == "a b c", "one line");
    require(one_line("caf\xE9!") == "caf" + mark + "!", "a Latin-1 byte");
    require(one_line("caf\xC3\xA9", 4) == "caf" && one_line("caf\xC3\xA9", 5) == "caf\xC3\xA9", "no character is cut");
    require(one_line("x\xC3") == "x" + mark && one_line("\xED\xA0\x80") == mark + mark + mark && one_line("\xC0\xAF") == mark + mark,
            "half a character, a surrogate, an overlong form");

    OddServer server;
    server.refuses = true;
    server.words = "connexion refus\xE9" "e " + std::string(299, 'x') + "\xC3\xA9\n";
    const auto link = link_to(server);
    require(within(5000, [&] { return !link->standing()->problem.empty(); }), "ssh failed");
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game{capabilities};
    require(game.load_game_tree(repo_root).ok, "the game");
    window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
    engine::WindowStateInput state{shell};
    state.elsewhere = engine::WindowLinkElsewhere{"studio", false, link->standing()->problem};
    const auto made = game.call("scripts/views/window_link.star", "view", "[" + engine::window_state_json(state) + ",{}]");
    if (!made.ok) throw std::runtime_error("the page cannot be drawn: " + made.error);
    require(made.result_json.find("connexion refus") != std::string::npos, "and it says why");
}

// The person names another server, and the window is replaced by an update before it is started again.
void another_server(const char* repo_root) {
    Scratch state("nexus-remote-choice");
    fs::create_directories(state.path / "client");
    const auto named = [&](const std::string& line) {
        write_fixture(state.path / "client" / "config", line);
        engine::EngineConfig config;
        config.game_dir = repo_root;
        config.composer_checkpoint_path = (state.path / "here-composers.bin").string();
        config.roster_selection_path = (state.path / "here-selection.bin").string();
        require(engine::use_configured_server(state.path.string(), config).ok(), "the server is chosen");
        return config;
    };
    struct Window {
        Window(const engine::EngineConfig& config, bool handed) : engine(config) {
            require(engine.open(&pair.window_side(), handed).ok(), "a window opens");
        }
        sync::MemoryChannelPair pair;
        engine::UnifiedWindowEngine engine;
        std::string draft() { return engine.shell().draft_for_session(3).text; }
    };
    const std::string old_words = "for studio alone", own_words = "for the other one";

    // A window that has no link yet hands over what it shows, as one that has.
    {
        engine::EngineConfig bare;
        bare.game_dir = repo_root;
        engine::UnifiedWindowEngine before(bare), after(bare);
        std::vector<std::uint8_t> given;
        require(before.open(nullptr).ok() && after.open(nullptr).ok(), "two windows with no link");
        before.shell().draft_for_session(3).text = own_words;
        require(before.save_handover(given).ok() && after.restore_handover(given).ok(), "one follows the other");
        require(after.shell().draft_for_session(3).text == own_words, "with its words");
    }

    // A window whose server is this machine's opens a provider's own local page (window_secret_card.cpp), and one of a server
    // elsewhere does not.
    for (const auto& [line, here] : {std::pair{"", true}, {"server localhost\n", true}, {"server two words\n", true}, {"server studio\n", false}}) {
        require(named(line).local_roster_window == here, here ? "a window of this machine's server" : "a window of a server elsewhere");
    }

    // What the other server's window left behind.
    {
        Window other(named("server other\n"), false);
        other.engine.shell().draft_for_session(3).text = own_words;
        std::vector<std::uint8_t> ignored;
        require(other.engine.save_handover(ignored).ok(), "it writes its folder");
    }
    Window studio(named("server studio\n"), false);
    studio.engine.shell().draft_for_session(3).text = old_words;
    require(studio.engine.submit_session_prompt("3", "an unanswered prompt").is_ok(), "a prompt on its way");
    std::vector<std::uint8_t> handover;
    require(studio.engine.save_handover(handover).ok(), "the old window hands over");

    Window same(named("server studio\n"), true);
    require(same.engine.restore_handover(handover).ok() && same.draft() == old_words, "to the same server: all of it");
    require(same.engine.window_sync()->pending_command_count() == 1, "the prompt too");
    Window other(named("server other\n"), true);
    require(other.engine.restore_handover(handover).ok(), "to another server: a window all the same");
    require(other.draft() == own_words, "with that server's words");
    require(other.engine.window_sync()->pending_command_count() == 0, "and no prompt meant for the first");
    Window here(named("# none\n"), true);
    require(here.engine.restore_handover(handover).ok() && here.draft().empty() &&
                here.engine.window_sync()->pending_command_count() == 0,
            "nor to this machine's own");

    // And the other way: from this machine's own server to one elsewhere.
    Window home(named("# none\n"), false);
    home.engine.shell().draft_for_session(3).text = "for home";
    require(home.engine.submit_session_prompt("3", "asked at home").is_ok(), "a prompt at home");
    require(home.engine.save_handover(handover).ok(), "it hands over");
    Window away(named("server third\n"), true);
    require(away.engine.restore_handover(handover).ok() && away.draft().empty() &&
                away.engine.window_sync()->pending_command_count() == 0,
            "a payload that names no host is this machine's own");
}

void choice() {
    require(engine::server_folder("studio") != engine::server_folder("Studio") &&
                engine::server_folder("a/../b").find('/') == std::string::npos,
            "each server's things have a folder of their own");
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
        bad_words(argv[1]);
        another_server(argv[1]);
        odd_servers();
        door(argv[1]);
        hostile(argv[1]);
        one_window(argv[1]);
        link_life(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_desktop_remote_window_test: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_remote_window_test: passed\n";
    return 0;
}
