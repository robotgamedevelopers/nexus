// Core between an application's two sides (core/supervisor/peer.cpp), with real processes: this program is also the
// application, started by the peer as `app server|window <root> <what>`.
//   flood    the window sends more than core will ever hold, faster than the server reads: the server goes on, its
//            heartbeats are answered, and it has all of it
//   holds    the window holds files that a swap would lose: a swap asks neither side for a drain until it says it is over
//   unread   the server sends more than core will ever hold to a window that reads nothing: core's loop goes on, and it
//            is the window that is given up
//   saves, nothing, silent    the window ends, and core stops the pair while the server is well: one that says it saves a
//            login ends by itself, with it saved; one that says it saves nothing, or says nothing, is killed
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "boot/login_save_notice.h"
#include "boot/ordered_stop.h"
#include "check.h"
#include "supervisor/peer.h"

using namespace nexus::core;
using Clock = std::chrono::steady_clock;

namespace {

constexpr std::size_t kPiece = 64u * 1024u;
constexpr int kPieces = 1536;   // 96 MiB: peer.cpp's kMostUnsent is 64

std::int64_t ms_since(Clock::time_point from) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count();
}

// The two sides of `holds`. Before its ready the window says that it holds; and that it does no longer once <root>/sent
// is there. Each answers a drain with its own name, and the server writes down that it was asked.
int holder(const std::string& name, const std::string& root) {
    const bool server = name == "server";
    platform::Handle conn(platform::standard_handle(0));
    std::printf("IFACE\n");
    std::fflush(stdout);
    interface::Session session(interface::Role::application);
    interface::Hello hello;
    hello.side = server ? interface::Side::server : interface::Side::window;
    hello.major = interface::kInterfaceMajor;
    hello.minor = interface::kInterfaceMinor;
    hello.schema_build = interface::schema_build();
    hello.current_state_epoch = 1;
    if (!session.client_handshake(conn, hello).ok()) return 1;
    const auto say = [&](std::uint8_t holds) {
        interface::Message m;
        m.kind = interface::MessageKind::channel;
        m.channel = {interface::ChannelOp::data, 3, interface::kWindowHoldsChannel, {}, {holds}};
        return session.send(conn, m).ok();
    };
    if (!server && !say(1)) return 1;
    interface::Message ready;
    ready.kind = interface::MessageKind::ready;
    ready.ready = {hello.side, "ready"};
    if (!session.send(conn, ready).ok()) return 1;
    bool holds = !server;
    std::uint64_t round = 0;
    for (;;) {
        if (holds && std::filesystem::exists(root + "/sent")) {
            holds = false;
            if (!say(0)) return 1;
        }
        interface::Message m;
        bool there = false;
        if (!session.poll_recv(conn, m, there).ok()) return 0;
        if (!there) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        interface::Message out;
        if (m.kind == interface::MessageKind::heartbeat) {
            out.kind = interface::MessageKind::heartbeat;
            out.heartbeat = {hello.side, ++round};
        } else if (m.kind == interface::MessageKind::channel && m.channel.name == "nexus.runtime.drain") {
            if (server) std::ofstream(root + "/asked") << "yes";
            out.kind = interface::MessageKind::handover;
            out.handover = {hello.side, 1, {name.begin(), name.end()}};
        } else {
            continue;
        }
        if (!session.send(conn, out).ok()) return 0;
    }
}

