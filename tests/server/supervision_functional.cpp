// Functional tests for Layer 4 supervision (`src/server/supervision.{h,cpp}`, label `functional`): real OS processes,
// Unix domain sockets, and advisory flocks in isolated temp directories (never touching ~/.nexus, launchctl, or
// systemctl).

#include "server/builds.h"
#include "server/handover.h"
#include "server/supervision.h"
#include "test_leftovers.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace fs = std::filesystem;
using namespace nexus::server;
using namespace nexus::server::supervision;

namespace {

#define CHECK(cond)                                                                                      \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                         \
            throw std::runtime_error("check failed: " #cond);                                            \
        }                                                                                                \
    } while (0)

std::uint64_t nowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

void sleepMs(std::uint64_t ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Each phase's time on standard output, so a slow run says where its time went (CI shows a failing test's output).
const std::uint64_t gBegan = nowMs();
void mark(const char* phase) {
    std::printf("supervision_functional: %s at %.2f s\n", phase, static_cast<double>(nowMs() - gBegan) / 1000.0);
    std::fflush(stdout);
}

void makeWritableTree(const fs::path& p) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    if (ec || st.type() == fs::file_type::not_found || st.type() == fs::file_type::symlink) {
        return;
    }
    if (st.type() == fs::file_type::directory) {
        fs::permissions(p, fs::perms::owner_all, fs::perm_options::add, ec);
        for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
            makeWritableTree(it->path());
        }
    } else if (st.type() == fs::file_type::regular) {
        fs::permissions(p, fs::perms::owner_write, fs::perm_options::add, ec);
    }
}

void removeAllSafe(const fs::path& root) {
    std::error_code ec;
    if (fs::symlink_status(root, ec).type() == fs::file_type::not_found) {
        return;
    }
    makeWritableTree(root);
    fs::remove_all(root, ec);
}

void ensurePrivateServerDir(const fs::path& home, const fs::path& sdir) {
    fs::create_directories(home);
    fs::permissions(home, fs::perms(0700));
    fs::create_directories(sdir.parent_path());
    fs::permissions(sdir.parent_path(), fs::perms(0700));
    fs::create_directories(sdir);
    fs::permissions(sdir, fs::perms(0700));
}

std::string placeFakeBuild(const fs::path& work, const fs::path& serverDir, const std::string& fakeBin,
                           const std::string& mode, const std::string& tag) {
    const fs::path stage = work / ("stage-" + tag);
    removeAllSafe(stage);
    fs::create_directories(stage / "bin");
    fs::create_directories(stage / "drivers/claude/dist");
    fs::copy_file(fakeBin, stage / "bin/nexus-server", fs::copy_options::overwrite_existing);
    fs::permissions(stage / "bin/nexus-server", fs::perms(0755));
    // The one program's name in bin/, which the systemd unit names (supervision.h systemdProgramPath).
    fs::create_symlink("nexus-server", stage / "bin/nexus");

    {
        std::ofstream m(stage / "drivers/mode.txt", std::ios::binary);
        m << mode << "\n";
    }
    {
        std::ofstream js(stage / "drivers/claude/dist/main.js", std::ios::binary);
        js << "// tag " << tag << " mode " << mode << "\n";
    }
    {
        std::ofstream fmt(stage / "formats", std::ios::binary);
        fmt << builds::thisBuildFormats();
    }

    std::string hash;
    CHECK(builds::hashTree(stage.string(), &hash).is_ok());
    const fs::path ev = work / ("ev-" + tag);
    {
        std::ofstream evOut(ev, std::ios::binary);
        evOut << builds::evidenceText({hash, "pass", "supervision_functional"});
    }

    builds::Builds b(serverDir.string(), {});
    builds::Result r;
    CHECK(b.place(stage.string(), ev.string(), r) == builds::kExitOk);
    removeAllSafe(stage);
    std::error_code ec;
    fs::remove(ev, ec);
    return hash;
}

bool askSocket(const std::string& sockPath, const std::string& req, std::string* first, std::string* second = nullptr,
               std::string* third = nullptr) {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (sockPath.size() >= sizeof addr.sun_path) {
        return false;
    }
    std::memcpy(addr.sun_path, sockPath.data(), sockPath.size());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
    }
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return false;
    }
    const std::string wire = req + "\n";
    if (::send(fd, wire.data(), wire.size(), 0) != static_cast<ssize_t>(wire.size())) {
        ::close(fd);
        return false;
    }
    auto readOne = [&](std::string* out) {
        out->clear();
        char ch = 0;
        while (out->size() < 2048) {
            pollfd pfd{fd, POLLIN, 0};
            if (::poll(&pfd, 1, 2000) <= 0) {
                return false;
            }
            const ssize_t n = ::read(fd, &ch, 1);
            if (n <= 0) {
                return false;
            }
            if (ch == '\n') {
                if (!out->empty() && out->back() == '\r') {
                    out->pop_back();
                }
                return true;
            }
            out->push_back(ch);
        }
        return false;
    };
    const bool ok1 = readOne(first);
    if (ok1 && second != nullptr && *first == "SERVING") {
        if (readOne(second) && third != nullptr) {
            (void)readOne(third);  // a server that takes a swap says its pid third; one from before closes
        }
    }
    ::close(fd);
    return ok1;
}

