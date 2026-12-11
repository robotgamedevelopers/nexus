// Tests of core layer 5 (core/held): spawn, NEXUS_CORE_HELD marking, local_pair + send_handle/recv_handle descriptor
// lending, reclaim and survival across app disconnects/swaps, dead-child lend delivering ExitStatus + buffered
// output, once-only reap and stop-after-reap refusal, zero leaked handles, stale-PID rejection on simulated core
// restart, and Open Question 4 core install origin checks inside/outside held children. Event/pipe driven, zero sleeps.
#include <algorithm>
#include <chrono>
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "children.h"
#include "held/held.h"

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace nexus::core::held {
struct HeldTestAccess {
    static void set_csprng_fail(Manager& m, bool v) { m.csprng_fail_test_ = v; }
    static void set_unreapable(Manager& m, HeldId id) { m.unreapable_id_test_ = id; }
    static void set_fail_lend_at(Manager& m, int idx) { m.fail_lend_at_test_ = idx; }
    static Handle swap_channel_handle(Manager& m, HeldId id, std::size_t idx, Handle replacement) {
        Manager::Entry* e = m.find(id);
        if (!e || idx >= e->channels.size()) return {};
        Handle prev = std::move(e->channels[idx].handle);
        e->channels[idx].handle = std::move(replacement);
        return prev;
    }
};
}  // namespace nexus::core::held

using namespace nexus::core;
using platform::Code;
using platform::ExitStatus;
using platform::Handle;
using platform::Status;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string self;

class MemoryTable : public held::HeldTable {
public:
    held::HeldSnapshot snap;
    int remove_calls = 0;

    Status load(held::HeldSnapshot& out) override {
        out = snap;
        return Status{};
    }
    Status save_meta(held::HeldId next_id, held::Epoch core_epoch) override {
        snap.next_id = next_id;
        snap.last_core_epoch = core_epoch;
        return Status{};
    }
    Status upsert(const held::HeldRecord& record) override {
        for (held::HeldRecord& r : snap.records) {
            if (r.id == record.id) {
                r = record;
                return Status{};
            }
        }
        snap.records.push_back(record);
        return Status{};
    }
    Status remove(held::HeldId id) override {
        ++remove_calls;
        snap.records.erase(std::remove_if(snap.records.begin(), snap.records.end(),
                                          [id](const held::HeldRecord& r) { return r.id == id; }),
                           snap.records.end());
        return Status{};
    }
};

#if defined(_WIN32)
std::string endpoint(const std::string& name) { return "nexus-held-test-" + std::to_string(GetCurrentProcessId()) + "-" + name; }
#else
std::string endpoint(const std::string& name) { return "work/" + name + ".socket"; }
int open_descriptors() {
    int n = 0;
    for (int fd = 0; fd < 1024; ++fd) n += ::fcntl(fd, F_GETFD) >= 0 ? 1 : 0;
    return n;
}
#endif

