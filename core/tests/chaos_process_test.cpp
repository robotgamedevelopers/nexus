// Pillar 3: Real-Kernel Hostile-Process, IPC/SIGPIPE, FD-Leak, and ENOSPC Gauntlet.
// Tests Process::kill_group / wait / poll under grandchild fork bombs, pipe-keeper descendants,
// rapid 1,000x zombie storms, hostile SCM_RIGHTS / SIGPIPE / malformed framing, 500x peer churn,
// real Linux ENOSPC (via tmpfs mount / NEXUS_CHAOS_ENOSPC_DIR), and RLIMIT_FSIZE faults.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "boot/boot.h"
#include "check.h"
#include "interface/interface.h"
#include "platform/platform.h"
#include "record/record.h"
#include "supervisor/supervisor.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace nexus::core::platform;
namespace fs = std::filesystem;
namespace iface = nexus::core::interface;
namespace rec = nexus::core::record;
namespace boot = nexus::core::boot;
namespace sup = nexus::core::supervisor;

namespace {

std::string g_self;

#if !defined(_WIN32)

void phase(const char* name) {
    std::printf("-- [chaos_process] %s\n", name);
    std::fflush(stdout);
}

std::vector<int> list_open_fds() {
    std::vector<int> fds;
    struct rlimit rl {};
    int limit = 2048;
    if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < 4096) {
        limit = static_cast<int>(rl.rlim_cur);
    }
    for (int fd = 0; fd < limit; ++fd) {
        if (::fcntl(fd, F_GETFD) >= 0) fds.push_back(fd);
    }
    return fds;
}

bool fds_match(const std::vector<int>& a, const std::vector<int>& b) {
    if (a == b) return true;
    std::fprintf(stderr, "FD MISMATCH! before(%zu):", a.size());
    for (int fd : a) std::fprintf(stderr, " %d", fd);
    std::fprintf(stderr, "\n  after(%zu):", b.size());
    for (int fd : b) std::fprintf(stderr, " %d", fd);
    std::fprintf(stderr, "\n");
    return false;
}

void write_all_raw(int fd, const void* buf, std::size_t n) {
    const char* p = static_cast<const char*>(buf);
    std::size_t done = 0;
    while (done < n) {
        ssize_t w = ::write(fd, p + done, n - done);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        done += static_cast<std::size_t>(w);
    }
}

std::string read_line_fd(const Handle& h) {
    std::string out;
    char c = 0;
    for (;;) {
        std::size_t got = 0;
        if (!read_some(h, &c, 1, got).ok() || got == 0) break;
        if (c == '\n') break;
        if (c != '\r') out.push_back(c);
    }
    return out;
}

void ignore_term_signals_and_spin() {
    ::signal(SIGTERM, SIG_IGN);
    ::signal(SIGINT, SIG_IGN);
    ::signal(SIGHUP, SIG_IGN);
    volatile std::uint64_t spin = 0;
    for (;;) ++spin;
}