bool waitForServingBuild(const std::string& sockPath, const std::string& expectedHash, std::uint64_t timeoutMs) {
    const std::uint64_t start = nowMs();
    while (nowMs() - start < timeoutMs) {
        std::string l1;
        std::string l2;
        if (askSocket(sockPath, "status", &l1, &l2)) {
            ServerSeen seen;
            if (parseStatusLines(l1, l2, !l2.empty(), &seen) && seen.serving && !seen.draining &&
                seen.build == expectedHash) {
                return true;
            }
        }
        sleepMs(20);
    }
    return false;
}

int countZombieChildren(pid_t parentPid) {
    if (parentPid <= 0) {
        return 0;
    }
#if defined(__linux__)
    int zombies = 0;
    std::error_code ec;
    for (const fs::directory_entry& de : fs::directory_iterator("/proc", ec)) {
        if (ec || !de.is_directory(ec)) {
            continue;
        }
        const std::string name = de.path().filename().string();
        if (name.empty() || name[0] < '0' || name[0] > '9') {
            continue;
        }
        std::ifstream st(de.path() / "stat");
        std::string line;
        if (!std::getline(st, line)) {
            continue;
        }
        const std::size_t rp = line.rfind(')');
        if (rp == std::string::npos || rp + 2 >= line.size()) {
            continue;
        }
        const char state = line[rp + 2];
        long ppid = -1;
        if (std::sscanf(line.c_str() + rp + 3, "%ld", &ppid) == 1 && ppid == static_cast<long>(parentPid) &&
            state == 'Z') {
            ++zombies;
        }
    }
    return zombies;
#else
    int pipefd[2]{-1, -1};
    if (::pipe(pipefd) != 0) {
        return 0;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], 1);
    posix_spawn_file_actions_addclose(&fa, pipefd[1]);
    std::string p0 = "/bin/ps";
    std::string p1 = "-axo";
    std::string p2 = "ppid=,stat=";
    char* argv[] = {p0.data(), p1.data(), p2.data(), nullptr};
    pid_t psPid = -1;
    const int rc = ::posix_spawn(&psPid, p0.c_str(), &fa, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    ::close(pipefd[1]);
    if (rc != 0) {
        ::close(pipefd[0]);
        return 0;
    }
    std::string out;
    char buf[512];
    ssize_t n = 0;
    while ((n = ::read(pipefd[0], buf, sizeof buf)) > 0) {
        out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(pipefd[0]);
    int status = 0;
    (void)::waitpid(psPid, &status, 0);
    int zombies = 0;
    std::size_t pos = 0;
    while (pos < out.size()) {
        const std::size_t nl = out.find('\n', pos);
        const std::string line = out.substr(pos, nl == std::string::npos ? std::string::npos : (nl - pos));
        pos = (nl == std::string::npos) ? out.size() : (nl + 1);
        long ppid = -1;
        char statBuf[32]{};
        if (std::sscanf(line.c_str(), "%ld %31s", &ppid, statBuf) == 2 && ppid == static_cast<long>(parentPid) &&
            statBuf[0] == 'Z') {
            ++zombies;
        }
    }
    return zombies;
#endif
}

void writeInterruptedHandoverState(const fs::path& sdir, const std::string& target, const std::string& previous,
                                   handover::Stage stage) {
    const fs::path hdir = sdir / handover::kHandoverDir;
    fs::create_directories(hdir);
    fs::permissions(hdir, fs::perms(0700));
    const auto scratch = hdir / "fixture-state.tmp";
    std::ofstream out(scratch, std::ios::binary);
    out << handover::formatState(handover::StateRecord{target, previous, stage});
    out.close();
    CHECK(static_cast<bool>(out));
    fs::rename(scratch, hdir / handover::kStateFile);
}

// This test's tag (test_leftovers.h) and its watchdog; main sets them. NEXUS_PLANT_NO_REAP=1 takes the reaping out, as the
// test before 2026-12-03 had it (supervision_functional_abandoned_leaks_detected).
std::string gTag;
pid_t gWatchdog = -1;
bool gNoReap = false;

struct ChildProc {
    pid_t pid = -1;

    ChildProc() = default;
    ChildProc(const ChildProc&) = delete;
    ChildProc& operator=(const ChildProc&) = delete;

    // The supervisor and, with it, everything this test started under its tag (a supervisor's servers are in groups of their
    // own, so ending it and its group alone strands them).
    ~ChildProc() {
        killAndReap();
        if (!gNoReap) (void)nexus::test::endProcessesTagged(gTag, {gWatchdog});
    }

    void spawn(const std::string& exe, const std::vector<std::string>& args, const std::string& home,
               const std::string& logFile) {
        killAndReap();
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&files, 1, logFile.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        posix_spawn_file_actions_adddup2(&files, 1, 2);

        std::vector<std::string> envBuf;
        for (char** ep = environ; ep && *ep; ++ep) {
            const std::string e(*ep);
            if (e.rfind("HOME=", 0) == 0 || e.rfind("NEXUS_SUPERVISE_", 0) == 0) {
                continue;
            }
            envBuf.push_back(e);
        }
        envBuf.push_back("HOME=" + home);
        envBuf.push_back("NEXUS_SUPERVISE_BACKOFF_MS=40");
        envBuf.push_back("NEXUS_SUPERVISE_STABLE_MS=150");

        std::vector<char*> envp;
        for (std::string& s : envBuf) {
            envp.push_back(s.data());
        }
        envp.push_back(nullptr);

        std::vector<std::string> argvBuf;
        argvBuf.push_back(exe);
        for (const std::string& a : args) {
            argvBuf.push_back(a);
        }
        std::vector<char*> argv;
        for (std::string& s : argvBuf) {
            argv.push_back(s.data());
        }
        argv.push_back(nullptr);

        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setpgroup(&attr, 0);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);

        pid_t p = -1;
        const int rc = ::posix_spawn(&p, exe.c_str(), &files, &attr, argv.data(), envp.data());
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&files);
        CHECK(rc == 0);
        pid = p;
    }

    bool waitExit(int* exitCode, std::uint64_t timeoutMs) {
        if (pid <= 0) {
            return false;
        }
        const std::uint64_t start = nowMs();
        while (nowMs() - start < timeoutMs) {
            int status = 0;
            const pid_t w = ::waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                pid = -1;
                *exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : (128 + WTERMSIG(status));
                return true;
            }
            sleepMs(20);
        }
        return false;
    }

    void terminateCleanly(int* exitCode) {
        if (pid <= 0) {
            return;
        }
        ::kill(pid, SIGTERM);
        if (!waitExit(exitCode, 15000)) {
            killAndReap();
            *exitCode = -1;
        }
    }

    void killAndReap() {
        if (pid > 0) {
            int status = 0;
            if (::waitpid(pid, &status, WNOHANG) == 0) {
                ::kill(-pid, SIGKILL);
                ::kill(pid, SIGKILL);
                while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
                }
            }
            pid = -1;
        }
    }
};