std::string read_until_eof(const Handle& h) {
    std::string out;
    char buf[256];
    for (;;) {
        std::size_t got = 0;
        if (!platform::read_some(h, buf, sizeof buf, got).ok() || got == 0) break;
        out.append(buf, got);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

std::string read_line(const Handle& h) {
    std::string out;
    char c = 0;
    std::size_t got = 0;
    while (platform::read_some(h, &c, 1, got).ok() && got == 1 && c != '\n') {
        if (c != '\r') out += c;
    }
    return out;
}

// Re-exec helper modes specific to held_test.
int run_held_child(int argc, char** argv) {
    if (argc < 2) return -1;
    const std::string mode = argv[1];
    if (mode == "held-bye") {
        // argv: held-bye <notify_endpoint> <exit_code>
        if (argc < 4) return 90;
        std::fputs("farewell\n", stdout);
        std::fflush(stdout);
        Handle conn;
        if (platform::connect_local(argv[2], conn).ok()) conn.reset();
        return std::atoi(argv[3]);
    }
    if (mode == "held-install") {
        // argv: held-install <notify_endpoint> <root> <exe> [<table_record_pid_file>]
        if (argc < 5) return 91;
        Handle conn;
        if (!platform::connect_local(argv[2], conn).ok()) return 92;
        MemoryTable t;
        if (argc > 5) {
            // Wait for parent to persist held PID record, then strip NEXUS_CORE_HELD and test PGID check.
            char go = 0;
            std::size_t got = 0;
            if (!platform::read_some(conn, &go, 1, got).ok() || got != 1) return 93;
#if !defined(_WIN32)
            ::unsetenv(held::held_env_name);
#endif
            std::ifstream in(argv[5]);
            held::HeldRecord r;
            in >> r.id >> r.core_epoch >> r.pid;
            r.state = held::State::running;
            t.snap.last_core_epoch = r.core_epoch;
            t.snap.records.push_back(r);
        }
        std::string id;
        Status s = held::install(argv[3], argv[4], id, argc > 5 ? &t : nullptr);
        const char res = s.ok() ? 'A' : (s.code == Code::invalid ? 'R' : 'E');
        if (!platform::write_all(conn, &res, 1).ok()) return 4;
        conn.reset();
        return s.ok() ? 0 : 3;
    }
#if !defined(_WIN32)
    if (mode == "held-ignore-term") {
        if (argc < 3) return 94;
        ::signal(SIGTERM, SIG_IGN);
        Handle conn;
        if (platform::connect_local(argv[2], conn).ok()) conn.reset();
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    if (mode == "held-fork-stay") {
        if (argc < 3) return 95;
        const pid_t c = ::fork();
        if (c < 0) return 96;
        if (c == 0) {
            for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        {
            std::ofstream out(argv[2]);
            out << static_cast<long>(c) << "\n";
            out.flush();
        }
        return 0;
    }
#endif
    return -1;
}

// Wait: let's handle held-echo cleanly with std::fgets / std::fputs in children or simple C stdio so Handle never closes 0/1!
int run_held_echo(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "held-stdio-echo") != 0) return -1;
    std::setvbuf(stdin, nullptr, _IONBF, 0);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    char buf[256];
    while (std::fgets(buf, sizeof buf, stdin) != nullptr) {
        if (std::strcmp(buf, "quit\n") == 0) break;
        std::fputs(buf, stdout);
        std::fflush(stdout);
    }
    return 0;
}

void lend_and_recv(held::Manager& mgr, held::HeldId id, std::vector<Handle>& received, held::LendResult& res) {
    Handle a, b;
    CHECK_OK(platform::local_pair(a, b));
    CHECK_OK(mgr.lend(id, a, res));
    received.clear();
    for (std::size_t i = 0; i < res.handles_sent; ++i) {
        Handle h;
        CHECK_OK(platform::recv_handle(b, h));
        CHECK(h.valid());
        received.push_back(std::move(h));
    }
    CHECK(received.size() == res.handles_sent);
}

void unit_checks_and_refusals() {
    phase("unit_checks_and_refusals");
    // Pure origin guard checks.
    held::HeldSnapshot snap;
    snap.last_core_epoch = 4;
    snap.records.push_back({1, 4, "tok", 7777, "driver", {}, held::State::running, false, {}});
    snap.records.push_back({2, 3, "tok2", 8888, "driver", {}, held::State::running, false, {}});
    snap.records.push_back({3, 4, "tok3", 9999, "driver", {}, held::State::exited, true, {}});
    CHECK_OK(held::check_install_origin("", 7777, &snap, false));  // core not live
    CHECK_OK(held::check_install_origin("", 8888, &snap, true));   // older core epoch
    CHECK_OK(held::check_install_origin("", 9999, &snap, true));   // already exited
    CHECK_REFUSED(held::check_install_origin("1-1-abc", 1, &snap, false), Code::invalid);
    CHECK_REFUSED(held::check_install_origin("", 7777, &snap, true), Code::invalid);

    MemoryTable table;
    held::Manager mgr;
    CHECK_OK(mgr.open(&table));
    CHECK(mgr.core_epoch() == 1 && mgr.app_epoch() == 0 && !mgr.app_connected());
    CHECK_REFUSED(mgr.disconnect_app(), Code::closed);

    held::SpawnRequest req;
    req.argv = {self, "child", "exit", "0"};
    held::HeldInfo info;
    CHECK_REFUSED(mgr.spawn(req, info), Code::closed);  // no app connected

    held::Epoch ep = 0;
    CHECK_OK(mgr.begin_app(ep));
    CHECK(ep == 1 && mgr.app_connected());

    req.argv.clear();
    CHECK_REFUSED(mgr.spawn(req, info), Code::invalid);

    // Caller-provided handles must be closed cleanly if spawn validation refuses.
    Handle p1, p2;
    CHECK_OK(platform::local_pair(p1, p2));
    req.argv = {self, "child", "exit", "0"};
    req.channels.push_back({{}, "empty-fds", std::move(p1), std::move(p2)});
    CHECK_REFUSED(mgr.spawn(req, info), Code::invalid);

    CHECK_OK(platform::local_pair(p1, p2));
    req.channels.clear();
    req.channels.push_back({{0}, "half", std::move(p1), {}});
    CHECK_REFUSED(mgr.spawn(req, info), Code::invalid);

    req.channels.clear();
    req.channels.push_back({{0, 0}, "dup", {}, {}});
    CHECK_REFUSED(mgr.spawn(req, info), Code::invalid);

    req.channels.clear();
    req.environment = {"BAD_NO_EQUALS"};
    CHECK_REFUSED(mgr.spawn(req, info), Code::invalid);

    ExitStatus es;
    held::LendResult lr;
    CHECK_REFUSED(mgr.poll(999, info), Code::not_found);
    CHECK_REFUSED(mgr.lend(999, Handle(), lr), Code::invalid);
    Handle a, b;
    CHECK_OK(platform::local_pair(a, b));
    CHECK_REFUSED(mgr.lend(999, a, lr), Code::not_found);
    CHECK_REFUSED(mgr.reclaim(999), Code::not_found);
    CHECK_REFUSED(mgr.stop(999, es), Code::not_found);
    CHECK_REFUSED(mgr.retire(999), Code::not_found);
    CHECK_REFUSED(mgr.get(999, info), Code::not_found);
    CHECK_REFUSED(mgr.adopt({999, "tok", 0}, info), Code::not_found);
}

void spawn_env_marker_and_channel_eof() {
    phase("spawn_env_marker_and_channel_eof");
    MemoryTable table;
    held::Manager mgr;
    CHECK_OK(mgr.open(&table));
    held::Epoch ep = 0;
    CHECK_OK(mgr.begin_app(ep));

    // Even if inherit_environment is true and caller passes a spoofed NEXUS_CORE_HELD, core's token wins.
    held::SpawnRequest req;
    req.kind = "helper";
    req.argv = {self, "child", "env", held::held_env_name};
    req.inherit_environment = true;
    req.environment = {std::string(held::held_env_name) + "=spoofed", "EXTRA_HOLD_VAR=alpha"};
    req.channels.push_back({{1}, "stdout", {}, {}});
    held::HeldInfo info;
    CHECK_OK(mgr.spawn(req, info));
    CHECK(info.record.id == 1 && info.record.core_epoch == 1 && !info.record.token.empty());

    std::vector<Handle> handles;
    held::LendResult lr;
    lend_and_recv(mgr, info.record.id, handles, lr);
    CHECK(handles.size() == 1);
    // Child writes token and exits -> core closed child_end right after spawn, so stdout hits EOF cleanly.
    CHECK(read_until_eof(handles[0]) == info.record.token);
    handles.clear();

#if !defined(_WIN32)
    // Spoofed NEXUS_CORE_HELD in actual parent process environment must be stripped when inherit_environment = true.
    {
        const char* prev_env = std::getenv(held::held_env_name);
        const std::string saved_env = prev_env ? prev_env : "";
        const bool had_env = (prev_env != nullptr);
        CHECK(::setenv(held::held_env_name, "parent_spoofed_token", 1) == 0);
        held::SpawnRequest preq;
        preq.kind = "helper";
        preq.argv = {self, "child", "env", held::held_env_name};
        preq.inherit_environment = true;
        preq.channels.push_back({{1}, "stdout", {}, {}});
        held::HeldInfo pinfo;
        Status sp = mgr.spawn(preq, pinfo);
        if (had_env) ::setenv(held::held_env_name, saved_env.c_str(), 1);
        else ::unsetenv(held::held_env_name);
        CHECK_OK(sp);
        std::vector<Handle> ph;
        held::LendResult plr;
        lend_and_recv(mgr, pinfo.record.id, ph, plr);
        CHECK(ph.size() == 1);
        CHECK(read_until_eof(ph[0]) == pinfo.record.token);
    }
#endif

    // Also verify inherit_environment = false stamps NEXUS_CORE_HELD and passes custom var.
    held::SpawnRequest isolated;
    isolated.argv = {self, "child", "env", held::held_env_name};
    isolated.inherit_environment = false;
    isolated.environment = {"CUSTOM_KEY=beta"};
    isolated.channels.push_back({{1}, "stdout", {}, {}});
    held::HeldInfo info2;
    CHECK_OK(mgr.spawn(isolated, info2));
    CHECK(info2.record.token != info.record.token);
    lend_and_recv(mgr, info2.record.id, handles, lr);
    CHECK(read_until_eof(handles[0]) == info2.record.token);
    handles.clear();

    // Poll until exited, then retire cleans up all handles.
    for (held::HeldId id : {info.record.id, info2.record.id}) {
        held::HeldInfo cur;
        CHECK_OK(mgr.get(id, cur));
        while (cur.record.state == held::State::running) CHECK_OK(mgr.poll(id, cur));
        CHECK_OK(mgr.retire(id));
    }
}

void lend_reclaim_crash_and_swap() {
    phase("lend_reclaim_crash_and_swap");
    MemoryTable table;
    held::Manager mgr;
    CHECK_OK(mgr.open(&table));
    held::Epoch ep1 = 0;
    CHECK_OK(mgr.begin_app(ep1));

    held::SpawnRequest req;
    req.kind = "driver";
    req.argv = {self, "held-stdio-echo"};
    req.channels.push_back({{0}, "stdin", {}, {}});
    req.channels.push_back({{1}, "stdout", {}, {}});
    held::HeldInfo info;
    CHECK_OK(mgr.spawn(req, info));
    const held::HeldId id = info.record.id;

    // App-1 lends channels and talks to child.
    std::vector<Handle> app1;
    held::LendResult lr1;
    lend_and_recv(mgr, id, app1, lr1);
    CHECK(!lr1.exit_delivered && lr1.info.lent_epoch == ep1);
    CHECK_OK(platform::write_all(app1[0], "ping\n", 5));
    CHECK(read_line(app1[1]) == "ping");

    // Duplicate lend to the same epoch without reclaim must refuse (Code::busy).
    Handle dup_a, dup_b;
    CHECK_OK(platform::local_pair(dup_a, dup_b));
    held::LendResult dup_lr;
    CHECK_REFUSED(mgr.lend(id, dup_a, dup_lr), Code::busy);

    // Explicit reclaim lets the active app re-lend cleanly.
    CHECK_OK(mgr.reclaim(id));
    app1.clear();
    lend_and_recv(mgr, id, app1, lr1);
    CHECK_OK(platform::write_all(app1[0], "reclaimed\n", 10));
    CHECK(read_line(app1[1]) == "reclaimed");

    // Simulate App-1 crash: close all App-1 descriptors and disconnect. Held child MUST stay alive!
    app1.clear();
    CHECK_OK(mgr.disconnect_app());
    held::HeldInfo still;
    CHECK_OK(mgr.poll(id, still));
    CHECK(still.record.state == held::State::running && still.lent_epoch == 0);

    // App-2 connects (swap / restart), adopts with verified identity token, re-lends, and keeps talking!
    held::Epoch ep2 = 0;
    CHECK_OK(mgr.begin_app(ep2));
    CHECK(ep2 > ep1);
    held::HeldInfo adopted;
    CHECK_OK(mgr.adopt({id, info.record.token, info.record.pid}, adopted));
    CHECK(adopted.record.state == held::State::running);

    std::vector<Handle> app2;
    held::LendResult lr2;
    lend_and_recv(mgr, id, app2, lr2);
    CHECK(!lr2.exit_delivered && lr2.info.lent_epoch == ep2);
    CHECK_OK(platform::write_all(app2[0], "pong-after-swap\n", 16));
    CHECK(read_line(app2[1]) == "pong-after-swap");

    // Clean stop and retire.
    app2.clear();
    ExitStatus st;
    CHECK_OK(mgr.stop(id, st));
    CHECK(st.signaled);
    CHECK_OK(mgr.retire(id));
}

void dead_child_lend_surfaces_exit_and_residual_output() {
    phase("dead_child_lend_surfaces_exit_and_residual_output");
    platform::Listener notify;
    const std::string ep_name = endpoint("bye");
    CHECK_OK(platform::Listener::listen(ep_name, notify));

    MemoryTable table;
    held::Manager mgr;
    CHECK_OK(mgr.open(&table));
    held::Epoch ep1 = 0;
    CHECK_OK(mgr.begin_app(ep1));

    held::SpawnRequest req;
    req.kind = "pty";
    req.argv = {self, "held-bye", ep_name, "42"};
    req.channels.push_back({{1}, "stdout", {}, {}});
    held::HeldInfo info;
    CHECK_OK(mgr.spawn(req, info));

    // Wait for child to finish flushing "farewell\n" and closing its notify connection.
    Handle nconn;
    CHECK_OK(notify.accept(nconn));
    char dummy = 0;
    std::size_t got = 0;
    CHECK_OK(platform::read_some(nconn, &dummy, 1, got));
    CHECK(got == 0);
    nconn.reset();

    // App-2 swaps in after child termination; poll then lend delivers ExitStatus and residual output cleanly.
    held::Epoch ep2 = 0;
    CHECK_OK(mgr.begin_app(ep2));
    held::HeldInfo probe;
    CHECK_OK(mgr.get(info.record.id, probe));
    while (probe.record.state == held::State::running) CHECK_OK(mgr.poll(info.record.id, probe));
    std::vector<Handle> drained;
    held::LendResult lr;
    lend_and_recv(mgr, info.record.id, drained, lr);
    CHECK(lr.info.record.state == held::State::exited);
    CHECK(lr.exit_delivered);
    CHECK(lr.info.record.has_exit_status && !lr.info.record.exit_status.signaled && lr.info.record.exit_status.code == 42);
    CHECK(read_until_eof(drained[0]) == "farewell");
    drained.clear();

    // Already reaped: stop MUST refuse Code::closed without killing PID, preserving cached ExitStatus.
    ExitStatus st;
    CHECK_REFUSED(mgr.stop(info.record.id, st), Code::closed);
    CHECK(!st.signaled && st.code == 42);
    CHECK_OK(mgr.retire(info.record.id));
    CHECK_REFUSED(mgr.lend(info.record.id, Handle(), lr), Code::invalid);
    Handle a, b;
    CHECK_OK(platform::local_pair(a, b));
    CHECK_REFUSED(mgr.lend(info.record.id, a, lr), Code::closed);
}

void stop_twice_refused_and_retire_guards() {
    phase("stop_twice_refused_and_retire_guards");
    MemoryTable table;
    held::Manager mgr;
    CHECK_OK(mgr.open(&table));
    held::Epoch ep = 0;
    CHECK_OK(mgr.begin_app(ep));

    held::SpawnRequest req;
    req.argv = {self, "child", "sleep"};
    req.channels.push_back({{0}, "stdin", {}, {}});
    held::HeldInfo info;
    CHECK_OK(mgr.spawn(req, info));
    CHECK_REFUSED(mgr.retire(info.record.id), Code::busy);  // still running

    ExitStatus st;
    CHECK_OK(mgr.stop(info.record.id, st));
    CHECK(st.signaled);
    CHECK_REFUSED(mgr.stop(info.record.id, st), Code::closed);  // second kill/reap refused!
    CHECK(st.signaled);
    CHECK_OK(mgr.retire(info.record.id));
    CHECK_REFUSED(mgr.retire(info.record.id), Code::closed);
}

void restart_reconcile_rejects_stale_pid_and_checks_token() {
    phase("restart_reconcile_rejects_stale_pid_and_checks_token");
    MemoryTable table;
    held::Manager mgr1;
    CHECK_OK(mgr1.open(&table));
    held::Epoch ep1 = 0;
    CHECK_OK(mgr1.begin_app(ep1));

    held::SpawnRequest r1;
    r1.argv = {self, "child", "sleep"};
    r1.channels.push_back({{0}, "stdin", {}, {}});
    held::HeldInfo i1;
    CHECK_OK(mgr1.spawn(r1, i1));

    // Verify adopt refuses invalid / empty tokens and mismatched PIDs.
    held::HeldInfo out;
    CHECK_REFUSED(mgr1.adopt({i1.record.id, "", i1.record.pid}, out), Code::invalid);
    CHECK_REFUSED(mgr1.adopt({i1.record.id, "wrong-token", i1.record.pid}, out), Code::invalid);
    CHECK_REFUSED(mgr1.adopt({i1.record.id, i1.record.token, i1.record.pid + 1}, out), Code::invalid);
    CHECK_OK(mgr1.adopt({i1.record.id, i1.record.token, i1.record.pid}, out));

    // Also have a second already-exited child in coreEpoch 1.
    held::SpawnRequest r2;
    r2.argv = {self, "child", "sleep"};
    held::HeldInfo i2;
    CHECK_OK(mgr1.spawn(r2, i2));
    ExitStatus st2;
    CHECK_OK(mgr1.stop(i2.record.id, st2));

    // Take pre-crash snapshot where i1 is still State::running in persisted HeldTable, then tear down OS children.
    held::HeldSnapshot crash_snap = table.snap;
    CHECK_OK(mgr1.shutdown());

    MemoryTable table2;
    table2.snap = crash_snap;
    held::Manager mgr2;
    CHECK_OK(mgr2.open(&table2));
    CHECK(mgr2.core_epoch() == 2);
    held::Epoch ep2 = 0;
    CHECK_OK(mgr2.begin_app(ep2));

    // Running row 1 from core_epoch 1 MUST become State::lost (never adopted by stale PID!).
    held::HeldInfo lost1, ex2;
    CHECK_OK(mgr2.get(i1.record.id, lost1));
    CHECK(lost1.record.state == held::State::lost && !lost1.record.has_exit_status);
    CHECK_REFUSED(mgr2.adopt({i1.record.id, i1.record.token, i1.record.pid}, out), Code::closed);
    CHECK_REFUSED(mgr2.stop(i1.record.id, st2), Code::closed);
    Handle pa, pb;
    CHECK_OK(platform::local_pair(pa, pb));
    held::LendResult lr;
    CHECK_REFUSED(mgr2.lend(i1.record.id, pa, lr), Code::closed);
    CHECK_OK(mgr2.retire(i1.record.id));

    // Exited row 2 from core_epoch 1 retains cached ExitStatus, refuses adopt/lend/stop, retires cleanly.
    CHECK_OK(mgr2.get(i2.record.id, ex2));
    CHECK_REFUSED(mgr2.adopt({i2.record.id, i2.record.token, i2.record.pid}, out), Code::closed);
    CHECK(ex2.record.state == held::State::exited && ex2.record.has_exit_status && ex2.record.exit_status.signaled);
    CHECK_REFUSED(mgr2.stop(i2.record.id, st2), Code::closed);
    CHECK_REFUSED(mgr2.lend(i2.record.id, pa, lr), Code::closed);
    CHECK_OK(mgr2.retire(i2.record.id));
    CHECK(table2.snap.records.empty());
}

void open_q4_install_guard_inside_held_process() {
    phase("open_q4_install_guard_inside_held_process");
    const std::string root = fs::absolute("work/boot-root").string();
    const std::string exe1 = fs::absolute("work/core-1").string();
    const std::string exe2 = fs::absolute("work/core-2").string();
    {
        std::ofstream(exe1, std::ios::binary) << "core-image-1";
        std::ofstream(exe2, std::ios::binary) << "core-image-2";
    }

    // Outside held process tree: install succeeds.
    MemoryTable table;
    std::string id;
    CHECK_OK(held::install(root, exe1, id, &table));
    CHECK(!id.empty());

    // Simulate live running core launcher holding boot.lock.
    platform::Lock boot_lock;
    CHECK_OK(platform::Lock::try_acquire(root + "/boot.lock", boot_lock));

    held::Manager mgr;
    CHECK_OK(mgr.open(&table));
    held::Epoch ep = 0;
    CHECK_OK(mgr.begin_app(ep));

    // Case 1: Held child runs held::install with inherited NEXUS_CORE_HELD -> MUST refuse!
    platform::Listener notify;
    const std::string n1 = endpoint("inst1");
    CHECK_OK(platform::Listener::listen(n1, notify));
    held::SpawnRequest req;
    req.argv = {self, "held-install", n1, root, exe2};
    held::HeldInfo info;
    CHECK_OK(mgr.spawn(req, info));
    Handle conn;
    CHECK_OK(notify.accept(conn));
    char res = 0;
    std::size_t got = 0;
    CHECK_OK(platform::read_some(conn, &res, 1, got));
    CHECK(got == 1 && res == 'R');
    conn.reset();
    notify.close();
    while (info.record.state == held::State::running) CHECK_OK(mgr.poll(info.record.id, info));
    CHECK_OK(mgr.retire(info.record.id));

#if !defined(_WIN32)
    // Case 2 (POSIX): Held child strips environment cleanly (no NEXUS_CORE_HELD!), yet stays in its held PGID
    // while boot.lock is held -> origin check MUST STILL refuse using live held record PGID match!
    const std::string pid_file = fs::absolute("work/held-rec.txt").string();
    const std::string n2 = endpoint("inst2");
    CHECK_OK(platform::Listener::listen(n2, notify));
    held::SpawnRequest req2;
    req2.argv = {self, "held-install", n2, root, exe2, pid_file};
    held::HeldInfo info2;
    CHECK_OK(mgr.spawn(req2, info2));
    {
        std::ofstream out(pid_file);
        out << info2.record.id << " " << info2.record.core_epoch << " " << info2.record.pid << "\n";
    }
    Handle conn2;
    CHECK_OK(notify.accept(conn2));
    const char go = 'G';
    CHECK_OK(platform::write_all(conn2, &go, 1));
    res = 0;
    got = 0;
    CHECK_OK(platform::read_some(conn2, &res, 1, got));
    CHECK(got == 1 && res == 'R');
    conn2.reset();
    notify.close();
    while (info2.record.state == held::State::running) CHECK_OK(mgr.poll(info2.record.id, info2));
    CHECK_OK(mgr.retire(info2.record.id));
#endif
}

class FaultyHeldTable : public MemoryTable {
public:
    bool fail_upsert = false;
    bool fail_remove = false;
    Status upsert(const held::HeldRecord& record) override {
        if (fail_upsert) return Status{Code::os, 28, "ENOSPC"};
        return MemoryTable::upsert(record);
    }
    Status remove(held::HeldId id) override {
        if (fail_remove) return Status{Code::os, 28, "ENOSPC"};
        return MemoryTable::remove(id);
    }
};

void slice1_aurora_hardening_regressions() {
    phase("slice1_aurora_hardening_regressions");
    FaultyHeldTable table;
    held::Manager mgr;
    CHECK_OK(mgr.open(&table));
    held::Epoch ep = 0;
    CHECK_OK(mgr.begin_app(ep));

    // Instrument 3: CSPRNG fail-closed + failed spawn preserves caller ChannelSpec handles open & valid.
    Handle p0_r, p0_w;
    CHECK_OK(platform::local_pair(p0_r, p0_w));
    held::SpawnRequest bad_req;
    bad_req.argv = {self, "child", "sleep"};
    bad_req.channels.push_back({{1}, "out", std::move(p0_r), std::move(p0_w)});
    held::HeldTestAccess::set_csprng_fail(mgr, true);
    held::HeldInfo bad_info;
    CHECK_REFUSED(mgr.spawn(bad_req, bad_info), Code::os);
    held::HeldTestAccess::set_csprng_fail(mgr, false);
    CHECK(bad_req.channels[0].held_handle.valid() && bad_req.channels[0].child_handle.valid());
    CHECK(platform::handle_open(bad_req.channels[0].held_handle.get()));
    CHECK(platform::handle_open(bad_req.channels[0].child_handle.get()));

    // Also verify OS spawn failure (missing binary) preserves caller handles untouched and functional.
    bad_req.argv = {"/nonexistent/nexus_missing_held_binary"};
    CHECK(!mgr.spawn(bad_req, bad_info).ok());
    CHECK(platform::handle_open(bad_req.channels[0].held_handle.get()));
    CHECK(platform::handle_open(bad_req.channels[0].child_handle.get()));
    const char ping = 'Z';
    CHECK_OK(platform::write_all(bad_req.channels[0].child_handle, &ping, 1));
    char pong = 0;
    std::size_t got = 0;
    CHECK_OK(platform::read_some(bad_req.channels[0].held_handle, &pong, 1, got));
    CHECK(got == 1 && pong == 'Z');
    bad_req.channels.clear();

    // Instrument 1: 2-channel atomic preflight + mid-loop partial-send epoch taint (no fd#0 double-send on retry).
    Handle c0_r, c0_w, c1_r, c1_w;
    CHECK_OK(platform::local_pair(c0_r, c0_w));
    CHECK_OK(platform::local_pair(c1_r, c1_w));
    held::SpawnRequest two_req;
    two_req.argv = {self, "child", "sleep"};
    two_req.channels.push_back({{1}, "ch0", std::move(c0_r), std::move(c0_w)});
    two_req.channels.push_back({{2}, "ch1", std::move(c1_r), std::move(c1_w)});
    held::HeldInfo two_info;
    CHECK_OK(mgr.spawn(two_req, two_info));

    Handle s_conn, c_conn;
    CHECK_OK(platform::local_pair(s_conn, c_conn));

    // 1a) Closed channel #1 preflight fails BEFORE sending channel #0 (zero handles sent, lent_epoch stays 0).
    Handle saved_ch1 = held::HeldTestAccess::swap_channel_handle(mgr, two_info.record.id, 1, Handle{});
    held::LendResult lr;
    CHECK_REFUSED(mgr.lend(two_info.record.id, s_conn, lr), Code::closed);
    CHECK(lr.handles_sent == 0);
    Handle none;
    CHECK_REFUSED(platform::recv_handle_timeout(c_conn, none, 0), Code::busy);
    (void)held::HeldTestAccess::swap_channel_handle(mgr, two_info.record.id, 1, std::move(saved_ch1));

    // 1b) Mid-loop send failure after channel #0 was sent taints lent_epoch so blind retry refuses Code::busy!
    held::HeldTestAccess::set_fail_lend_at(mgr, 1);
    CHECK_REFUSED(mgr.lend(two_info.record.id, s_conn, lr), Code::os);
    held::HeldTestAccess::set_fail_lend_at(mgr, -1);
    CHECK(lr.handles_sent == 1);
    Handle got_fd0;
    CHECK_OK(platform::recv_handle(c_conn, got_fd0));
    got_fd0.reset();
    // Blind retry in the same app_epoch MUST refuse Code::busy without double-sending channel #0!
    held::LendResult lr_retry;
    CHECK_REFUSED(mgr.lend(two_info.record.id, s_conn, lr_retry), Code::busy);
    CHECK(lr_retry.handles_sent == 0);
    CHECK_REFUSED(platform::recv_handle_timeout(c_conn, none, 0), Code::busy);
    // Explicit reclaim clears partial epoch taint and allows full 2-handle lend.
    CHECK_OK(mgr.reclaim(two_info.record.id));
    CHECK_OK(mgr.lend(two_info.record.id, s_conn, lr));
    CHECK(lr.handles_sent == 2);
    Handle r0, r1;
    CHECK_OK(platform::recv_handle(c_conn, r0));
    CHECK_OK(platform::recv_handle(c_conn, r1));
    r0.reset();
    r1.reset();
    s_conn.reset();
    c_conn.reset();

    // Instrument 3b: Durable HeldTable failure on stop/retire does not lose in-memory entry prematurely.
    table.fail_upsert = true;
    ExitStatus st{};
    CHECK_REFUSED(mgr.stop(two_info.record.id, st), Code::os);
    table.fail_upsert = false;
    CHECK_OK(mgr.stop(two_info.record.id, st));
    table.fail_remove = true;
    CHECK_REFUSED(mgr.retire(two_info.record.id), Code::os);
    held::HeldInfo still_there;
    CHECK_OK(mgr.get(two_info.record.id, still_there));
    CHECK(still_there.record.state == held::State::exited);
    table.fail_remove = false;
    CHECK_OK(mgr.retire(two_info.record.id));

    // Instrument 2: Unreapable/D-state child hits bounded WNOHANG deadline, marks State::lost, and never hangs ~Manager.
    {
        held::Manager dmgr;
        CHECK_OK(dmgr.open(&table));
        dmgr.set_stop_timeouts_ms(10, 15);
        held::Epoch dep = 0;
        CHECK_OK(dmgr.begin_app(dep));
        held::SpawnRequest dreq;
        dreq.argv = {self, "child", "sleep"};
        held::HeldInfo dinfo;
        CHECK_OK(dmgr.spawn(dreq, dinfo));
        const std::int64_t raw_pid = dinfo.record.pid;
        held::HeldTestAccess::set_unreapable(dmgr, dinfo.record.id);
        const auto t0 = std::chrono::steady_clock::now();
        ExitStatus dst{};
        CHECK_REFUSED(dmgr.stop(dinfo.record.id, dst), Code::busy);
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK(elapsed_ms < 1500);
        held::HeldInfo after_lost;
        CHECK_OK(dmgr.get(dinfo.record.id, after_lost));
        CHECK(after_lost.record.state == held::State::lost);
        CHECK_OK(dmgr.retire(dinfo.record.id));
#if !defined(_WIN32)
        int wstatus = 0;
        (void)::waitpid(static_cast<pid_t>(raw_pid), &wstatus, 0);
#else
        (void)raw_pid;
#endif
    }

    // Instrument 3c: check_install_origin fails closed on unverified ancestry, open core fd, controlling session, env/lock.
    CHECK(!held::check_install_origin("", 100, nullptr, true, {}, 200, /*ancestry_verified=*/false).ok());
    CHECK(!held::check_install_origin("", 100, nullptr, false, {}, 0, /*ancestry_verified=*/true, 0, /*has_core_fd=*/true).ok());
    const std::string iroot = fs::absolute("work/slice1-inst-root").string();
    const std::string iexe = fs::absolute("work/slice1-core-exe").string();
    fs::create_directories(iroot);
    { std::ofstream(iexe, std::ios::binary) << "core-bin-slice1"; }
    {
        platform::Lock sup_lock;
        CHECK_OK(platform::Lock::try_acquire(iroot + "/supervisor.lock", sup_lock));
        std::string out_id;
        CHECK(!held::install(iroot, iexe, out_id, &table).ok());
    }
#if !defined(_WIN32)
    ::setenv("NEXUS_CORE_TEST_ORIGIN", "1", 1);
    {
        std::string out_id;
        CHECK(!held::install(iroot, iexe, out_id, &table).ok());
    }
    ::unsetenv("NEXUS_CORE_TEST_ORIGIN");
#endif
}

}  // namespace

void core_m6_open_kills_verified_orphan_spares_stranger_and_prunes_lost() {
    phase("core_m6_open_kills_verified_orphan_spares_stranger_and_prunes_lost");

    // 1. Pure unit checks for NUL-delimited NEXUS_CORE_HELD=<token> matching.
    {
        const char env1[] = "FOO=bar\0NEXUS_CORE_HELD=abc123\0BAZ=qux\0";
        CHECK(held::env_buffer_has_held_token(env1, sizeof(env1) - 1, "abc123"));
        CHECK(!held::env_buffer_has_held_token(env1, sizeof(env1) - 1, "abc12"));
        CHECK(!held::env_buffer_has_held_token(env1, sizeof(env1) - 1, "abc1234"));
        CHECK(!held::env_buffer_has_held_token(env1, sizeof(env1) - 1, ""));
        CHECK(!held::env_buffer_has_held_token(nullptr, 10, "abc123"));
        const char env2[] = "OTHER_NEXUS_CORE_HELD=abc123\0";
        CHECK(!held::env_buffer_has_held_token(env2, sizeof(env2) - 1, "abc123"));
    }

#if defined(__linux__) || defined(__APPLE__)
    // 2. Live crash-recovery test: verified orphan is killed on Manager::open(), stranger PID is spared,
    //    and prune_lost() removes all State::lost entries from the persisted table.
    platform::Process p_orphan, p_stranger;
    platform::SpawnOptions o1{};
    o1.argv = {self, "child", "sleep"};
    o1.inherit_environment = false;
    o1.environment = {"NEXUS_CORE_HELD=tok-orphan-a"};
    platform::SpawnOptions o2{};
    o2.argv = {self, "child", "sleep"};
    o2.inherit_environment = false;
    o2.environment = {"NEXUS_CORE_HELD=tok-stranger-b"};
    CHECK_OK(platform::Process::spawn(o1, p_orphan));
    CHECK_OK(platform::Process::spawn(o2, p_stranger));

    MemoryTable table;
    table.snap.last_core_epoch = 1;
    table.snap.next_id = 3;
    table.snap.records.push_back(held::HeldRecord{
        1, 1, "tok-orphan-a", p_orphan.pid(), "driver", {self, "child", "sleep"}, held::State::running, false, {}});
    table.snap.records.push_back(held::HeldRecord{
        2, 1, "tok-wrong-reused", p_stranger.pid(), "driver", {self, "child", "sleep"}, held::State::running, false, {}});

    held::Manager mgr;
    mgr.set_stop_timeouts_ms(50, 100);
    CHECK_OK(mgr.open(&table));
    CHECK(mgr.core_epoch() == 2);

    // Verified orphan (record 1) MUST be terminated by Manager::open().
    bool orphan_ended = false;
    ExitStatus orphan_st{};
    for (int i = 0; i < 200 && !orphan_ended; ++i) {
        CHECK_OK(p_orphan.poll(orphan_ended, orphan_st));
        if (!orphan_ended) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(orphan_ended);

    // Mismatched-token process (record 2, simulating PID reuse) MUST NOT be killed!
    bool stranger_ended = false;
    ExitStatus stranger_st{};
    CHECK_OK(p_stranger.poll(stranger_ended, stranger_st));
    CHECK(!stranger_ended);

    // Both records are State::lost; prune_lost() retires and removes both from the persisted table.
    held::HeldInfo hi1, hi2;
    CHECK_OK(mgr.get(1, hi1));
    CHECK_OK(mgr.get(2, hi2));
    CHECK(hi1.record.state == held::State::lost);
    CHECK(hi2.record.state == held::State::lost);
    CHECK_OK(mgr.prune_lost());
    CHECK(table.snap.records.empty());
    CHECK(mgr.list().empty());

    // Clean up the spared stranger process before descriptor leak check.
    CHECK_OK(p_stranger.kill_group());
    for (int i = 0; i < 200 && !stranger_ended; ++i) {
        CHECK_OK(p_stranger.poll(stranger_ended, stranger_st));
        if (!stranger_ended) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(stranger_ended);
    CHECK_OK(mgr.shutdown());

    // 3. Item 3 regression: verified orphan ignoring SIGTERM is terminated via SIGKILL (pidfd_send_signal).
    {
        platform::Listener ready_list;
        const std::string rep = endpoint("ignterm");
        CHECK_OK(platform::Listener::listen(rep, ready_list));
        platform::Process p_ign;
        platform::SpawnOptions o_ign{};
        o_ign.argv = {self, "held-ignore-term", rep};
        o_ign.inherit_environment = false;
        o_ign.environment = {"NEXUS_CORE_HELD=tok-ign-term"};
        CHECK_OK(platform::Process::spawn(o_ign, p_ign));
        Handle rc;
        CHECK_OK(ready_list.accept(rc));
        rc.reset();
        ready_list.close();

        MemoryTable t_ign;
        t_ign.snap.last_core_epoch = 1;
        t_ign.snap.next_id = 2;
        t_ign.snap.records.push_back(held::HeldRecord{
            1, 1, "tok-ign-term", p_ign.pid(), "driver", o_ign.argv, held::State::running, false, {}});
        held::Manager m_ign;
        m_ign.set_stop_timeouts_ms(15, 100);
        CHECK_OK(m_ign.open(&t_ign));
        bool ign_ended = false;
        ExitStatus ign_st{};
        for (int i = 0; i < 200 && !ign_ended; ++i) {
            CHECK_OK(p_ign.poll(ign_ended, ign_st));
            if (!ign_ended) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(ign_ended);
        CHECK_OK(m_ign.shutdown());
    }

    // 4. Item 2 regression: when group leader already died (getpgid(pid) == -1 / ESRCH), surviving
    //    token-verified group members are still killed while mismatched-token group members are spared.
    {
        const std::string c1_file = "work/leader_dead_c1.pid";
        const std::string c2_file = "work/leader_dead_c2.pid";
        platform::Process p_l1, p_l2;
        platform::SpawnOptions ol1{};
        ol1.argv = {self, "held-fork-stay", c1_file};
        ol1.inherit_environment = false;
        ol1.environment = {"NEXUS_CORE_HELD=tok-dead-leader-1"};
        platform::SpawnOptions ol2{};
        ol2.argv = {self, "held-fork-stay", c2_file};
        ol2.inherit_environment = false;
        ol2.environment = {"NEXUS_CORE_HELD=tok-dead-stranger-2"};
        CHECK_OK(platform::Process::spawn(ol1, p_l1));
        CHECK_OK(platform::Process::spawn(ol2, p_l2));
        const std::int64_t l1_pid = p_l1.pid();
        const std::int64_t l2_pid = p_l2.pid();
        ExitStatus lst1{}, lst2{};
        CHECK_OK(p_l1.wait(lst1));
        CHECK_OK(p_l2.wait(lst2));
        CHECK(::getpgid(static_cast<pid_t>(l1_pid)) < 0 && errno == ESRCH);
        CHECK(::getpgid(static_cast<pid_t>(l2_pid)) < 0 && errno == ESRCH);

        long c1_raw = 0, c2_raw = 0;
        { std::ifstream in1(c1_file); in1 >> c1_raw; }
        { std::ifstream in2(c2_file); in2 >> c2_raw; }
        CHECK(c1_raw > 1 && c2_raw > 1);
        const pid_t c1_pid = static_cast<pid_t>(c1_raw);
        const pid_t c2_pid = static_cast<pid_t>(c2_raw);
        CHECK(::kill(c1_pid, 0) == 0);
        CHECK(::kill(c2_pid, 0) == 0);

        MemoryTable t_ld;
        t_ld.snap.last_core_epoch = 1;
        t_ld.snap.next_id = 3;
        t_ld.snap.records.push_back(held::HeldRecord{
            1, 1, "tok-dead-leader-1", l1_pid, "driver", ol1.argv, held::State::running, false, {}});
        t_ld.snap.records.push_back(held::HeldRecord{
            2, 1, "tok-wrong-leader-2", l2_pid, "driver", ol2.argv, held::State::running, false, {}});
        held::Manager m_ld;
        m_ld.set_stop_timeouts_ms(20, 100);
        CHECK_OK(m_ld.open(&t_ld));

        bool c1_gone = false;
        for (int i = 0; i < 200 && !c1_gone; ++i) {
            if (::kill(c1_pid, 0) != 0 && errno == ESRCH) c1_gone = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(c1_gone);
        // Stranger surviving group member MUST still be spared.
        CHECK(::kill(c2_pid, 0) == 0);
        (void)::kill(c2_pid, SIGKILL);
        for (int i = 0; i < 200; ++i) {
            if (::kill(c2_pid, 0) != 0 && errno == ESRCH) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK_OK(m_ld.shutdown());
    }
#endif
}

int main(int argc, char** argv) {
    int ch = children::run(argc, argv);
    if (ch >= 0) return ch;
    int echo = run_held_echo(argc, argv);
    if (echo >= 0) return echo;
    int hc = run_held_child(argc, argv);
    if (hc >= 0) return hc;

    CHECK_OK(platform::self_path(self));
    fs::remove_all("work");
    fs::create_directories("work");
#if !defined(_WIN32)
    const int before = open_descriptors();
#endif
    unit_checks_and_refusals();
    spawn_env_marker_and_channel_eof();
    lend_reclaim_crash_and_swap();
    dead_child_lend_surfaces_exit_and_residual_output();
    stop_twice_refused_and_retire_guards();
    restart_reconcile_rejects_stale_pid_and_checks_token();
    core_m6_open_kills_verified_orphan_spares_stranger_and_prunes_lost();
    open_q4_install_guard_inside_held_process();
    slice1_aurora_hardening_regressions();
    {
        // Regression (#1297 item 3): if delivering the exited notice fails during lend_via,
        // exit_delivered MUST remain false and lend_via must return the error; the next app
        // epoch can then receive both the handles and the exited notice cleanly.
        MemoryTable tbl;
        held::Manager mgr;
        CHECK_OK(mgr.open(&tbl));
        held::Epoch ep1 = 0;
        CHECK_OK(mgr.begin_app(ep1));
        platform::Listener nlist;
        const std::string nep = endpoint("exfail");
        CHECK_OK(platform::Listener::listen(nep, nlist));
        held::SpawnRequest req;
        req.kind = "exiter";
        req.argv = {self, "held-bye", nep, "7"};
        req.channels.push_back({{1}, "stdout", {}, {}});
        held::HeldInfo hi{};
        CHECK_OK(mgr.spawn(req, hi));
        Handle nconn;
        CHECK_OK(nlist.accept(nconn));
        char dummy = 0;
        std::size_t got = 0;
        (void)platform::read_some(nconn, &dummy, 1, got);
        nconn.reset();
        nlist.close();
        const held::HeldId hid = hi.record.id;
        for (int tries = 0; tries < 200; ++tries) {
            CHECK_OK(mgr.poll(hid, hi));
            if (hi.record.state == held::State::exited) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(hi.record.state == held::State::exited);

        held::LendResult lr{};
        auto ok_send = [](std::size_t, platform::native_handle) { return Status{}; };
        auto fail_exit = [](const held::HeldInfo&) { return Status{Code::os, 0, "simulated broken pipe"}; };
        Status fs_err = mgr.lend_via(hid, ok_send, lr, fail_exit);
        CHECK(!fs_err.ok());
        CHECK(!lr.exit_delivered);
        CHECK_OK(mgr.get(hid, hi));
        CHECK(!hi.exit_delivered);

        held::Epoch ep2 = 0;
        CHECK_OK(mgr.begin_app(ep2));
        bool notified = false;
        auto ok_exit = [&](const held::HeldInfo& info) {
            notified = (info.record.id == hid && info.record.state == held::State::exited);
            return Status{};
        };
        CHECK_OK(mgr.lend_via(hid, ok_send, lr, ok_exit));
        CHECK(notified);
        CHECK(lr.exit_delivered);
        CHECK_OK(mgr.get(hid, hi));
        CHECK(hi.exit_delivered);

        // Regression (#1297): if poll_held() already delivered exited in epoch E (via mark_exit_delivered),
        // a later direct lend_via in the SAME epoch E must lend handles and send NO second exited notice;
        // the next epoch E+1 still receives exited once.
        held::Epoch ep3 = 0;
        CHECK_OK(mgr.begin_app(ep3));
        CHECK_OK(mgr.mark_exit_delivered(hid));
        int exit_sends = 0;
        auto count_exit = [&](const held::HeldInfo&) {
            ++exit_sends;
            return Status{};
        };
        CHECK_OK(mgr.lend_via(hid, ok_send, lr, count_exit));
        CHECK(lr.handles_sent == 1u);
        CHECK(lr.exit_delivered);
        CHECK(exit_sends == 0);

        held::Epoch ep4 = 0;
        CHECK_OK(mgr.begin_app(ep4));
        CHECK_OK(mgr.lend_via(hid, ok_send, lr, count_exit));
        CHECK(lr.handles_sent == 1u);
        CHECK(lr.exit_delivered);
        CHECK(exit_sends == 1);
        CHECK_OK(mgr.shutdown());
    }
#if !defined(_WIN32)
    CHECK(open_descriptors() == before);
#endif
    fs::remove_all("work");
    return check::finish("core_held_test");
}