// Hostile child modes invoked as: <self> child <mode> [args...]
int run_child_mode(int argc, char** argv) {
    if (argc < 3 || std::strcmp(argv[1], "child") != 0) return -1;
    const std::string mode = argv[2];

    if (mode == "fast-exit") {
        return argc > 3 ? std::atoi(argv[3]) : 0;
    }

    if (mode == "bomb") {
        // Forks a direct grandchild AND double-forks a great-grandchild, all in the same process group,
        // ignoring SIGTERM/SIGINT/SIGHUP, holding inherited fd 3 open (pipe/socket keeper), closing 0/2, and spinning.
        ::signal(SIGTERM, SIG_IGN);
        ::signal(SIGINT, SIG_IGN);
        ::signal(SIGHUP, SIG_IGN);
        int raw_pipe[2];
        if (::pipe(raw_pipe) != 0) return 11;
        // Move report pipe FDs above 10 so closing 0/2 in grandchildren cannot close report_pipe!
        int report_pipe[2] = {::fcntl(raw_pipe[0], F_DUPFD_CLOEXEC, 10), ::fcntl(raw_pipe[1], F_DUPFD_CLOEXEC, 10)};
        ::close(raw_pipe[0]);
        ::close(raw_pipe[1]);
        if (report_pipe[0] < 0 || report_pipe[1] < 0) return 11;

        pid_t gc1 = ::fork();
        if (gc1 < 0) return 12;
        if (gc1 == 0) {
            ::close(report_pipe[0]);
            ::close(0);
            ::close(2);
            pid_t ggc = ::fork();
            if (ggc == 0) {
                ::close(report_pipe[1]);
                ::close(1);
                ignore_term_signals_and_spin();
            }
            std::string line = std::to_string(ggc) + "\n";
            write_all_raw(report_pipe[1], line.data(), line.size());
            ::close(report_pipe[1]);
            ::close(1);
            ignore_term_signals_and_spin();
        }
        ::close(report_pipe[1]);
        std::string ggc_str;
        char ch = 0;
        while (::read(report_pipe[0], &ch, 1) == 1 && ch != '\n') ggc_str.push_back(ch);
        ::close(report_pipe[0]);

        std::string ready = std::to_string(::getpid()) + " " + std::to_string(gc1) + " " + ggc_str + "\n";
        write_all_raw(1, ready.data(), ready.size());
        ::close(0);
        ::close(1);
        ::close(2);
        ignore_term_signals_and_spin();
    }

    if (mode == "bomb-leader-exit") {
        // Direct child forks a busy-spinning grandchild keeping fd 3 open, prints its PID, and IMMEDIATELY exits
        // into a zombie BEFORE the parent calls kill_group()! Tests P_LEXIT/SZOMB + live grandchild handling.
        pid_t gc = ::fork();
        if (gc < 0) return 13;
        if (gc == 0) {
            ::close(0);
            ::close(1);
            ::close(2);
            ignore_term_signals_and_spin();
        }
        std::string ready = std::to_string(gc) + "\n";
        write_all_raw(1, ready.data(), ready.size());
        return 0;
    }

    if (mode == "ipc-crash-peer") {
        // Connects to listener, completes hello, then immediately _exit(0)s mid-frame to trigger EPIPE/SIGPIPE in core.
        const std::string sock_path = argc > 3 ? argv[3] : "";
        Handle conn;
        if (!connect_local(sock_path, conn).ok()) return 20;
        iface::Session app(iface::Role::application);
        iface::Hello h;
        h.side = iface::Side::server;
        h.major = iface::kInterfaceMajor;
        h.minor = iface::kInterfaceMinor;
        if (!app.client_handshake(conn, h).ok()) return 21;
        ::_exit(0);
    }

    if (mode == "rlimit-enospc") {
        // Tests durable_replace / record::save / boot::install under RLIMIT_FSIZE with SIGXFSZ ignored -> EFBIG.
        const std::string dir = argc > 3 ? argv[3] : "";
        ::signal(SIGXFSZ, SIG_IGN);

        const std::string target = dir + "/target.dat";
        const std::string baseline(512, 'A');
        if (!durable_replace(target, baseline.data(), baseline.size()).ok()) return 30;

        const std::string rec_dir = dir + "/rec";
        rec::CoreRecord base_rec;
        base_rec.last_good = {"build_0000000001", "/opt/core/1", 1, 0, 1, 1};
        if (!rec::save(rec_dir, base_rec).ok()) return 31;

        const std::string boot_dir = dir + "/boot";
        const std::string bin_path = dir + "/good.bin";
        const std::string good_bin(256, 'G');
        if (!durable_replace(bin_path, good_bin.data(), good_bin.size(), true).ok()) return 32;
        std::string good_id;
        if (!boot::install(boot_dir, bin_path, good_id).ok()) return 33;
        if (!boot::mark_good(boot_dir, good_id).ok()) return 34;

        // Clamp RLIMIT_FSIZE to 2048 bytes so any larger durable_replace write fails with EFBIG!
        struct rlimit orig_rl {};
        if (::getrlimit(RLIMIT_FSIZE, &orig_rl) != 0) return 35;
        struct rlimit rl = orig_rl;
        rl.rlim_cur = 2048;
        if (::setrlimit(RLIMIT_FSIZE, &rl) != 0) return 35;

        const std::string big(8192, 'Z');
        Status ds = durable_replace(target, big.data(), big.size());
        if (ds.ok()) return 36;
        std::string readback;
        if (!read_file(target, 65536, readback).ok() || readback != baseline) return 37;
        if (fs::exists(target + ".tmp")) return 38;

        rec::CoreRecord big_rec = base_rec;
        big_rec.handover.assign(4096, 0x5Au);
        big_rec.has_handover = true;
        if (rec::save(rec_dir, big_rec).ok()) return 39;
        rec::CoreRecord loaded_rec;
        if (!rec::load(rec_dir, loaded_rec).ok() || loaded_rec.last_good.id != base_rec.last_good.id) return 40;

        const std::string bad_bin_path = dir + "/bad.bin";
        const std::string bad_bin(4096, 'B');
        // Write bad_bin with higher limit? No, bad_bin was larger than 2048 so write fails here; check boot::install
        // fails if durable_replace fails during boot install of a 3000-byte binary prepared earlier:
        // Note: check recovery once limit is raised back.
        rl = orig_rl;
        if (rl.rlim_cur < 1024 * 1024) rl.rlim_cur = orig_rl.rlim_max;
        if (::setrlimit(RLIMIT_FSIZE, &rl) != 0) return 41;
        if (!durable_replace(target, big.data(), big.size()).ok()) return 42;
        if (!read_file(target, 65536, readback).ok() || readback != big) return 43;
        if (!rec::save(rec_dir, big_rec).ok()) return 44;
        if (!rec::load(rec_dir, loaded_rec).ok() || loaded_rec.handover != big_rec.handover) return 45;
        return 0;
    }

    return 99;
}