void caseStartAndStop(const std::string& fakeBin, const fs::path& work) {
    const fs::path home = work / "home";
    const fs::path sdir = work / "srv";
    ensurePrivateServerDir(home, sdir);

    const std::string b1 = placeFakeBuild(work, sdir, fakeBin, "good", "1");
    {
        builds::Builds b(sdir.string(), {});
        builds::Result br;
        CHECK(b.makeCurrent(b1, br, false) == builds::kExitOk);
    }

    const std::string supExe = (sdir / "current/bin/nexus-server").string();
    const std::string sock = (sdir / "server.sock").string();
    const std::string supLog = (work / "sup.log").string();

    // A refused log precedes any child. It must not spend the build's
    // restart budget, shun it or leave a halted supervisor behind.
    {
        const auto log = sdir / "server.log";
        std::ofstream(log) << "original";
        fs::create_hard_link(log, work / "held-log");
        ChildProc blocked;
        blocked.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
        int refused = -1;
        CHECK(blocked.waitExit(&refused, 15000));
        CHECK(refused == kExitRefused);
        std::ifstream diagnostic(supLog);
        std::string line;
        bool explained = false;
        while (std::getline(diagnostic, line))
            if (line.find("server.log: the file has multiple hard links") != std::string::npos) explained = true;
        CHECK(explained);
        Result sr;
        CHECK(command(sdir.string(), home.string(), {"status"}, {}, sr) == kExitOk);
        CHECK(!sr.out.empty() && sr.out[0].starts_with("supervise idle ") &&
              sr.out[0].ends_with(" crashes 0 shunned 0"));
        fs::remove(work / "held-log");
    }

    ChildProc sup;
    sup.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(waitForServingBuild(sock, b1, 15000));

    // `supervise status` reports running + serving b1.
    {
        Result sr;
        CHECK(command(sdir.string(), home.string(), {"status"}, {}, sr) == kExitOk);
        CHECK(sr.out.size() == 3);
        CHECK(sr.out[0].find("supervise running build " + b1) == 0);
        CHECK(sr.out[2] == "server serving " + b1);
    }

    // Intentional `stop` on server.sock: server exits 0, supervisor records `stopped` and exits 0.
    std::string reply;
    CHECK(askSocket(sock, "stop", &reply) && reply == "OK");
    int code = -1;
    CHECK(sup.waitExit(&code, 15000));
    CHECK(code == kExitOk);

    // A restarted supervisor honors `stopped = 1` on disk and stays stopped (exits 0 immediately).
    ChildProc sup2;
    sup2.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(sup2.waitExit(&code, 15000));
    CHECK(code == kExitOk);
    CHECK(!askSocket(sock, "status", &reply));

    // `supervise --start` clears `stopped` and brings b1 back to SERVING; SIGTERM on supervisor shuts down cleanly
    // without setting `stopped = 1` on disk.
    ChildProc sup3;
    sup3.spawn(supExe, {"supervise", "--start", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(waitForServingBuild(sock, b1, 15000));
    sup3.terminateCleanly(&code);
    CHECK(code == kExitOk);

    // Next boot (`supervise` without `--start`) starts b1 again because SIGTERM did not mark `stopped = 1`!
    ChildProc sup4;
    sup4.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(waitForServingBuild(sock, b1, 15000));
    sup4.terminateCleanly(&code);
    CHECK(code == kExitOk);
}

// A swap under a supervisor that spawned the server itself (docs/builds.md "The swap", the supervisor;
// Supervision.tla NeverDrainsCurrent, witness SSwapDrainsCurrent): the handover swaps b1 to b2 in the same process,
// with a turn open, and the supervisor, judging its child by the build the child reports and not by the one it
// spawned, never drains it: the same pid serves b2, not draining, its turn open, poll after poll.
void caseSwapKeepsCurrent(const std::string& fakeBin, const fs::path& work) {
    const fs::path home = work / "home";
    const fs::path sdir = work / "srv";
    ensurePrivateServerDir(home, sdir);

    const std::string b1 = placeFakeBuild(work, sdir, fakeBin, "swap", "1");
    const std::string b2 = placeFakeBuild(work, sdir, fakeBin, "swap", "2");
    {
        builds::Builds b(sdir.string(), {});
        builds::Result br;
        CHECK(b.makeCurrent(b1, br, false) == builds::kExitOk);
    }
    mark("two builds placed");
    const std::string supExe = (sdir / "current/bin/nexus-server").string();
    const std::string sock = (sdir / "server.sock").string();
    const std::string supLog = (work / "sup.log").string();

    ChildProc sup;
    sup.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(waitForServingBuild(sock, b1, 15000));
    mark("serving the first");
    auto seen = [&](ServerSeen* out) {
        std::string l1;
        std::string l2;
        std::string l3;
        *out = ServerSeen{};
        return askSocket(sock, "status", &l1, &l2, &l3) && parseStatusLines(l1, l2, !l2.empty(), out) &&
               parseStatusPid(l3, out);
    };
    ServerSeen before;
    CHECK(seen(&before));
    CHECK(before.pid > 0 && before.build == b1);
    std::string reply;
    CHECK(askSocket(sock, "turn open", &reply) && reply == "OK");

    handover::Result hr;
    CHECK(handover::command(sdir.string(), {b2}, {}, hr) == handover::kExitOk);
    for (const std::string& e : hr.err) {
        std::fprintf(stderr, "handover: %s\n", e.c_str());
    }
    CHECK(waitForServingBuild(sock, b2, 15000));
    mark("swapped");

    // Fifty of the supervisor's polls: never drained, never restarted.
    const std::uint64_t until = nowMs() + 50 * supervision::kPollMs;
    int looks = 0;
    while (nowMs() < until) {
        ServerSeen s;
        CHECK(seen(&s));
        CHECK(s.pid == before.pid && s.build == b2 && !s.draining);
        ++looks;
        sleepMs(supervision::kPollMs);
    }
    CHECK(looks > 10);
    CHECK(askSocket(sock, "turn end", &reply) && reply == "OK");  // the turn the swap carried on ends as any does
    int code = -1;
    CHECK(!sup.waitExit(&code, 50));
    mark("watched");
    sup.terminateCleanly(&code);
    CHECK(code == kExitOk);
    mark("stopped");
}

// A swap that comes before the supervisor's start has seen its child serve the build it spawned (the linux CI runs of
// #295 and #299, 2026-11-30: supervision_functional_swap_keeps_current's handover swapped the child between the spawn
// and the start's next look). Made certain here: current b1 execs b2 in the same process before it ever serves. The
// supervisor's start takes its child serving b2 and watches it: the same process serves b2, never drained or
// restarted, and the supervisor answers SIGTERM at once. Before the fix the start waited for b1 for start_wait_ms
// (30 s), deaf to the stop, and then killed the child.
void caseSpawnSeesSwapped(const std::string& fakeBin, const fs::path& work) {
    const fs::path home = work / "home";
    const fs::path sdir = work / "srv";
    ensurePrivateServerDir(home, sdir);

    const std::string b2 = placeFakeBuild(work, sdir, fakeBin, "swap", "2");
    const std::string b1 = placeFakeBuild(work, sdir, fakeBin, "swap-first:" + b2, "1");
    {
        builds::Builds b(sdir.string(), {});
        builds::Result br;
        CHECK(b.makeCurrent(b1, br, false) == builds::kExitOk);
    }
    mark("two builds placed");
    const std::string supExe = (sdir / "current/bin/nexus-server").string();
    const std::string sock = (sdir / "server.sock").string();
    const std::string supLog = (work / "sup.log").string();

    ChildProc sup;
    sup.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(waitForServingBuild(sock, b2, 15000));
    mark("serving the second");
    auto seen = [&](ServerSeen* out) {
        std::string l1;
        std::string l2;
        std::string l3;
        *out = ServerSeen{};
        return askSocket(sock, "status", &l1, &l2, &l3) && parseStatusLines(l1, l2, !l2.empty(), out) &&
               parseStatusPid(l3, out);
    };
    ServerSeen first;
    CHECK(seen(&first));
    CHECK(first.pid > 0 && first.build == b2);
    std::string reply;
    CHECK(askSocket(sock, "turn open", &reply) && reply == "OK");
    // Fifty of the supervisor's polls: the same process, never drained or restarted.
    const std::uint64_t until = nowMs() + 50 * supervision::kPollMs;
    while (nowMs() < until) {
        ServerSeen s;
        CHECK(seen(&s));
        CHECK(s.pid == first.pid && s.build == b2 && !s.draining);
        sleepMs(supervision::kPollMs);
    }
    CHECK(askSocket(sock, "turn end", &reply) && reply == "OK");
    mark("watched");
    // A stop is answered at once (well inside the start's 30 s wait), not when the wait gives up.
    int code = -1;
    CHECK(!sup.waitExit(&code, 50));
    const std::uint64_t asked = nowMs();
    ::kill(sup.pid, SIGTERM);
    CHECK(sup.waitExit(&code, 10000));
    CHECK(code == kExitOk);
    CHECK(nowMs() - asked < 10000);
    mark("stopped");
}

// A case that ends with its supervisor and its server running, as one does that fails a check or is cut at its limit: the
// destructor of the supervisor's ChildProc ends both, and main finds nothing of the test alive. (Taken out, as
// NEXUS_PLANT_NO_REAP=1 does, the server is left serving the directory and main fails the test.)
void caseAbandoned(const std::string& fakeBin, const fs::path& work) {
    const fs::path home = work / "home";
    const fs::path sdir = work / "srv";
    ensurePrivateServerDir(home, sdir);

    const std::string b1 = placeFakeBuild(work, sdir, fakeBin, "good", "1");
    {
        builds::Builds b(sdir.string(), {});
        builds::Result br;
        CHECK(b.makeCurrent(b1, br, false) == builds::kExitOk);
    }
    const std::string supExe = (sdir / "current/bin/nexus-server").string();
    const std::string sock = (sdir / "server.sock").string();
    ChildProc sup;
    mark("one build placed");
    sup.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), (work / "sup.log").string());
    CHECK(waitForServingBuild(sock, b1, 15000));
    mark("serving");
}

