// Functional tests of the real daemon, `core run` (core/supervisor/daemon.h), as the launcher starts it: the core
// binary, a root of its own, an application placed with `core place-app`, and the launcher's lifeline on its standard
// input. Real processes, real files, a little real time; no network.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "check.h"
#include "crypto/pq_sign.h"
#include "platform/platform.h"
#include "record/record.h"
#include "rescue/terminal.h"
#include "supervisor/control_timeout.h"
#include "supervisor/daemon.h"
#include "supervisor/peer.h"

using namespace nexus::core;
namespace fs = std::filesystem;

namespace {

const std::string kSeeds =
    "daemon-test:"
    "101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
    "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";

// A clean environment: no NEXUS_* of the session that runs the tests (core refuses installs from inside a session).
std::vector<std::string> clean_env(const std::string& home) {
    std::vector<std::string> env = {"HOME=" + home, "NEXUS_CORE_HOME=" + home + "/core"};
    std::string path;
    if (platform::environment_value("PATH", path)) env.push_back("PATH=" + path);
#if defined(_WIN32)
    std::string sysroot;
    if (platform::environment_value("SystemRoot", sysroot)) env.push_back("SystemRoot=" + sysroot);
#endif
    return env;
}

struct Ran {
    int code = -1;
    std::string out;
};

// Runs the core CLI to its end, with its standard output and error read into `out`.
Ran run_cli(const std::vector<std::string>& args, const std::vector<std::string>& env) {
    Ran ran;
    platform::Handle mine, theirs;
    if (!platform::local_pair(mine, theirs).ok()) return ran;
    platform::SpawnOptions sp{};
    sp.argv = {NEXUS_CORE_BIN};
    sp.argv.insert(sp.argv.end(), args.begin(), args.end());
    sp.inherit_environment = false;
    sp.environment = env;
    sp.handles = {{1, theirs.get()}, {2, theirs.get()}};
    platform::Process proc;
    if (!platform::Process::spawn(sp, proc).ok()) return ran;
    theirs.reset();
    char buf[1024];
    bool eof = false;
    const auto cli_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20000);
    for (;;) {
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
            cli_deadline - std::chrono::steady_clock::now()).count();
        if (rem <= 0) break;
        std::size_t got = 0;
        if (!platform::read_some_timeout(mine, buf, sizeof buf, static_cast<int>(rem), got).ok()) break;
        if (got == 0) {
            eof = true;
            break;
        }
        ran.out.append(buf, got);
    }
    if (!eof && proc.running()) {
        (void)proc.kill_group();
    }
    platform::ExitStatus ex{};
    if (proc.wait(ex).ok() && !ex.signaled) ran.code = ex.code;
    // Windows writes text lines with \r\n: the lines are compared without it.
    ran.out.erase(std::remove(ran.out.begin(), ran.out.end(), '\r'), ran.out.end());
    return ran;
}