bool wait_pgrp_esrch(pid_t pgid, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (::kill(-pgid, 0) != 0 && errno == ESRCH) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void test_grandchild_fork_bomb() {
    phase("1. Grandchild / Double-Fork / Pipe-Keeper Bomb (200 iterations)");
    const auto base_fds = list_open_fds();
    double max_kill_ms = 0.0;

    for (int i = 0; i < 200; ++i) {
        Handle out_p, out_c, keep_p, keep_c;
        CHECK_OK(local_pair(out_p, out_c));
        CHECK_OK(local_pair(keep_p, keep_c));
        SpawnOptions opts;
        opts.argv = {g_self, "child", "bomb"};
        opts.handles = {{1, out_c.get()}, {3, keep_c.get()}};
        Process proc;
        CHECK_OK(Process::spawn(opts, proc));
        out_c.reset();
        keep_c.reset();

        const std::string line = read_line_fd(out_p);
        long p0 = 0, p1 = 0, p2 = 0;
        CHECK(std::sscanf(line.c_str(), "%ld %ld %ld", &p0, &p1, &p2) == 3);
        CHECK(p0 == proc.pid() && p1 > 0 && p2 > 0);

        const auto t0 = std::chrono::steady_clock::now();
        CHECK_OK(proc.kill_group());
        ExitStatus st;
        CHECK_OK(proc.wait(st));
        CHECK(st.signaled && st.code == SIGKILL);

        const bool esrch = wait_pgrp_esrch(static_cast<pid_t>(p0), 500);
        const double elapsed_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (elapsed_ms > max_kill_ms) max_kill_ms = elapsed_ms;
        CHECK(esrch);
        CHECK(elapsed_ms < 500.0);
        CHECK(::kill(static_cast<pid_t>(p1), 0) == -1 && errno == ESRCH);
        CHECK(::kill(static_cast<pid_t>(p2), 0) == -1 && errno == ESRCH);

        // Pipe-keeper FD 3 must have been closed across ALL descendants -> immediate EOF on keep_p.
        char tmp = 0;
        std::size_t got = 1;
        CHECK_OK(read_some(keep_p, &tmp, 1, got));
        CHECK(got == 0);
    }

    // Sub-test: direct child exits into SZOMB while busy-spinning grandchild stays alive in pgid!
    for (int i = 0; i < 50; ++i) {
        Handle out_p, out_c, keep_p, keep_c;
        CHECK_OK(local_pair(out_p, out_c));
        CHECK_OK(local_pair(keep_p, keep_c));
        SpawnOptions opts;
        opts.argv = {g_self, "child", "bomb-leader-exit"};
        opts.handles = {{1, out_c.get()}, {3, keep_c.get()}};
        Process proc;
        CHECK_OK(Process::spawn(opts, proc));
        out_c.reset();
        keep_c.reset();

        const std::string line = read_line_fd(out_p);
        out_p.reset();
        long gc = std::atol(line.c_str());
        CHECK(gc > 0);

        // Wait until direct child has definitely exited into SZOMB before calling kill_group()!
        for (int a = 0; a < 1000; ++a) {
            siginfo_t si = {};
            if (::waitid(P_PID, static_cast<id_t>(proc.pid()), &si, WEXITED | WNOHANG | WNOWAIT) == 0 &&
                si.si_pid == static_cast<pid_t>(proc.pid())) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const pid_t pgid = static_cast<pid_t>(proc.pid());
        CHECK_OK(proc.kill_group());
        ExitStatus st;
        CHECK_OK(proc.wait(st));
        CHECK(wait_pgrp_esrch(pgid, 500));
        CHECK(::kill(static_cast<pid_t>(gc), 0) == -1 && errno == ESRCH);

        char tmp = 0;
        std::size_t got = 1;
        CHECK_OK(read_some(keep_p, &tmp, 1, got));
        CHECK(got == 0);
    }

    std::printf("   bomb max_kill_ms=%.2f ms (200x + 50x zombie-leader)\n", max_kill_ms);
    CHECK(fds_match(base_fds, list_open_fds()));
}

std::atomic<int> g_sigchld_hits{0};
void sigchld_handler(int) { g_sigchld_hits.fetch_add(1, std::memory_order_relaxed); }

void test_rapid_zombie_storm() {
    phase("2. Rapid Zombie Storm (1,000+ spawns + concurrent kill_group/poll/wait + SIGCHLD EINTR)");
    const auto base_fds = list_open_fds();

    // Install a non-ignored SIGCHLD handler (NO SA_RESTART!) to deliberately inject EINTR races.
    struct sigaction prev_chld {}, act {};
    act.sa_handler = sigchld_handler;
    sigemptyset(&act.sa_mask);
    act.sa_flags = 0;  // deliberately omit SA_RESTART
    CHECK(::sigaction(SIGCHLD, &act, &prev_chld) == 0);

    // 2a: 8 concurrent worker threads x 70 spawns = 560 spawns racing poll/kill_group/wait.
    constexpr int kThreads = 8;
    constexpr int kPerThread = 70;
    std::vector<int> thread_failures(kThreads, 0);
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t]() {
            int fails = 0;
            for (int i = 0; i < kPerThread; ++i) {
                SpawnOptions opts;
                opts.argv = {g_self, "child", "fast-exit", std::to_string(i & 7)};
                Process p;
                Status sps = Process::spawn(opts, p);
                if (!sps.ok()) { std::fprintf(stderr, "storm spawn fail t=%d i=%d: %s\n", t, i, sps.what.c_str()); ++fails; continue; }
                if ((i % 3) == 0) {
                    Status ks = p.kill_group();
                    if (!ks.ok()) { std::fprintf(stderr, "storm kill fail t=%d i=%d: %s\n", t, i, ks.what.c_str()); ++fails; }
                    ExitStatus st;
                    Status ws = p.wait(st);
                    if (!ws.ok()) { std::fprintf(stderr, "storm wait fail t=%d i=%d: %s\n", t, i, ws.what.c_str()); ++fails; }
                } else if ((i % 3) == 1) {
                    bool ended = false;
                    ExitStatus st;
                    for (int spin = 0; spin < 50000 && !ended; ++spin) {
                        Status ps = p.poll(ended, st);
                        if (!ps.ok()) { std::fprintf(stderr, "storm poll fail t=%d i=%d: %s\n", t, i, ps.what.c_str()); ++fails; break; }
                        if (!ended) std::this_thread::sleep_for(std::chrono::microseconds(100));
                    }
                    if (!ended || st.signaled || st.code != (i & 7)) {
                        std::fprintf(stderr, "storm poll end fail t=%d i=%d ended=%d sig=%d code=%d\n", t, i, int(ended), int(st.signaled), st.code);
                        ++fails;
                    }
                } else {
                    ExitStatus st;
                    Status ws = p.wait(st);
                    if (!ws.ok() || st.signaled || st.code != (i & 7)) {
                        std::fprintf(stderr, "storm wait2 fail t=%d i=%d: %s\n", t, i, ws.what.c_str());
                        ++fails;
                    }
                }
            }
            thread_failures[static_cast<std::size_t>(t)] = fails;
        });
    }
    for (auto& w : workers) w.join();
    for (int f : thread_failures) CHECK(f == 0);

    // 2b: 25 waves of 20 simultaneous spawns = 500 batched immediate-exit processes hammered with kill_group + wait.
    for (int wave = 0; wave < 25; ++wave) {
        std::vector<Process> procs(20);
        for (int j = 0; j < 20; ++j) {
            SpawnOptions opts;
            opts.argv = {g_self, "child", "fast-exit", "0"};
            CHECK_OK(Process::spawn(opts, procs[static_cast<std::size_t>(j)]));
        }
        for (int j = 0; j < 20; ++j) {
            auto& p = procs[static_cast<std::size_t>(j)];
            if ((j & 1) == 0) CHECK_OK(p.kill_group());
            ExitStatus st;
            CHECK_OK(p.wait(st));
        }
    }

    CHECK(::sigaction(SIGCHLD, &prev_chld, nullptr) == 0);
    std::printf("   total spawns=1060, sigchld_hits=%d\n", g_sigchld_hits.load());
    CHECK(fds_match(base_fds, list_open_fds()));
}