void caseDrainHandover(const std::string& fakeBin, const fs::path& work) {
    const fs::path home = work / "home";
    const fs::path sdir = work / "srv";
    ensurePrivateServerDir(home, sdir);

    const std::string b1 = placeFakeBuild(work, sdir, fakeBin, "good", "1");
    const std::string b2 = placeFakeBuild(work, sdir, fakeBin, "good", "2");
    {
        builds::Builds b(sdir.string(), {});
        builds::Result br;
        CHECK(b.makeCurrent(b1, br, false) == builds::kExitOk);
    }

    const std::string supExe = (sdir / "current/bin/nexus-server").string();
    const std::string sock = (sdir / "server.sock").string();
    const std::string supLog = (work / "sup.log").string();

    // Plant an interrupted `handover/state` (`stage starting`, `target = b1`) AND mark `b2` shunned on disk so cold
    // start exercises `PosixHandoverGate::resumeIfNeeded(false)` + child PID adoption (zero `<defunct>` zombies), and
    // the subsequent concurrent drain handover to `b2` exercises `supervise/picked` un-shunning without RMW clobber.
    writeInterruptedHandoverState(sdir, b1, std::string(), handover::Stage::Starting);
    {
        std::unique_ptr<nexus::store::Fs> fs = nexus::store::make_posix_fs();
        CHECK(fs->private_dir((sdir / kSuperviseDir).string()).is_ok());
        SuperviseState seeded;
        seeded.build = b1;
        seeded.shunned = {b2};
        CHECK(writeStateFile(*fs, (sdir / kSuperviseDir).string(), seeded).is_ok());
    }

    ChildProc sup;
    sup.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(waitForServingBuild(sock, b1, 15000));
    const std::uint64_t resumeClearDeadline = nowMs() + 10000;
    while (nowMs() < resumeClearDeadline && fs::exists(sdir / handover::kHandoverDir / handover::kStateFile)) {
        sleepMs(10);
    }
    CHECK(!fs::exists(sdir / handover::kHandoverDir / handover::kStateFile));

    // Open a turn on b1, run concurrent handover to b2 while finishing the turn cleanly.
    std::string reply;
    CHECK(askSocket(sock, "turn open", &reply) && reply == "OK");

    std::thread finisher([&] {
        sleepMs(80);
        std::string r;
        (void)askSocket(sock, "turn end", &r);
    });

    handover::Result hr;
    CHECK(handover::command(sdir.string(), {b2}, {}, hr) == handover::kExitOk);
    finisher.join();

    // Supervisor stayed alive across the drain (exit 75), adopted b2, un-shunned b2 via `supervise/picked`, reaped the
    // `resumeIfNeeded`-spawned b1 with zero `<defunct>` zombies, and kept the durable store entry intact!
    CHECK(sup.pid > 0);
    int dummy = 0;
    CHECK(!sup.waitExit(&dummy, 80));
    CHECK(waitForServingBuild(sock, b2, 15000));
    CHECK(askSocket(sock, "entries", &reply) && reply == "1");
    CHECK(countZombieChildren(sup.pid) == 0);
    {
        Result sr;
        CHECK(command(sdir.string(), home.string(), {"status"}, {}, sr) == kExitOk);
        CHECK(sr.out.size() == 3);
        CHECK(sr.out[0].find("shunned 0") != std::string::npos);
    }

    // Now crash the adopted b2 (`crash` on server.sock): supervisor detects adopted crash and respawns b2!
    CHECK(askSocket(sock, "crash", &reply) && reply == "OK");
    CHECK(waitForServingBuild(sock, b2, 15000));

    int code = -1;
    sup.terminateCleanly(&code);
    CHECK(code == kExitOk);
}