bool wait_for(int ms, const std::function<bool()>& done) {
    // Include the cost of spawning and waiting for each CLI probe in the deadline.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

// A root with this core installed as a build of its own, and the application at `app` placed (last_good).
struct Root {
    std::string home, root, core_id, app_id;
    std::vector<std::string> env;

    // `name` is under the test's directory; an absolute one (the control channel's socket path must be short) is
    // taken as it is.
    Root(const std::string& name, const std::string& app) {
        home = fs::path(name).is_absolute() ? name : fs::absolute(name).string();
        root = home + "/core";
        fs::remove_all(home);
        fs::create_directories(home);
        env = clean_env(home);
        Ran inst = run_cli({"install", root, NEXUS_CORE_BIN}, env);
        CHECK(inst.code == 0);
        std::string text;
        CHECK_OK(platform::read_file(root + "/current", 64, text));
        core_id = text.substr(0, text.find('\n'));
        // Short timings, so the heartbeat cases run in seconds: core beats every 200 ms, a side silent 1 s is hung.
        const std::string config = "heartbeat_timeout_ms 1000\nprobation_ms 3000\n";
        CHECK_OK(platform::durable_replace(root + "/config", config.data(), config.size()));
        std::string tk_line;
        CHECK_OK(nexus::core::crypto::format_trusted_key_from_seeds(kSeeds, tk_line));
        const std::string tk_file = home + "/trusted_keys.pub";
        CHECK_OK(platform::durable_replace(tk_file, tk_line.data(), tk_line.size()));
        Ran pinned = run_cli({"trust-key", "--root", root, "--key-file", tk_file}, env);
        CHECK(pinned.code == 0);
        Ran placed = run_cli({"place-app", "--root", root, "--app", app, "--sign-seeds", kSeeds}, env);
        CHECK(placed.code == 0);
        app_id = placed.out.substr(0, placed.out.find('\n'));
    }

    // The placed build, as boot::install names it: core.exe on Windows (CreateProcessW is given the program by name
    // and adds no extension), core elsewhere.
    std::string exe() const {
#if defined(_WIN32)
        return root + "/cores/" + core_id + "/core.exe";
#else
        return root + "/cores/" + core_id + "/core";
#endif
    }
    bool good() const { return fs::exists(root + "/cores/" + core_id + "/good"); }
    std::string status() { return run_cli({"status", root}, env).out; }
};

// The daemon as the launcher runs it: `cores/<id>/core run ROOT ID --headless`, its lifeline on standard input.
struct Daemon {
    platform::Handle lifeline;
    platform::Process proc;

    explicit Daemon(const Root& r) {
        platform::Handle theirs;
        CHECK_OK(platform::local_pair(lifeline, theirs));
        platform::SpawnOptions sp{};
        sp.argv = {r.exe(), "run", r.root, r.core_id, "--headless"};
        sp.inherit_environment = false;
        sp.environment = r.env;
        sp.handles = {{0, theirs.get()}};
        CHECK_OK(platform::Process::spawn(sp, proc));
    }

    bool running() {
        bool ended = false;
        platform::ExitStatus ex{};
        if (!proc.running()) return false;
        return proc.poll(ended, ex).ok() && !ended;
    }

    // Closes the lifeline (the launcher is gone): the daemon ends, with 0.
    int stop() {
        lifeline.reset();
        platform::ExitStatus ex{};
        if (!wait_for(20000, [&] { return !running(); })) {
            (void)proc.kill_group();
            (void)proc.wait(ex);
            return -1;
        }
        return 0;
    }
};

// An application that is not a library at all: every start fails. The old `core run` exited 1 after 5 s, before
// its good mark, and the launcher refused the core. Now it shows rescue, stays up, and marks its build good.
void test_broken_application() {
    std::printf("-- a broken application: core run stays up in rescue and marks itself good\n");
    const std::string junk = fs::absolute("not-a-library").string();
    std::ofstream(junk, std::ios::binary) << "this is not a shared library\n";
    Root r("broken", junk);
    Daemon d(r);
    CHECK(wait_for(20000, [&] { return r.good(); }));
    CHECK(wait_for(20000, [&] { return r.status().find("app.phase=rescue") != std::string::npos; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(6000));  // past the old 5 s window
    CHECK(d.running());
    CHECK(!fs::exists(r.root + "/cores/" + r.core_id + "/refused"));
    CHECK(d.stop() == 0);
}

std::string field(const std::string& status, const std::string& name) {
    const std::size_t at = status.find(name + "=");
    if (at == std::string::npos) return {};
    const std::size_t start = at + name.size() + 1;
    return status.substr(start, status.find('\n', start) - start);
}

// The stub application, healthy: it answers core's heartbeats. The old peer never beat the server side, so after
// one heartbeat timeout its server looked stalled, and in three it crash-looped and was shunned. Now it runs on.
void test_healthy_application() {
    std::printf("-- the stub application: still running, never shunned, after six heartbeat timeouts\n");
    Root r("healthy", NEXUS_APP_MODULE_BIN);
    Daemon d(r);
    CHECK(wait_for(20000, [&] { return field(r.status(), "app.phase") == "running" && r.good(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(6000));
    const std::string status = r.status();
    CHECK(field(status, "app.phase") == "running");
    CHECK(field(status, "app.shun_count") == "0");
    CHECK(field(status, "app.last_good") == r.app_id);
    CHECK(d.running());
    CHECK(d.stop() == 0);
}

// A hung application: ready, then silent, its process alive and its connection open. Core's heartbeats go
// unanswered; the supervisor restarts it until it crash-loops, and it is shunned: a hang is noticed, not only a
// closed socket.
void test_hung_application() {
    std::printf("-- a hung application: noticed by its silence, shunned, rescue\n");
    Root r("hung", NEXUS_HANG_MODULE_BIN);
    Daemon d(r);
    CHECK(wait_for(30000, [&] { return field(r.status(), "app.shun_count") == "1"; }));
    const std::string status = r.status();
    CHECK(field(status, "app.phase") == "rescue");
    CHECK(status.find("heartbeat stalled") != std::string::npos);
    CHECK(d.running() && r.good());
    CHECK(d.stop() == 0);
}

// An ordinary stop: the application still has 3 s of work when core closes its connection, and does it. Before, core killed
// it at once, and the launcher would have killed core after 2 s.
void test_ordered_stop() {
    std::printf("-- an ordinary stop waits for the application\n");
    Root r("ordered_stop", NEXUS_SLOW_END_MODULE_BIN);
    Daemon d(r);
    CHECK(wait_for(30000, [&] { return field(r.status(), "app.phase") == "running" && r.good(); }));
    const std::string note = r.root + "/ended-in-order";
    CHECK(!fs::exists(note));
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(d.stop() == 0);
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(fs::exists(note));
    CHECK(took >= std::chrono::milliseconds(2900) && took < std::chrono::milliseconds(9000));
}

std::string control_test_directory(const std::string& prefix) {
#if defined(_WIN32)
    return fs::absolute(prefix + std::to_string(platform::current_process_id())).string();
#else
    return "/tmp/" + prefix + std::to_string(platform::current_process_id());
#endif
}

// One side of an application, run by this program as `core app` runs one (ProcessPeer starts its own executable). The window
// is ready at once, speaks to its server at once, and answers core; the server says that it opens until `go` is there,
// then writes down what the window had said.
int waiting_side(const std::string& role, const std::string& root) {
    const bool server = role == "server";
    std::printf("IFACE\n");
    std::fflush(stdout);
    platform::Handle conn(platform::standard_handle(0));
    interface::Limits limits;
    limits.io_timeout_ms = 5000;
    interface::Session session(interface::Role::application, limits);
    interface::Hello hello;
    hello.side = server ? interface::Side::server : interface::Side::window;
    hello.major = interface::kInterfaceMajor;
    hello.minor = interface::kInterfaceMinor;
    hello.schema_build = interface::schema_build();
    if (!session.client_handshake(conn, hello, nullptr).ok()) return 1;
    const auto say = [&](const std::string& name, const std::string& text) {
        interface::Message m;
        m.kind = interface::MessageKind::channel;
        m.channel = {interface::ChannelOp::data, 1, name, {}, {text.begin(), text.end()}};
        return session.send(conn, m).ok();
    };
    if (server && fs::exists(root + "/refuse")) {
        std::printf("REFUSED ais.json does not read\n");
        std::fflush(stdout);
        return interface::kOpenRefusedExit;
    }
    while (server && !fs::exists(root + "/go")) {
        if (!say(interface::kOpeningChannel, "")) return 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    interface::Message ready;
    ready.kind = interface::MessageKind::ready;
    ready.ready = {hello.side, "waiting"};
    if (!session.send(conn, ready).ok()) return 1;
    for (int i = 1; !server && i <= 3; ++i) {
        if (!say("app.pair.sync.test", std::to_string(i))) return 1;
    }
    std::string heard;
    std::uint64_t round = 0;
    for (;;) {
        interface::Message in;
        limits.io_timeout_ms = 30000;
        if (!session.recv(conn, in).ok()) return 0;
        if (in.kind == interface::MessageKind::channel && server) {
            heard.append(in.channel.payload.begin(), in.channel.payload.end());
            if (heard.size() == 3 && !platform::durable_replace(root + "/heard", heard.data(), heard.size()).ok()) return 1;
        } else if (in.kind == interface::MessageKind::heartbeat || in.kind == interface::MessageKind::frame_tick) {
            interface::Message out;
            out.kind = interface::MessageKind::heartbeat;
            out.heartbeat = {hello.side, ++round};
            if (!session.send(conn, out).ok()) return 1;
        }
    }
}

// The server opens for more than an hour of core's clock, and the window is there all the while: core goes on reading it,
// or its connection fills with its answers to core's beats and it gives up. What it said to the server first is kept.
void test_a_live_window_beside_a_long_open() {
    std::printf("-- a window that waits an hour for its server is read all the while\n");
    struct Clock final : boot::Clock {
        std::int64_t now = 1000;
        std::int64_t now_ms() override { return now; }
        void sleep_ms(int ms) override { now += ms; }
    } clock;
    const std::string root = fs::absolute("long-open").string();
    fs::remove_all(root);
    fs::create_directories(root);
    window::Presenter presenter;
    supervisor::ProcessPeer peer(root, presenter, clock);
    const auto started = peer.start_pair(1, "long-open", root, {});
    CHECK_OK(started);
    if (!started.ok()) return;
    int beats = 0, opening = 0;
    std::vector<supervisor::AppEvent> events;
    const auto turn = [&] {
        clock.now += 1000;
        peer.send_frame_tick(1, 1);
        events.clear();
        peer.poll_events(events);
        for (const auto& ev : events) {
            if (ev.kind == supervisor::AppEvent::Kind::exited) std::fprintf(stderr, "gone: %s\n", ev.detail.c_str());
            CHECK(ev.kind != supervisor::AppEvent::Kind::exited);
            beats += ev.kind == supervisor::AppEvent::Kind::heartbeat && ev.role == supervisor::AppRole::window ? 1 : 0;
            opening += ev.kind == supervisor::AppEvent::Kind::opening ? 1 : 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    for (int s = 0; s < 6000 && peer.pair_alive(1); ++s) turn();
    CHECK(peer.pair_alive(1) && beats > 5000 && opening > 10);
    CHECK_OK(platform::durable_replace(root + "/go", "1", 1));
    CHECK(wait_for(10000, [&] {
        turn();
        return fs::exists(root + "/heard");
    }));
    std::string heard;
    CHECK_OK(platform::read_file(root + "/heard", 16, heard));
    CHECK(heard == "123" && peer.pair_alive(1));
    CHECK_OK(peer.stop_pair(1));
}

// The server refuses its open right after its hello, and core has more to hand over than their connection holds: that is a
// refusal too, not a start that failed.
void test_a_refusal_with_a_handover_unread() {
    std::printf("-- a refusal is one, also when a handover waits unread\n");
    const std::string root = fs::absolute("refused-handover").string();
    fs::remove_all(root);
    fs::create_directories(root);
    CHECK_OK(platform::durable_replace(root + "/refuse", "1", 1));
    window::Presenter presenter;
    boot::Clock& clock = boot::system_clock();
    supervisor::ProcessPeer peer(root, presenter, clock);
    CHECK_OK(peer.start_pair(1, "refused-handover", root, std::vector<std::uint8_t>(4u << 20, 7)));
    std::vector<supervisor::AppEvent> events;
    CHECK(wait_for(10000, [&] {
        peer.poll_events(events);
        for (const auto& ev : events) {
            if (ev.role == supervisor::AppRole::server && ev.kind == supervisor::AppEvent::Kind::open_refused) return true;
        }
        return false;
    }));
    for (const auto& ev : events) {
        if (ev.role != supervisor::AppRole::server) continue;
        CHECK(ev.kind == supervisor::AppEvent::Kind::hello || ev.kind == supervisor::AppEvent::Kind::open_refused);
        if (ev.kind == supervisor::AppEvent::Kind::open_refused) CHECK(ev.detail == "ais.json does not read");
    }
    CHECK_OK(peer.stop_pair(1));
}

// A missing transition invalidates the rest of a swap sequence. Report the last
// observation before stopping the daemon, so a later timeout cannot hide it.
bool await_status(Root& root, Daemon& daemon, const std::string& expected, int ms = 20000,
                  bool require_good = false, bool require_shun = false) {
    std::string status;
    const bool ready = wait_for(ms, [&] {
        status = root.status();
        return field(status, "daemon").find(expected) != std::string::npos &&
               (!require_good || root.good()) &&
               (!require_shun || field(status, "app.shun_count") == "1");
    });
    if (!ready) {
        std::fprintf(stderr, "Waiting for daemon '%s', last status\n%s\n", expected.c_str(), status.c_str());
        CHECK(daemon.stop() == 0);
    }
    CHECK(ready);
    return ready;
}

// An open that takes longer than the two seconds a hello is given: the server says that it opens, so core waits, and
// neither restarts nor shuns it (supervisor_test.cpp has one longer than the whole time for the check). One that is refused for something a person mends is tried again
// until it is let through, with the reason in the status.
void test_slow_and_refused_open() {
    std::printf("-- a slow open is waited for, a refused one tried again; nothing is shunned\n");
    {
        Root r(control_test_directory("nexus-slow-"), NEXUS_APP_MODULE_BIN);
        const std::string slow = "slow 6000";
        CHECK_OK(platform::durable_replace(r.root + "/stub_open", slow.data(), slow.size()));
        const auto began = std::chrono::steady_clock::now();
        Daemon d(r);
        CHECK(await_status(r, d, "opening_s=", 10000));
        CHECK(await_status(r, d, "phase=running last_good=" + r.app_id, 30000));
        CHECK(std::chrono::steady_clock::now() - began >= std::chrono::seconds(6));
        const std::string status = r.status();
        CHECK(field(status, "app.shun_count") == "0" && field(status, "app.last_good") == r.app_id);
        CHECK(status.find("timed out") == std::string::npos);
        CHECK(d.running() && d.stop() == 0);
    }
    {
        Root r(control_test_directory("nexus-refused-"), NEXUS_APP_MODULE_BIN);
        const std::string refuse = "refuse ais.json does not read";
        CHECK_OK(platform::durable_replace(r.root + "/stub_open", refuse.data(), refuse.size()));
        Daemon d(r);
        CHECK(await_status(r, d, "ais.json does not read"));
        std::this_thread::sleep_for(std::chrono::milliseconds(12000));  // two more tries
        const std::string status = r.status();
        CHECK(field(status, "app.shun_count") == "0" && field(status, "app.last_good") == r.app_id);
        CHECK(field(status, "daemon").find("phase=rescue") == std::string::npos);
        std::error_code ec;
        fs::remove(r.root + "/stub_open", ec);
        CHECK(await_status(r, d, "phase=running last_good=" + r.app_id));
        CHECK(field(r.status(), "app.shun_count") == "0");
        CHECK(d.running() && d.stop() == 0);
    }
}


// Use a scripted control peer so the disconnect happens after a reply prefix was sent.
void test_control_reconnect() {
    const std::string root = control_test_directory("nxcc-");
    const bool created = fs::create_directory(root);
    CHECK(created);
    if (!created) return;

    platform::Listener listener;
    const auto listening = platform::Listener::listen(supervisor::control_endpoint(root), listener);
    CHECK_OK(listening);
    if (listening.ok()) {
        auto request = [&](const std::string& response, std::string& reply) {
            std::thread peer([&] {
                platform::Handle conn;
                bool accepted = false;
                const bool ready = wait_for(5000, [&] {
                    const auto status = listener.accept_ready(conn, accepted);
                    return !status.ok() || accepted;
                });
                CHECK(ready && accepted);
                if (!ready || !accepted) return;

                const std::string expected = "status\n";
                std::string command;
                while (command.size() < expected.size()) {
                    char bytes[16];
                    std::size_t got = 0;
                    const auto status = platform::read_some_timeout(conn, bytes, sizeof bytes, 5000, got);
                    CHECK_OK(status);
                    CHECK(got != 0);
                    if (!status.ok() || got == 0) return;
                    command.append(bytes, got);
                }
                CHECK(command == expected);
                CHECK_OK(platform::write_all_timeout(conn, response.data(), response.size(), 5000));
            });
            const auto status = supervisor::control_request(root, "status", reply);
            peer.join();
            return status;
        };

        std::string reply = "stale";
        CHECK_REFUSED(request("ok phase=run", reply), platform::Code::closed);
        CHECK(reply.empty());
        CHECK_OK(request("ok phase=running\n", reply));
        CHECK(reply == "ok phase=running");

        auto accept_and_read_status = [&](platform::Handle& conn) -> bool {
            bool accepted = false;
            const bool ready = wait_for(5000, [&] {
                const auto status = listener.accept_ready(conn, accepted);
                return !status.ok() || accepted;
            });
            CHECK(ready && accepted);
            if (!ready || !accepted) return false;
            const std::string expected = "status\n";
            std::string command;
            while (command.size() < expected.size()) {
                char bytes[16];
                std::size_t got = 0;
                const auto status = platform::read_some_timeout(conn, bytes, sizeof bytes, 5000, got);
                if (!status.ok() || got == 0) return false;
                command.append(bytes, got);
            }
            CHECK(command == expected);
            return command == expected;
        };

        // 1) Silent control peer: control_request gives up at timeout_ms instead of hanging.
        {
            std::atomic<bool> done{false};
            std::thread peer([&] {
                platform::Handle conn;
                if (!accept_and_read_status(conn)) return;
                while (!done.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            });
            reply = "stale";
            const auto t0 = std::chrono::steady_clock::now();
            const auto st = supervisor::control_request_timeout(root, "status", reply, 120);
            const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            done.store(true, std::memory_order_release);
            peer.join();
            CHECK_REFUSED(st, platform::Code::busy);
            CHECK(reply.empty());
            CHECK(elapsed_ms >= 60 && elapsed_ms < 5000);
        }

        // 2) Trickling control peer: total monotonic deadline bounds multi-chunk reads.
        {
            std::atomic<bool> done{false};
            std::thread peer([&] {
                platform::Handle conn;
                if (!accept_and_read_status(conn)) return;
                while (!done.load(std::memory_order_acquire)) {
                    if (!platform::write_all_timeout(conn, "o", 1, 200).ok()) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                }
            });
            reply = "stale";
            const auto t0 = std::chrono::steady_clock::now();
            const auto st = supervisor::control_request_timeout(root, "status", reply, 160);
            const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            done.store(true, std::memory_order_release);
            peer.join();
            CHECK_REFUSED(st, platform::Code::busy);
            CHECK(reply.empty());
            CHECK(elapsed_ms >= 80 && elapsed_ms < 5000);
        }

        // 3a) Multi-line daemon reply > 64 KiB succeeds.
        {
            std::string multiline = "ok " + std::string(4093, 'x') + "\n";
            const std::string one_line = "line " + std::string(1000, 'm') + "\n";
            for (int i = 0; i < 80; ++i) {
                multiline += one_line;
            }
            CHECK(multiline.size() > 64 * 1024);
            std::thread peer([&] {
                platform::Handle conn;
                if (!accept_and_read_status(conn)) return;
                (void)platform::write_all_timeout(conn, multiline.data(), multiline.size(), 5000);
            });
            reply.clear();
            CHECK_OK(supervisor::control_request_timeout(root, "status", reply, 5000));
            peer.join();
            std::string expected = multiline;
            expected.pop_back();
            CHECK(reply == expected);
        }

        // 3b) Single-line daemon reply > 4096 bytes succeeds (bounded by the request deadline, not a per-line cap).
        {
            const std::string expected = "ok " + std::string(8192, 'a');
            const std::string wire = expected + "\n";
            std::thread peer([&] {
                platform::Handle conn;
                if (!accept_and_read_status(conn)) return;
                (void)platform::write_all_timeout(conn, wire.data(), wire.size(), 5000);
            });
            reply.clear();
            CHECK_OK(supervisor::control_request_timeout(root, "status", reply, 5000));
            peer.join();
            CHECK(reply == expected);
        }

        listener.close();
    }
    fs::remove_all(root);
}

// `core swap`, `core place-app --activate` and `core rollback` reach the running daemon over its control channel and
// go through the check and probation; a failing candidate is rolled back and shunned; with no daemon running, a swap
// is queued and taken at its next start. Before, place-app --activate wrote last_good straight, and a running daemon
// overwrote what the record verbs wrote.
void test_swap_over_control() {
    std::printf("-- swap, activate and rollback over the control channel\n");
    const std::string home = control_test_directory("nxcd-");
    Root r(home, NEXUS_APP_MODULE_BIN);
    const std::string a = r.app_id;
    {
        Daemon d(r);
        if (!await_status(r, d, "phase=running last_good=" + a, 20000)) return;
        Ran placed = run_cli({"place-app", "--root", r.root, "--app", NEXUS_STUB_B_MODULE_BIN, "--sign-seeds", kSeeds}, r.env);
        const std::string b = placed.out.substr(0, placed.out.find('\n'));
        CHECK(placed.code == 0 && field(r.status(), "app.last_good") == a);
        Ran swapped = run_cli({"swap", r.root, b}, r.env);
        CHECK(swapped.code == 0 && swapped.out.find("ok swapping to " + b) != std::string::npos);
        CHECK(field(r.status(), "app.last_good") == a);  // not straight to last_good
        if (!await_status(r, d, "phase=running last_good=" + b, 20000)) return;
        CHECK(field(r.status(), "app.last_good") == b);

        // place-app --activate: a candidate, never last_good at once; the hung one fails probation, is rolled back
        // and shunned, and b runs on.
        Ran hung = run_cli({"place-app", "--root", r.root, "--app", NEXUS_HANG_MODULE_BIN, "--sign-seeds", kSeeds, "--activate"},
                           r.env);
        // (its standard output, the id, comes last: the swap's answer goes to standard error first)
        std::string h = hung.out.substr(0, hung.out.find_last_not_of('\n') + 1);
        h = h.substr(h.find_last_of('\n') + 1);
        CHECK(hung.code == 0 && field(r.status(), "app.last_good") == b);
        if (!await_status(r, d, "phase=running last_good=" + b, 20000, false, true)) return;
        CHECK(r.status().find("shun " + h) != std::string::npos);
        CHECK(field(r.status(), "app.last_good") == b);

        // core rollback: to the build before last_good, through the daemon.
        Ran back = run_cli({"rollback", r.root}, r.env);
        CHECK(back.code == 0 && back.out.find("ok rolling back") != std::string::npos);
        if (!await_status(r, d, "phase=running last_good=" + a, 20000)) return;
        CHECK(d.stop() == 0);
    }
    // No daemon: the swap is queued, and the next daemon takes it.
    std::string b_id;
    for (const auto& entry : fs::directory_iterator(r.root + "/apps")) {
        const std::string id = entry.path().filename().string();
        if (id != a && field(r.status(), "app.good_ring").find(id) != std::string::npos) b_id = id;
    }
    CHECK(!b_id.empty());
    Ran queued = run_cli({"swap", r.root, b_id}, r.env);
    CHECK(queued.code == 0 && queued.out.find("not running") != std::string::npos && fs::exists(r.root + "/swap.next"));
    {
        Daemon d(r);
        if (!await_status(r, d, "phase=running last_good=" + b_id, 30000)) return;
        CHECK(!fs::exists(r.root + "/swap.next"));
        CHECK(d.stop() == 0);
    }
    fs::remove_all(home);
}

// Same core, two versions of the same application. A window which takes 2.6 seconds
// to load on a busy desktop should still be accepted. Check the fallback first, so
// a rejected healthy build is distinguishable from a failed automatic rollback.
void test_update_day(const std::string& scenario) {
    const auto home = control_test_directory("nxdu-");
    Root r(home, DAY_A);
    const std::string config = "heartbeat_timeout_ms 30000\nprobation_ms 3000\n";
    CHECK_OK(platform::durable_replace(r.root + "/config", config.data(), config.size()));
    {
        Daemon d(r);
        if (!await_status(r, d, "phase=running last_good=" + r.app_id)) return;
        const Ran placed = run_cli({"place-app", "--root", r.root, "--app", DAY_B, "--sign-seeds", kSeeds}, r.env);
        const std::string b = placed.out.substr(0, placed.out.find('\n'));
        CHECK(placed.code == 0 && !b.empty() && b != r.app_id);
        CHECK_OK(platform::durable_replace(r.root + "/day-" + b, scenario.data(), scenario.size()));
        const Ran swap = run_cli({"swap", r.root, b}, r.env);
        std::printf("update %s returned %d, %s\n", scenario.c_str(), swap.code, swap.out.c_str());
        if (scenario == "dies") {
            if (!await_status(r, d, "phase=probation")) return;
            CHECK_OK(platform::durable_replace(r.root + "/end-day-window", "x", 1));
        }
        std::string status;
        CHECK(wait_for(20000, [&] {
            status = r.status();
            return field(status, "daemon").find("phase=running") != std::string::npos &&
                   (field(status, "app.last_good") == b || status.find("shun " + b) != std::string::npos);
        }));
        std::printf("update %s settled\n%s\n", scenario.c_str(), status.c_str());
        const bool back = field(status, "app.last_good") == r.app_id;
        CHECK(d.running());
        if (back) CHECK(status.find("shun " + b) != std::string::npos);
        const std::string dest = r.root + (back ? "/day_a-" : "/day_b-");
        std::string cursor, words;
        CHECK_OK(platform::read_file(dest + "server", 64, cursor));
        CHECK_OK(platform::read_file(dest + "window", 64, words));
        CHECK(cursor == "cursor" && words == "half-written");
        CHECK(back == (scenario == "nohello" || scenario == "dies"));
        CHECK(d.stop() == 0);
    }
    fs::remove_all(home);
}

// An unreadable record (both slots bad): the daemon shows rescue and stays up; `core reset-record` moves the record
// aside (its bytes kept) and the daemon reads it again; the next `core place-app` is swapped in by the daemon.
void test_reset_record() {
    std::printf("-- an unreadable record: rescue, core reset-record, an application placed again\n");
    const std::string home = control_test_directory("nxcr-");
    Root r(home, NEXUS_APP_MODULE_BIN);
    const std::string junk(4096, 'J');
    for (const char* slot : {"/record.slot.a", "/record.slot.b"}) {
        CHECK_OK(platform::overwrite_file_inplace(r.root + slot, junk.data(), junk.size()));
    }
    Daemon d(r);
    if (!await_status(r, d, "phase=rescue", 20000, true)) return;
    Ran reset = run_cli({"reset-record", r.root}, r.env);
    CHECK(reset.code == 0 && reset.out.find("kept " + r.root + "/record.slot.a.bad-1") != std::string::npos);
    if (!await_status(r, d, "ok phase=rescue last_good=(none)", 10000)) return;
    Ran placed = run_cli({"place-app", "--root", r.root, "--app", NEXUS_APP_MODULE_BIN, "--sign-seeds", kSeeds}, r.env);
    CHECK(placed.code == 0);
    if (!await_status(r, d, "phase=running last_good=" + r.app_id)) return;
    CHECK(d.running());
    CHECK(d.stop() == 0);
    fs::remove_all(home);
}

// The shell behind rescue, on a real pseudo-terminal: it runs a command; Ctrl-C reaches the job in front (the
// terminal is the shell's controlling terminal); `exit` ends it.
void test_rescue_shell() {
    std::printf("-- the rescue shell on a real terminal\n");
    const std::string root = fs::absolute("shell-root").string();
    fs::create_directories(root);
#if !defined(_WIN32)
    (void)::setenv("SHELL", "/bin/sh", 1);
#endif
    rescue::ShellTerminal shell(root, "");
    CHECK_OK(shell.start(80, 24));
    std::string out;
    auto type = [&](const std::string& text) {
        CHECK_OK(shell.write(std::vector<std::uint8_t>(text.begin(), text.end())));
    };
    auto wait_out = [&](const std::string& want, int ms) {
        return wait_for(ms, [&] {
            std::vector<std::uint8_t> got;
            shell.read(got);
            out.append(got.begin(), got.end());
            return out.find(want) != std::string::npos;
        });
    };
#if defined(_WIN32)
    // Require computed output so that an echoed input line cannot satisfy the check.
    type("set /a answer=6*7\r");
    type("if /i \"%CD%\"==\"%NEXUS_CORE_ROOT%\" echo nexus-%answer%\r");
    CHECK(wait_out("nexus-42", 10000));
#else
    type("echo nexus-$((6*7)) \"$NEXUS_CORE_ROOT\"\r");
    CHECK(wait_out("nexus-42 " + root, 10000));
    // Ctrl-C ends the job in front (the terminal is the shell's controlling terminal): the next command runs at
    // once, not after the 30 s sleep.
    type("sleep 30\r");
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    type("\x03");
    type("echo after-$((1+1))\r");
    CHECK(wait_out("after-2", 5000));
#endif
    // `exit` ends it (read on while it closes: a terminal's close waits for its output to drain).
    type("exit\r");
    CHECK(wait_for(5000, [&] {
        std::vector<std::uint8_t> rest;
        shell.read(rest);
        return !shell.running();
    }));
}


// H4 + H2: core run with /dev/null (or NUL) on stdin does not exit on frame 0; a transient supervisor.lock holder
// is retried and succeeds; a real held supervisor.lock is still refused.
void test_lifeline_and_lock() {
    std::printf("-- H4/H2: /dev/null stdin stays alive; transient supervisor.lock retries; held lock still refused\n");
    const std::string junk = fs::absolute("not-a-library-ll").string();
    std::ofstream(junk, std::ios::binary) << "junk\n";
    Root r("lifeline", junk);

    auto run_with_null_stdin = [&](int& exit_code) {
        platform::SpawnOptions sp{};
        sp.argv = {r.exe(), "run", r.root, r.core_id, "--headless", "--once"};
        sp.inherit_environment = false;
        sp.environment = r.env;
#if !defined(_WIN32)
        int devnull = ::open("/dev/null", O_RDONLY);
        CHECK(devnull >= 0);
        sp.handles = {{0, devnull}};
#else
        HANDLE devnull = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(devnull != INVALID_HANDLE_VALUE);
        sp.handles = {{0, reinterpret_cast<platform::native_handle>(devnull)}};
#endif
        platform::Process proc;
        CHECK_OK(platform::Process::spawn(sp, proc));
#if !defined(_WIN32)
        ::close(devnull);
#else
        CloseHandle(devnull);
#endif
        platform::ExitStatus ex{};
        CHECK_OK(proc.wait(ex));
        exit_code = ex.signaled ? -1 : ex.code;
    };

    // H4: /dev/null stdin must NOT stop core run before it marks itself good.
    int code = -1;
    run_with_null_stdin(code);
    CHECK(code == 0);
    CHECK(r.good());

    // H2a: transient supervisor.lock (held 120 ms then released) must succeed via brief retry.
    fs::remove(r.root + "/cores/" + r.core_id + "/good");
    {
        platform::Lock transient;
        CHECK_OK(platform::Lock::try_acquire(r.root + "/supervisor.lock", transient));
        std::thread releaser([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            transient.release();
        });
        code = -1;
        run_with_null_stdin(code);
        releaser.join();
        CHECK(code == 0);
        CHECK(r.good());
    }

    const std::string blocked_build(64, 'a');
    const std::string reason = "held lock regression";
    const auto read_slots = [&] {
        std::array<std::string, 2> slots;
        CHECK_OK(platform::read_file(r.root + "/record.slot.a", record::default_slot_bytes, slots[0]));
        CHECK_OK(platform::read_file(r.root + "/record.slot.b", record::default_slot_bytes, slots[1]));
        return slots;
    };
    const auto before = read_slots();

    // A held supervisor lock blocks both a second daemon and an offline record mutation.
    {
        platform::Lock held;
        CHECK_OK(platform::Lock::try_acquire(r.root + "/supervisor.lock", held));
        code = -1;
        run_with_null_stdin(code);
        CHECK(code != 0);
        Ran refused = run_cli({"shun", r.root, blocked_build, reason}, r.env);
        CHECK(refused.code != 0);
        CHECK(refused.out.find("supervisor lock is held") != std::string::npos);
        CHECK(read_slots() == before);
    }
    Ran applied = run_cli({"shun", r.root, blocked_build, reason}, r.env);
    CHECK(applied.code == 0);
    Ran listed = run_cli({"shun", r.root, "list"}, r.env);
    CHECK(listed.code == 0 && listed.out.find(blocked_build + " " + reason + "\n") != std::string::npos);
}


// L5 held processes wired through ProcessPeer: Build A spawns a held child via ProcessRequest, swaps to Build B via
// `core swap`, Build B receives the lent handle (ProcessNoticeOp::lent) with the exact same id/pid, wakes the child,
// and receives ProcessNoticeOp::exited when the child ends.
void test_held_swap() {
    std::printf("-- L5 held process survives core swap and delivers lent + exited notices to Build B\n");
    const std::string home = control_test_directory("nxch-");
    Root r(home, NEXUS_APP_MODULE_BIN);
    {
#if defined(_WIN32)
        std::string cmd;
        CHECK_OK(platform::self_path(cmd));
#else
        const std::string cmd = "read line\nexit 0\n";
#endif
        CHECK_OK(platform::durable_replace(r.root + "/held_test.cmd", cmd.data(), cmd.size()));
    }
    auto live = [&](const std::string& name) { return field(r.status(), "daemon").find(name) != std::string::npos; };
    auto read_txt = [](const std::string& p) {
        std::string out;
        (void)platform::read_file(p, 65536, out);
        return out;
    };
    {
        Daemon d(r);
        CHECK(wait_for(20000, [&] { return live("phase=running last_good=" + r.app_id); }));
        CHECK(wait_for(10000, [&] { return read_txt(r.root + "/held_A.log").find("spawned id=") != std::string::npos; }));
        const std::string log_a = read_txt(r.root + "/held_A.log");
        std::string id_pid;
        if (const auto pos = log_a.find("id="); pos != std::string::npos) {
            const auto end = log_a.find(" handle=", pos);
            id_pid = log_a.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        }
        CHECK(!id_pid.empty());

        Ran placed = run_cli({"place-app", "--root", r.root, "--app", NEXUS_STUB_B_MODULE_BIN, "--sign-seeds", kSeeds}, r.env);
        const std::string b = placed.out.substr(0, placed.out.find('\n'));
        CHECK(placed.code == 0);
        Ran swapped = run_cli({"swap", r.root, b}, r.env);
        CHECK(swapped.code == 0 && swapped.out.find("ok swapping to " + b) != std::string::npos);
        CHECK(wait_for(20000, [&] { return live("phase=running last_good=" + b); }));

        CHECK(wait_for(10000, [&] {
            return read_txt(r.root + "/held_b.log").find("lent " + id_pid + " handle=1") != std::string::npos;
        }));
        CHECK(wait_for(10000, [&] {
            return read_txt(r.root + "/held_b.log").find("exited " + id_pid + " code=0 signaled=0") != std::string::npos;
        }));
        CHECK(d.stop() == 0);
    }
    fs::remove_all(home);
}

void test_status_cli_timeout() {
    const std::string root = control_test_directory("nxst-");
    fs::remove_all(root);
    const bool created = fs::create_directory(root);
    CHECK(created);
    if (!created) return;

    platform::Listener listener;
    const auto listening = platform::Listener::listen(supervisor::control_endpoint(root), listener);
    CHECK_OK(listening);
    if (listening.ok()) {
        std::atomic<bool> done{false};
        std::thread peer([&] {
            platform::Handle conn;
            bool accepted = false;
            const bool ready = wait_for(5000, [&] {
                const auto status = listener.accept_ready(conn, accepted);
                return !status.ok() || accepted;
            });
            if (!ready || !accepted) return;
            char bytes[32];
            std::size_t got = 0;
            (void)platform::read_some_timeout(conn, bytes, sizeof bytes, 5000, got);
            while (!done.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        const auto t0 = std::chrono::steady_clock::now();
        const Ran ran = run_cli({"status", root}, clean_env(root));
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        done.store(true, std::memory_order_release);
        peer.join();
        CHECK(ran.code == 0);
        CHECK(field(ran.out, "daemon") == "(not running)");
        CHECK(elapsed_ms >= 2000 && elapsed_ms < 15000);

        // With supervisor.lock held and an unresponsive control listener, core status times out in ~3 s,
        // falls back to supervisor.lock, reports "(running; control unavailable)", and leaves no lock leak.
        {
            platform::Lock held_lock;
            CHECK_OK(platform::Lock::try_acquire(root + "/supervisor.lock", held_lock));
            std::atomic<bool> done_locked{false};
            std::thread peer_locked([&] {
                platform::Handle conn;
                bool accepted = false;
                const bool ready = wait_for(5000, [&] {
                    const auto status = listener.accept_ready(conn, accepted);
                    return !status.ok() || accepted;
                });
                if (!ready || !accepted) return;
                char bytes[32];
                std::size_t got = 0;
                (void)platform::read_some_timeout(conn, bytes, sizeof bytes, 5000, got);
                while (!done_locked.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            });
            const auto t1 = std::chrono::steady_clock::now();
            const Ran ran_locked = run_cli({"status", root}, clean_env(root));
            const auto locked_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t1).count();
            done_locked.store(true, std::memory_order_release);
            peer_locked.join();
            CHECK(ran_locked.code == 0);
            CHECK(field(ran_locked.out, "daemon") == "(running; control unavailable)");
            CHECK(locked_ms >= 2000 && locked_ms < 15000);

            listener.close();
            const Ran ran_no_listener = run_cli({"status", root}, clean_env(root));
            CHECK(ran_no_listener.code == 0);
            CHECK(field(ran_no_listener.out, "daemon") == "(running; control unavailable)");

            held_lock.release();
            platform::Lock verify_unlocked;
            CHECK_OK(platform::Lock::try_acquire(root + "/supervisor.lock", verify_unlocked));
            verify_unlocked.release();
        }
    }
    fs::remove_all(root);
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string which = argc > 1 ? argv[1] : "";
#if defined(_WIN32)
    // Only Build B can supply this wake line over the lent channel. EOF is a failure.
    if (which == "held_child") {
        return std::getchar() == 'g' && std::getchar() == 'o' && std::getchar() == '\n' ? 0 : 1;
    }
#endif
    if (which == "normal" || which == "nohello" || which == "dies" || which == "slow") test_update_day(which);
    if (which == "broken") test_broken_application();
    if (which == "healthy") test_healthy_application();
    if (which == "hung") test_hung_application();
    if (which == "ordered_stop") test_ordered_stop();
    if (which == "app" && argc >= 4) return waiting_side(argv[2], argv[3]);
    if (which == "opening") {
        test_a_live_window_beside_a_long_open();
        test_a_refusal_with_a_handover_unread();
        test_slow_and_refused_open();
    }
    if (which == "shell") test_rescue_shell();
    if (which == "swap") {
        test_control_reconnect();
        test_swap_over_control();
    }
    if (which == "reset") {
        test_reset_record();
        test_status_cli_timeout();
    }
    if (which == "lifeline") test_lifeline_and_lock();
    if (which == "held_swap") test_held_swap();
    return check::finish("core_daemon_functional_test");
}