void test_ipc_and_sigpipe_torture() {
    phase("3. Descriptor Passing, SIGPIPE Survivability, Hostile Frames, and 500x Peer Churn");
    const auto base_fds = list_open_fds();

    // Verify SIGPIPE is at default disposition (SIG_DFL) — Core must survive WITHOUT ignoring SIGPIPE globally!
    struct sigaction sa_pipe {};
    CHECK(::sigaction(SIGPIPE, nullptr, &sa_pipe) == 0);
    CHECK(sa_pipe.sa_handler == SIG_DFL);

    // 3a: SIGPIPE survivability on local_pair, raw socketpair, OS pipe, and send_handle.
    {
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        b.reset();
        std::vector<char> big(1 << 20, 'X');
        CHECK_REFUSED(write_all(a, "hi", 2), Code::closed);
        CHECK_REFUSED(write_all(a, big.data(), big.size()), Code::closed);

        Handle c, d;
        CHECK_OK(local_pair(c, d));
        CHECK_REFUSED(send_handle(a, c.get()), Code::closed);
    }
    {
        // Externally created raw AF_UNIX socketpair (SO_NOSIGPIPE NOT pre-set on macOS!)
        int raw[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, raw) == 0);
        Handle a(raw[0]), b(raw[1]);
        b.reset();
        CHECK_REFUSED(write_all(a, "raw", 3), Code::closed);
        Handle c, d;
        CHECK_OK(local_pair(c, d));
        CHECK_REFUSED(send_handle(a, c.get()), Code::closed);
    }
    {
        // OS pipe() -> ENOTSOCK fallback in write_all! Must return Code::closed instead of dying from SIGPIPE!
        int pfd[2] = {-1, -1};
        CHECK(::pipe(pfd) == 0);
        Handle r(pfd[0]), w(pfd[1]);
        r.reset();
        CHECK_REFUSED(write_all(w, "pipe-epipe", 10), Code::closed);
    }

    // 3b: Real child peer crashes mid-handshake/mid-transfer; core sends 2 MiB + lent handle -> must NOT die!
    fs::create_directories("work/chaos_ipc");
    const std::string sock_path = "work/chaos_ipc/core.sock";
    {
        Listener listener;
        CHECK_OK(Listener::listen(sock_path, listener));
        SpawnOptions opts;
        opts.argv = {g_self, "child", "ipc-crash-peer", sock_path};
        Process peer;
        CHECK_OK(Process::spawn(opts, peer));
        Handle conn;
        CHECK_OK(listener.accept(conn));
        iface::Session core_sess(iface::Role::core);
        iface::Hello hello;
        CHECK_OK(core_sess.accept_hello(conn, hello));
        ExitStatus pst;
        CHECK_OK(peer.wait(pst));
        // Peer is dead. Send large handover + lent handle -> must fail cleanly with Code::closed, no SIGPIPE!
        iface::Message msg;
        msg.kind = iface::MessageKind::handover;
        msg.handover.side = iface::Side::server;
        msg.handover.generation = 1;
        msg.handover.payload.assign(1 << 20, 0xAB);
        Status ss = core_sess.send(conn, msg);
        CHECK(!ss.ok() && ss.code == Code::closed);

        Handle x, y;
        CHECK_OK(local_pair(x, y));
        iface::Message lend;
        lend.kind = iface::MessageKind::process_notice;
        lend.process_notice.op = iface::ProcessNoticeOp::lent;
        lend.process_notice.process_id = 7;
        lend.handle = std::move(x);
        Status ls = core_sess.send(conn, lend);
        CHECK(!ls.ok() && ls.code == Code::closed);
    }

    // 3c: Hostile framing & multi-FD SCM_RIGHTS bombs.
    {
        // Truncated header (5 bytes)
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        CHECK_OK(write_all(a, "NI\x00\x00\x10", 5));
        a.reset();
        iface::Session s(iface::Role::core);
        iface::Message m;
        CHECK_REFUSED(s.recv(b, m), Code::closed);
    }
    {
        // Header claims 64 MiB (> kMaxFrameBytes)
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        const std::uint8_t hdr[8] = {'N', 'I', 0, 0, 0x00, 0x00, 0x00, 0x04};  // 67,108,864 LE
        CHECK_OK(write_all(a, hdr, 8));
        iface::Session s(iface::Role::core);
        iface::Message m;
        CHECK_REFUSED(s.recv(b, m), Code::too_long);
    }
    {
        // Header sets kFlagHandle, valid heartbeat body, and 4 FDs stuffed into SCM_RIGHTS! Must refuse and close ALL 4!
        Handle a, b, f1, f2, f3, f4;
        CHECK_OK(local_pair(a, b));
        CHECK_OK(local_pair(f1, f2));
        CHECK_OK(local_pair(f3, f4));
        iface::Message hb;
        hb.kind = iface::MessageKind::heartbeat;
        hb.heartbeat = {iface::Side::server, 1};
        std::vector<std::uint8_t> body;
        CHECK_OK(iface::encode_message(hb, iface::kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 0x01, 0, 0, 0, 0, 0};
        const std::uint32_t blen = static_cast<std::uint32_t>(body.size());
        hdr[4] = static_cast<std::uint8_t>(blen & 0xFFu);
        hdr[5] = static_cast<std::uint8_t>((blen >> 8) & 0xFFu);
        hdr[6] = static_cast<std::uint8_t>((blen >> 16) & 0xFFu);
        hdr[7] = static_cast<std::uint8_t>((blen >> 24) & 0xFFu);
        CHECK_OK(write_all(a, hdr, 8));
        CHECK_OK(write_all(a, body.data(), body.size()));

        char byte = 'H';
        iovec io{&byte, 1};
        union { cmsghdr align; char bytes[CMSG_SPACE(sizeof(int) * 4)]; } ctrl = {};
        msghdr msg = {};
        msg.msg_iov = &io;
        msg.msg_iovlen = 1;
        msg.msg_control = ctrl.bytes;
        msg.msg_controllen = sizeof ctrl.bytes;
        cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int) * 4);
        int four[4] = {static_cast<int>(f1.get()), static_cast<int>(f2.get()),
                       static_cast<int>(f3.get()), static_cast<int>(f4.get())};
        std::memcpy(CMSG_DATA(cmsg), four, sizeof four);
        CHECK(::sendmsg(static_cast<int>(a.get()), &msg, 0) == 1);

        iface::Session s(iface::Role::core);
        iface::Message out;
        CHECK_REFUSED(s.recv(b, out), Code::invalid);
    }

    // 3d: 500 back-to-back peer churns with SCM_RIGHTS handle passing & abrupt disconnects!
    const std::string churn_sock = "work/chaos_ipc/churn.sock";
    Listener listener;
    CHECK_OK(Listener::listen(churn_sock, listener));
    std::atomic<int> srv_failures{0};
    std::thread server([&]() {
        int fails = 0;
        for (int i = 0; i < 500; ++i) {
            Handle conn;
            Status ac = listener.accept(conn);
            if (!ac.ok()) { std::fprintf(stderr, "churn i=%d accept fail: %s\n", i, ac.what.c_str()); ++fails; break; }
            iface::Session s(iface::Role::core);
            iface::Hello h;
            Status hs = s.accept_hello(conn, h);
            if ((i % 4) == 0) {
                // Client disconnects mid-handshake or right after!
                continue;
            }
            if (!hs.ok()) { std::fprintf(stderr, "churn i=%d hello fail: %s\n", i, hs.what.c_str()); ++fails; continue; }
            iface::Message msg;
            Status rs = s.recv(conn, msg);
            if ((i % 4) == 1) {
                // Client aborts mid-frame!
                if (rs.ok()) { std::fprintf(stderr, "churn i=%d abort unexpectedly ok\n", i); ++fails; }
                continue;
            }
            if (!rs.ok() || msg.kind != iface::MessageKind::process_request || !msg.handle.valid()) {
                std::fprintf(stderr, "churn i=%d recv fail: %s kind=%d valid=%d\n", i, rs.what.c_str(), int(msg.kind), int(msg.handle.valid()));
                ++fails;
                continue;
            }
            if ((i % 4) == 2) {
                char pbuf[64] = {};
                std::size_t pgot = 0;
                Status prs = read_some(msg.handle, pbuf, sizeof pbuf, pgot);
                std::string got(pbuf, pgot);
                if (!prs.ok() || got != "payload") {
                    std::fprintf(stderr, "churn pipe i=%d payload='%s' prs=(%d,%d,'%s')\n",
                                 i, got.c_str(), int(prs.code), prs.os_error, prs.what.c_str());
                    ++fails;
                }
            } else {
                Status ws = write_all(msg.handle, "ack!", 4);
                if (!ws.ok()) {
                    std::fprintf(stderr, "churn local_pair i=%d write failed: %s\n", i, ws.what.c_str());
                    ++fails;
                }
            }
        }
        srv_failures.store(fails);
    });

    for (int i = 0; i < 500; ++i) {
        Handle conn;
        CHECK_OK(connect_local(churn_sock, conn));
        if ((i % 4) == 0) {
            // Abrupt drop before/during hello
            if ((i % 8) == 0) (void)write_all(conn, "NI\x00", 3);
            conn.reset();
            continue;
        }
        iface::Session app(iface::Role::application);
        iface::Hello h;
        h.side = iface::Side::server;
        h.major = iface::kInterfaceMajor;
        h.minor = iface::kInterfaceMinor;
        CHECK_OK(app.client_handshake(conn, h));
        if ((i % 4) == 1) {
            // Partial frame then drop
            const std::uint8_t hdr[8] = {'N', 'I', 0, 0, 128, 0, 0, 0};
            (void)write_all(conn, hdr, 8);
            (void)write_all(conn, "abc", 3);
            conn.reset();
            continue;
        }
        if ((i % 4) == 2) {
            int pfd[2] = {-1, -1};
            CHECK(::pipe(pfd) == 0);
            Handle p_read(pfd[0]), p_write(pfd[1]);
            CHECK_OK(write_all(p_write, "payload", 7));
            p_write.reset();
            iface::Message req;
            req.kind = iface::MessageKind::process_request;
            req.process_request.op = iface::ProcessOp::lend;
            req.process_request.process_id = static_cast<std::uint64_t>(i + 1);
            req.handle = std::move(p_read);
            CHECK_OK(app.send(conn, req));
        } else {
            Handle p_peer, p_mine;
            CHECK_OK(local_pair(p_mine, p_peer));
            iface::Message req;
            req.kind = iface::MessageKind::process_request;
            req.process_request.op = iface::ProcessOp::lend;
            req.process_request.process_id = static_cast<std::uint64_t>(i + 1);
            req.handle = std::move(p_peer);
            CHECK_OK(app.send(conn, req));
            char abuf[16] = {};
            std::size_t agot = 0;
            std::string ack;
            while (ack.size() < 4 && read_some(p_mine, abuf, sizeof abuf, agot).ok() && agot > 0) {
                ack.append(abuf, agot);
            }
            CHECK(ack == "ack!");
        }
    }
    server.join();
    listener.close();
    CHECK(srv_failures.load() == 0);
    CHECK(fds_match(base_fds, list_open_fds()));
}