void casePostStartRollback(const std::string& fakeBin, const fs::path& work) {
    const fs::path home = work / "home";
    const fs::path sdir = work / "srv";
    ensurePrivateServerDir(home, sdir);

    // The test requests crashes over the control socket after observing each serving generation.
    const std::string b1 = placeFakeBuild(work, sdir, fakeBin, "good", "1");
    const std::string bLate = placeFakeBuild(work, sdir, fakeBin, "good", "2");
    {
        builds::Builds b(sdir.string(), {});
        builds::Result br;
        CHECK(b.makeCurrent(b1, br, false) == builds::kExitOk);
    }

    const std::string supExe = (sdir / "current/bin/nexus-server").string();
    const std::string sock = (sdir / "server.sock").string();
    const std::string supLog = (work / "sup.log").string();

    ChildProc sup;
    sup.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(waitForServingBuild(sock, b1, 15000));

    // Handover to bLate succeeds because bLate binds server.sock and answers SERVING!
    handover::Result hr;
    CHECK(handover::command(sdir.string(), {bLate}, {}, hr) == handover::kExitOk);

    // Wait for the supervisor to adopt the handed-over build before crashing it. Then wait for
    // its replacement before planting interrupted state: rollback must resume it under its own lock.
    auto disk = nexus::store::make_posix_fs();
    const auto superviseDir = (sdir / kSuperviseDir).string();
    auto waitForCrashes = [&](std::uint32_t count) {
        const auto deadline = nowMs() + 15000;
        while (nowMs() < deadline) {
            SuperviseState state;
            if (loadEffectiveState(*disk, superviseDir, &state).is_ok() &&
                state.build == bLate && state.picked.empty() && state.crashes == count)
                return true;
            sleepMs(20);
        }
        return false;
    };
    std::string reply;
    CHECK(waitForCrashes(0));
    CHECK(askSocket(sock, "crash", &reply) && reply == "OK");
    CHECK(waitForCrashes(1));
    CHECK(waitForServingBuild(sock, bLate, 15000));
    writeInterruptedHandoverState(sdir, bLate, b1, handover::Stage::Starting);
    CHECK(askSocket(sock, "crash", &reply) && reply == "OK");

    const std::uint64_t deadline = nowMs() + 25000;
    bool rolledBackAndServing = false;
    while (nowMs() < deadline) {
        builds::Builds b(sdir.string(), {});
        std::string cur;
        std::string prev;
        builds::Result br;
        if (b.active(&cur, &prev, br) == builds::kExitOk && cur == b1 && prev == bLate) {
            if (waitForServingBuild(sock, b1, 5000)) {
                rolledBackAndServing = true;
                break;
            }
        }
        sleepMs(40);
    }
    CHECK(rolledBackAndServing);
    CHECK(!fs::exists(sdir / handover::kHandoverDir / handover::kStateFile));
    CHECK(countZombieChildren(sup.pid) == 0);

    // Confirm supervise status shows shunned == 1 and b1 stably serving.
    Result sr;
    CHECK(command(sdir.string(), home.string(), {"status"}, {}, sr) == kExitOk);
    CHECK(sr.out.size() == 3);
    CHECK(sr.out[0].find("shunned 1") != std::string::npos);
    CHECK(sr.out[1] == "current " + b1 + " previous " + bLate);
    CHECK(sr.out[2] == "server serving " + b1);

    int code = -1;
    sup.terminateCleanly(&code);
    CHECK(code == kExitOk);
}