int application(const std::string& name, const std::string& root, const std::string& what) {
    const bool server = name == "server";
    if (what == "no-window" && !server) {      // it ends before it speaks, once its server is at work
        while (!std::filesystem::exists(root + "/works")) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return 1;
    }
    if (what == "hung-window" && !server) std::this_thread::sleep_for(std::chrono::seconds(60));    // it never speaks
    platform::Handle conn(platform::standard_handle(0));
    std::printf("IFACE\n");
    std::fflush(stdout);
    interface::Session session(interface::Role::application);
    interface::Hello hello;
    hello.side = server ? interface::Side::server : interface::Side::window;
    hello.major = interface::kInterfaceMajor;
    hello.minor = interface::kInterfaceMinor;
    hello.schema_build = interface::schema_build();
    hello.current_state_epoch = 1;
    if (!session.client_handshake(conn, hello).ok()) return 1;
    interface::Message ready;
    ready.kind = interface::MessageKind::ready;
    ready.ready = {hello.side, "ready"};
    if (!session.send(conn, ready).ok()) return 1;
    if (what == "no-window") std::ofstream(root + "/works") << "1";
    if (what == "no-window" || what == "hung-window" || what == "saves" || what == "nothing" || what == "silent") {
        if (!server) return 0;
        for (;;) {
            interface::Message m;
            bool there = false;
            if (!session.poll_recv(conn, m, there).ok()) break;     // asked to end
            if (there && m.kind == interface::MessageKind::heartbeat && !session.send(conn, m).ok()) break;
            if (!there) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const platform::Handle status(platform::standard_handle(1));
        if (what == "hung-window") std::this_thread::sleep_for(std::chrono::seconds(2));     // in the middle of a long step
        if (what != "silent") boot::LoginSaveNotice::send(status, what == "nothing" ? 0 : 20000);
        std::this_thread::sleep_for(std::chrono::milliseconds(what == "saves" || what == "no-window" || what == "hung-window" ? 2500 : 20000));
        std::ofstream(root + "/saved") << "new login";
        std::_Exit(0);
    }
    const bool sends = server == (what == "unread");
    int sent = 0, got = 0;
    std::uint64_t round = 0;
    for (;;) {
        if (!sends && !server) {        // it reads nothing, and does nothing
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        while (sends && sent < kPieces && session.unsent() < kPiece) {
            interface::Message m;
            m.kind = interface::MessageKind::channel;
            m.channel = {interface::ChannelOp::data, 257, "app.pair.sync.cmd", {}, std::vector<std::uint8_t>(kPiece, 1)};
            if (!session.post(conn, std::move(m)).ok()) return 1;
            ++sent;
        }
        interface::Message m;
        bool there = false;
        if (!session.flush(conn).ok() || !session.poll_recv(conn, m, there).ok()) return 0;
        if (!there) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        if (m.kind == interface::MessageKind::heartbeat) {
            interface::Message beat;
            beat.kind = interface::MessageKind::heartbeat;
            beat.heartbeat = {hello.side, ++round};
            if (!session.post(conn, std::move(beat)).ok()) return 1;
        } else if (m.kind == interface::MessageKind::channel) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));      // it has work to do for each
            if (++got == kPieces) std::ofstream(root + "/all") << "read";
        }
    }
}