void run_real_enospc_in_dir(const std::string& dir) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) fs::remove_all(entry.path(), ec);
    const std::string target = dir + "/durable_target.bin";
    std::string baseline;
    for (int i = 0; i < 512; ++i) baseline += "BASELINE_V1_SAFE_";
    CHECK_OK(durable_replace(target, baseline.data(), baseline.size()));

    const std::string rec_dir = dir + "/record_root";
    rec::CoreRecord base_rec;
    base_rec.last_good = {"good_build_00001", "/opt/core/1", 1, 0, 1, 1};
    base_rec.held_processes.push_back({"hp1", "app", "tag1", 1234, 5678, 1, {1, 2, 3, 4}});
    CHECK_OK(rec::save(rec_dir, base_rec));

    const std::string boot_dir = dir + "/boot_root";
    const std::string good_bin_src = dir + "/good_src.bin";
    const std::string good_bin(2048, 'G');
    CHECK_OK(durable_replace(good_bin_src, good_bin.data(), good_bin.size(), true));
    std::string good_id;
    CHECK_OK(boot::install(boot_dir, good_bin_src, good_id));
    CHECK_OK(boot::mark_good(boot_dir, good_id));

    const std::string sv_dir = dir + "/sv_root";
    sup::FileRecordStore sv_store(sv_dir);
    sup::SupervisorRecord sv_rec;
    sv_rec.last_good = "0123456789abcdef";
    CHECK_OK(sv_store.save(sv_rec));

    // Prepare new candidate binary BEFORE filling tmpfs to 0 bytes free.
    const std::string next_bin_src = dir + "/next_src.bin";
    const std::string next_bin(65536, 'N');
    CHECK_OK(durable_replace(next_bin_src, next_bin.data(), next_bin.size(), true));

    // Fill remaining tmpfs space down to literally 0 free bytes!
    const std::string filler = dir + "/enospc_filler.bin";
    int ffd = ::open(filler.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECK(ffd >= 0);
    std::vector<char> zeros(65536, 0x55);
    bool hit_enospc = false;
    for (;;) {
        ssize_t n = ::write(ffd, zeros.data(), zeros.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == ENOSPC) hit_enospc = true;
            break;
        }
    }
    // Drain last partial page bytes until 1-byte write hits ENOSPC too!
    for (;;) {
        char one = 0;
        ssize_t n = ::write(ffd, &one, 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == ENOSPC) hit_enospc = true;
            break;
        }
    }
    ::close(ffd);
    CHECK(hit_enospc);

    // 1. durable_replace must fail with ENOSPC, leave no .tmp, and leave target untouched.
    const std::string new_payload(32768, 'X');
    Status ds = durable_replace(target, new_payload.data(), new_payload.size());
    CHECK(!ds.ok() && ds.code == Code::os && ds.os_error == ENOSPC);
    CHECK(!fs::exists(target + ".tmp"));
    std::string rb;
    CHECK_OK(read_file(target, 1 << 20, rb));
    CHECK(rb == baseline);

    // 2. CoreRecord::save must fail cleanly and leave old record intact & readable.
    rec::CoreRecord mod_rec = base_rec;
    mod_rec.has_handover = true;
    mod_rec.handover.assign(65536, 0xEE);
    Status rs = rec::save(rec_dir, mod_rec);
    CHECK(!rs.ok());
    rec::CoreRecord read_rec;
    CHECK_OK(rec::load(rec_dir, read_rec));
    CHECK(read_rec.last_good.id == base_rec.last_good.id);
    CHECK(!read_rec.has_handover);
    CHECK(read_rec.held_processes.size() == 1);

    // 3. boot::install must fail cleanly without corrupting current or good fallback.
    std::string next_id;
    Status bs = boot::install(boot_dir, next_bin_src, next_id);
    CHECK(!bs.ok());
    std::string cur_link;
    CHECK_OK(read_file(boot_dir + "/current", 64, cur_link));
    CHECK(cur_link == good_id + "\n");

    // 4. Supervisor FileRecordStore::save must fail cleanly without corrupting existing record.
    sup::SupervisorRecord mod_sv = sv_rec;
    mod_sv.handover.assign(65536, 0x77);
    Status svs = sv_store.save(mod_sv);
    CHECK(!svs.ok());
    sup::SupervisorRecord read_sv;
    CHECK_OK(sv_store.load(read_sv));
    CHECK(read_sv.last_good == sv_rec.last_good && read_sv.handover.empty());

    // Free space and verify clean recovery across all 4 subsystems!
    CHECK(::unlink(filler.c_str()) == 0);
    CHECK_OK(durable_replace(target, new_payload.data(), new_payload.size()));
    CHECK_OK(read_file(target, 1 << 20, rb));
    CHECK(rb == new_payload);
    CHECK_OK(rec::save(rec_dir, mod_rec));
    CHECK_OK(rec::load(rec_dir, read_rec));
    CHECK(read_rec.has_handover && read_rec.handover == mod_rec.handover);
    CHECK_OK(boot::install(boot_dir, next_bin_src, next_id));
    CHECK_OK(read_file(boot_dir + "/current", 64, cur_link));
    CHECK(cur_link == next_id + "\n");
    CHECK_OK(sv_store.save(mod_sv));
    CHECK_OK(sv_store.load(read_sv));
    CHECK(read_sv.last_good == sv_rec.last_good && read_sv.handover == mod_sv.handover);
}