void caseDualFailHalt(const std::string& fakeBin, const fs::path& work) {
    const fs::path home = work / "home";
    const fs::path sdir = work / "srv";
    ensurePrivateServerDir(home, sdir);

    // Both placed builds crash after reaching SERVING!
    const std::string bLate1 = placeFakeBuild(work, sdir, fakeBin, "crash-after-serve", "1");
    const std::string bLate2 = placeFakeBuild(work, sdir, fakeBin, "crash-after-serve", "2");
    {
        builds::Builds b(sdir.string(), {});
        builds::Result br;
        CHECK(b.makeCurrent(bLate1, br, false) == builds::kExitOk);
        CHECK(b.makeCurrent(bLate2, br, false) == builds::kExitOk);
    }

    const std::string supExe = (sdir / "current/bin/nexus-server").string();
    const std::string supLog = (work / "sup.log").string();

    ChildProc sup;
    sup.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    int code = -1;
    CHECK(sup.waitExit(&code, 30000));
    CHECK(code == kExitHalted);

    // Rolled back once to bLate1 (shunning bLate2), never ping-ponged back to bLate2, and halted!
    builds::Builds b(sdir.string(), {});
    std::string cur;
    std::string prev;
    builds::Result br;
    CHECK(b.active(&cur, &prev, br) == builds::kExitOk);
    CHECK(cur == bLate1);
    CHECK(prev == bLate2);

    // A second supervisor invocation reads `halted = 1` and exits 78 immediately.
    ChildProc sup2;
    sup2.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(sup2.waitExit(&code, 5000));
    CHECK(code == kExitHalted);

    // Under launchd (`--launchd`), a permanently halted supervisor exits 0 (preventing 10s infinite respawn churn)
    // while keeping `supervise halted` durable in `supervise status`.
    ChildProc supLaunchd;
    supLaunchd.spawn(supExe, {"supervise", "--launchd", "--dir", sdir.string()}, home.string(), supLog);
    CHECK(supLaunchd.waitExit(&code, 5000));
    CHECK(code == kExitOk);
    Result sr;
    CHECK(command(sdir.string(), home.string(), {"status"}, {}, sr) == kExitOk);
    CHECK(!sr.out.empty() && sr.out[0].find("supervise halted ") == 0);
}