void run_holds() {
    std::printf("-- holds\n");
    const auto root = std::filesystem::absolute("peer_test_root");
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    window::Presenter presenter;
    supervisor::ProcessPeer peer(root.string(), presenter, boot::system_clock(), 100);
    CHECK_OK(peer.start_pair(1, "holds", "", {}));
    const auto began = Clock::now();
    int ready = 0;
    while (ready < 2 && ms_since(began) < 20000) {
        std::vector<supervisor::AppEvent> events;
        peer.poll_events(events);
        for (const auto& e : events) ready += e.kind == supervisor::AppEvent::Kind::ready ? 1 : 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(ready == 2);
    std::vector<std::uint8_t> server, window;
    const auto held = [](const platform::Status& s) {
        return s.code == platform::Code::busy && s.what.find(interface::kWindowHolds) != std::string::npos;
    };
    CHECK(held(peer.request_pair_handover(1, server, window)));
    CHECK(!std::filesystem::exists(root / "asked") && peer.pair_alive(1));
    std::ofstream(root / "sent") << "yes";
    platform::Status given{platform::Code::busy, 0, ""};
    while (!given.ok() && ms_since(began) < 20000) {
        std::vector<supervisor::AppEvent> events;
        peer.poll_events(events);
        given = peer.request_pair_handover(1, server, window);
        CHECK(given.ok() || held(given));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_OK(given);
    CHECK(std::string(server.begin(), server.end()) == "server" && std::string(window.begin(), window.end()) == "window");
    CHECK_OK(peer.stop_pair(1));
}

void run(const std::string& what) {
    std::printf("-- %s\n", what.c_str());
    const auto root = std::filesystem::absolute("peer_test_root");
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    window::Presenter presenter;
    supervisor::ProcessPeer peer(root.string(), presenter, boot::system_clock(), 100);
    CHECK_OK(peer.start_pair(1, what, "", {}));
    const auto began = Clock::now();
    auto heard = began;
    std::int64_t quiet = 0, slowest = 0;
    bool server_lost = false, window_lost = false, done = false;
    while (!done && !server_lost && ms_since(began) < 60000) {
        const auto turn = Clock::now();
        std::vector<supervisor::AppEvent> events;
        peer.poll_events(events);
        slowest = std::max(slowest, ms_since(turn));
        for (const auto& e : events) {
            const bool server = e.role == supervisor::AppRole::server;
            if (e.kind == supervisor::AppEvent::Kind::exited) {
                std::printf("   the %s: %s\n", server ? "server" : "window", e.detail.c_str());
                (server ? server_lost : window_lost) = true;
            }
            if (server && e.kind == supervisor::AppEvent::Kind::heartbeat) {
                quiet = std::max(quiet, ms_since(heard));
                heard = Clock::now();
            }
        }
        done = what == "flood" ? std::filesystem::exists(root / "all") : window_lost;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(done);
    CHECK(!server_lost);
    CHECK(window_lost == (what == "unread"));
    CHECK(quiet < 3000);        // the supervisor gives a side up after 5 s
    CHECK(slowest < 1000);      // what waited for a side waited 2 s
    CHECK_OK(peer.stop_pair(1));
}

void a_window_fails(const std::string& what) {
    std::printf("-- %s\n", what.c_str());
    const auto root = std::filesystem::absolute("peer_test_root");
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    window::Presenter presenter;
    supervisor::ProcessPeer peer(root.string(), presenter, boot::system_clock(), 1000);
    CHECK_OK(peer.start_pair(1, what, "", {}));
    bool ready = false, lost = false;
    for (const auto began = Clock::now(); !(ready && lost) && ms_since(began) < 20000;) {
        std::vector<supervisor::AppEvent> events;
        peer.poll_events(events);
        for (const auto& e : events) {
            const bool server = e.role == supervisor::AppRole::server;
            ready |= server && e.kind == supervisor::AppEvent::Kind::ready;
            lost |= !server && e.kind == supervisor::AppEvent::Kind::exited;
            CHECK(!(server && e.kind == supervisor::AppEvent::Kind::exited));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(ready && lost);
    const auto asked = Clock::now();
    CHECK_OK(peer.stop_pair(1));
    const auto took = ms_since(asked);
    std::printf("   stopped in %lld ms\n", static_cast<long long>(took));
    CHECK(std::filesystem::exists(root / "saved") == (what == "saves"));
    if (what == "silent") CHECK(took >= boot::kQuietMs - 100);   // it answered until then: it is given its time
    CHECK(took < 15000);        // neither the 20 s it was told of, nor those the others would have taken
}

// The window's start fails while the server is at work already: core has not heard it say that it is ready.
// One that hangs keeps core from reading the server for five seconds: that is no silence of the server's.
void a_window_never_starts(const std::string& what) {
    std::printf("-- %s\n", what.c_str());
    const auto root = std::filesystem::absolute("peer_test_root");
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    window::Presenter presenter;
    supervisor::ProcessPeer peer(root.string(), presenter, boot::system_clock(), 100);
    CHECK(!peer.start_pair(1, what, "", {}).ok());
    CHECK(std::filesystem::exists(root / "saved"));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 5 && std::string(argv[1]) == "app" && std::string(argv[4]) == "holds") return holder(argv[2], argv[3]);
    if (argc >= 5 && std::string(argv[1]) == "app") return application(argv[2], argv[3], argv[4]);
    run_holds();
    run("flood");
    run("unread");
    for (const char* what : {"saves", "nothing", "silent"}) a_window_fails(what);
    for (const char* what : {"no-window", "hung-window"}) a_window_never_starts(what);
    return check::finish("peer_test");
}