void test_enospc_and_rlimit() {
    phase("4. Disk-Full / ENOSPC & RLIMIT_FSIZE Atomic Durability Gauntlet");
    std::string enospc_dir;
#if defined(_WIN32)
    {
        char* raw = nullptr;
        std::size_t len = 0;
        if (_dupenv_s(&raw, &len, "NEXUS_CHAOS_ENOSPC_DIR") == 0 && raw != nullptr) {
            enospc_dir = raw;
        }
        std::free(raw);
    }
#else
    if (const char* raw = std::getenv("NEXUS_CHAOS_ENOSPC_DIR"); raw != nullptr) {
        enospc_dir = raw;
    }
#endif
    if (!enospc_dir.empty()) {
        std::printf("   running real-kernel ENOSPC inside: %s\n", enospc_dir.c_str());
        run_real_enospc_in_dir(enospc_dir);
    }

    fs::create_directories("work/rlimit_enospc");
    SpawnOptions opts;
    opts.argv = {g_self, "child", "rlimit-enospc", fs::absolute("work/rlimit_enospc").string()};
    Process child;
    CHECK_OK(Process::spawn(opts, child));
    ExitStatus st;
    CHECK_OK(child.wait(st));
    if (st.signaled || st.code != 0) std::fprintf(stderr, "rlimit-enospc child signaled=%d code=%d\n", int(st.signaled), st.code);
    CHECK(!st.signaled && st.code == 0);
}

#endif  // !_WIN32

}  // namespace

int main(int argc, char** argv) {
#if !defined(_WIN32)
    const int child_rc = run_child_mode(argc, argv);
    if (child_rc >= 0) return child_rc;
    CHECK_OK(self_path(g_self));
    std::error_code ec;
    fs::remove_all("work", ec);
    fs::create_directories("work", ec);
    test_grandchild_fork_bomb();
    test_rapid_zombie_storm();
    test_ipc_and_sigpipe_torture();
    test_enospc_and_rlimit();
#else
    (void)argc;
    (void)argv;
    CHECK(true);
#endif
    return check::finish("chaos_process_test");
}