int runOfflineTool(const std::string& prog, const std::vector<std::string>& args) {
    std::vector<std::string> argvBuf;
    argvBuf.push_back(prog);
    for (const std::string& a : args) {
        argvBuf.push_back(a);
    }
    std::vector<char*> argv;
    for (std::string& s : argvBuf) {
        argv.push_back(s.data());
    }
    argv.push_back(nullptr);
    pid_t pid = -1;
    if (::posix_spawnp(&pid, prog.c_str(), nullptr, nullptr, argv.data(), environ) != 0) {
        return -1;
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

void caseUnitsAndLocks(const std::string& fakeBin, const fs::path& work) {
    const fs::path home = work / "home";
    const fs::path sdir = home / ".nexus/server";
    const fs::path unitScratch = work / "offline-units";
    ensurePrivateServerDir(home, sdir);
    fs::create_directories(unitScratch);

    const std::string b1 = placeFakeBuild(work, sdir, fakeBin, "good", "1");
    {
        builds::Builds b(sdir.string(), {});
        builds::Result br;
        CHECK(b.makeCurrent(b1, br, false) == builds::kExitOk);
    }

    // 1. Deterministic systemd unit generation + offline syntax check in isolated temp dir.
    Result ur;
    CHECK(command(sdir.string(), home.string(),
                  {"unit", "--kind", "systemd", "--home", home.string(), "--path", "/usr/local/bin:/usr/bin:/bin"}, {},
                  ur) == kExitOk);
    std::string unitText;
    for (const std::string& l : ur.out) {
        unitText += l + "\n";
    }
    CHECK(unitText.find("KillMode=process\n") != std::string::npos);
    CHECK(unitText.find("Restart=on-failure\n") != std::string::npos);
    CHECK(unitText.find("RestartPreventExitStatus=3 78\n") != std::string::npos);
    CHECK(unitText.find("/current/bin/nexus\" server supervise --dir ") != std::string::npos);

    const fs::path unitFile = unitScratch / "nexus-server.service";
    {
        std::ofstream out(unitFile, std::ios::binary);
        out << unitText;
    }
#if defined(__linux__)
    // Offline verification of the generated unit file (including spaces and `%` in `--dir`) when systemd-analyze is
    // installed (never touches systemctl).
    if (::access("/usr/bin/systemd-analyze", X_OK) == 0 || ::access("/bin/systemd-analyze", X_OK) == 0) {
        const int vrc = runOfflineTool("systemd-analyze", {"--man=no", "verify", unitFile.string()});
        CHECK(vrc == 0);

        const fs::path spacedDir = work / "srv space 100%";
        ensurePrivateServerDir(home, spacedDir);
        const std::string bSpaced = placeFakeBuild(work, spacedDir, fakeBin, "good", "spaced");
        {
            builds::Builds sb(spacedDir.string(), {});
            builds::Result sbr;
            CHECK(sb.makeCurrent(bSpaced, sbr, false) == builds::kExitOk);
        }
        Result sur;
        CHECK(command(spacedDir.string(), home.string(),
                      {"unit", "--kind", "systemd", "--home", home.string(), "--path", "/usr/local/bin:/usr/bin:/bin"},
                      {}, sur) == kExitOk);
        const fs::path spacedUnitFile = unitScratch / "nexus-server-spaced.service";
        {
            std::ofstream out(spacedUnitFile, std::ios::binary);
            for (const std::string& l : sur.out) {
                out << l << "\n";
            }
        }
        CHECK(runOfflineTool("systemd-analyze", {"--man=no", "verify", spacedUnitFile.string()}) == 0);
    }
#endif

    // 2. Deterministic launchd plist generation + offline plutil lint on macOS.
    Result pr;
    CHECK(command(sdir.string(), home.string(),
                  {"unit", "--kind", "launchd", "--home", home.string(), "--path", "/usr/local/bin:/usr/bin:/bin"}, {},
                  pr) == kExitOk);
    std::string plistText;
    for (const std::string& l : pr.out) {
        plistText += l + "\n";
    }
    CHECK(plistText.find("<string>com.robotgamedevelopers.nexus-server</string>") != std::string::npos);
    CHECK(plistText.find("/current/Nexus.app/Contents/MacOS/Nexus</string>\n        <string>server</string>\n"
                         "        <string>supervise</string>\n        <string>--launchd</string>") != std::string::npos);
    const fs::path plistFile = unitScratch / "com.robotgamedevelopers.nexus-server.plist";
    {
        std::ofstream out(plistFile, std::ios::binary);
        out << plistText;
    }
#if defined(__APPLE__)
    if (::access("/usr/bin/plutil", X_OK) == 0) {
        CHECK(runOfflineTool("/usr/bin/plutil", {"-lint", "-s", plistFile.string()}) == 0);
    }
#endif

    // 3. unit-path and help.
    Result pathRes;
    CHECK(command(sdir.string(), home.string(), {"unit-path", "--kind", "systemd", "--home", home.string()}, {},
                  pathRes) == kExitOk);
    CHECK(pathRes.out.size() == 4);
    CHECK(pathRes.out[1] == "nexus-server.service");

    Result helpRes;
    CHECK(command(sdir.string(), home.string(), {"help"}, {}, helpRes) == kExitOk);
    CHECK(!helpRes.out.empty());

    // 4. Concurrent second supervisor gets kExitBusy (4).
    const std::string supExe = (sdir / "current/bin/nexus-server").string();
    const std::string sock = (sdir / "server.sock").string();
    ChildProc sup;
    sup.spawn(supExe, {"supervise", "--dir", sdir.string()}, home.string(), (work / "sup.log").string());
    CHECK(waitForServingBuild(sock, b1, 15000));

    Options busyOpts;
    busyOpts.lock_wait_ms = 60;
    Result busyRes;
    CHECK(command(sdir.string(), home.string(), {}, busyOpts, busyRes) == kExitBusy);

    int code = -1;
    sup.terminateCleanly(&code);
    CHECK(code == kExitOk);

    // 5. Unlockable filesystem (NFS / unkept locks) refused with kExitFailed (1).
    Options nfsOpts;
    nfsOpts.test_fs_type = "nfs";
    Result nfsRes;
    CHECK(command((work / "nfs-srv").string(), home.string(), {}, nfsOpts, nfsRes) == kExitFailed);

    Options unkeptOpts;
    unkeptOpts.test_locks_ignored = true;
    Result unkeptRes;
    CHECK(command((work / "unkept-srv").string(), home.string(), {}, unkeptOpts, unkeptRes) == kExitFailed);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: supervision_functional <fake_build_server> <case> <work_dir>\n");
        return 2;
    }
    const std::string fakeBin = argv[1];
    const std::string which = argv[2];
    const fs::path work = argv[3];

    removeAllSafe(work);
    int rc = 0;
    gTag = work.filename().string() + "/";
    gNoReap = std::getenv("NEXUS_PLANT_NO_REAP") != nullptr;
    // Whatever ends this test (a failure, its limit, the runner's SIGKILL), what it started is ended after it.
    if (!gNoReap) gWatchdog = nexus::test::watchdog(::getpid(), gTag);
    try {
        if (which == "start_and_stop") {
            caseStartAndStop(fakeBin, work);
        } else if (which == "swap_keeps_current") {
            caseSwapKeepsCurrent(fakeBin, work);
        } else if (which == "spawn_sees_swapped") {
            caseSpawnSeesSwapped(fakeBin, work);
        } else if (which == "abandoned") {
            caseAbandoned(fakeBin, work);
        } else if (which == "drain_handover") {
            caseDrainHandover(fakeBin, work);
        } else if (which == "post_start_rollback") {
            casePostStartRollback(fakeBin, work);
        } else if (which == "dual_fail_halt") {
            caseDualFailHalt(fakeBin, work);
        } else if (which == "units_and_locks") {
            caseUnitsAndLocks(fakeBin, work);
        } else {
            std::fprintf(stderr, "unknown case `%s`\n", which.c_str());
            rc = 2;
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "supervision_functional (%s) failed: %s\n", which.c_str(), e.what());
        rc = 1;
    }
    // Nothing this test started is alive now (a stop is given a moment to finish); what is, is ended and fails the test.
    mark("the case ended");
    (void)nexus::test::awaitTaggedGone(gTag, {gWatchdog});
    const auto leftover = nexus::test::endProcessesTagged(gTag, {gWatchdog});
    nexus::test::endWatchdog(gWatchdog);
    mark("leftovers looked for");
    if (!leftover.empty()) {
        std::fprintf(stderr, "supervision_functional (%s): %zu process(es) the test started are still alive (ended now)\n",
                     which.c_str(), leftover.size());
        rc = 1;
    }
    removeAllSafe(work);
    if (rc == 0) {
        std::printf("supervision_functional (%s): passed\n", which.c_str());
    }
    return rc;
}
