// What a functional test leaves running, and ending it (tests/server/supervision_functional.cpp, handover_functional.cpp,
// takeover_functional.cpp). A test starts supervisors and servers in groups of their own, so killing the one process it
// holds (or its group) strands what that process started: on 2026-11-30 to 12-01 runs of supervision_functional_swap_keeps_current
// from several benches left nexus-server processes (parent 1) serving /tmp/nexus-sup-* on the macbook and hetzner2, started
// by a case that failed or was cut at its limit.
//
// A test names its tag: the last part of its work directory and a slash (`nexus-sup-<hash>-swap_keeps_current/`), which
// every command line of what it starts holds (`--dir <work>/srv`, `<work>/srv/builds/...`) and no other test's does.
// processesTagged lists the processes whose command line holds it, never the test itself, its ancestors or the pids it
// excludes; endProcessesTagged ends exactly those, by pid, with TERM and then KILL. watchdog starts a shell in a group of its
// own that does the same once the test's pid is gone, whatever ended the test (a failure, the limit, the runner's SIGKILL).
// Pure POSIX: `ps`, `kill`, `sh`.
#pragma once

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <chrono>
#include <unistd.h>
#include <utility>
#include <vector>

extern char** environ;

namespace nexus::test {

struct Tagged {
    pid_t pid = 0;
    std::string command;
};

inline std::vector<Tagged> processesTagged(const std::string& tag, const std::set<pid_t>& excluded = {}) {
    std::vector<Tagged> found;
    if (tag.empty()) return found;
    FILE* ps = ::popen("/bin/ps -axo pid=,ppid=,command= 2>/dev/null", "r");
    if (ps == nullptr) return found;
    std::map<pid_t, pid_t> parent;
    std::vector<Tagged> matching;
    char line[8192];
    while (std::fgets(line, sizeof line, ps) != nullptr) {
        long pid = 0;
        long ppid = 0;
        int used = 0;
        if (std::sscanf(line, " %ld %ld %n", &pid, &ppid, &used) < 2 || used <= 0) continue;
        parent[static_cast<pid_t>(pid)] = static_cast<pid_t>(ppid);
        const std::string command(line + used);
        if (command.find(tag) != std::string::npos) matching.push_back({static_cast<pid_t>(pid), command});
    }
    ::pclose(ps);
    std::set<pid_t> skip = excluded;
    for (pid_t p = ::getpid(); p > 1 && !skip.count(p);) {
        skip.insert(p);
        const auto up = parent.find(p);
        if (up == parent.end()) break;
        p = up->second;
    }
    for (const Tagged& t : matching) {
        if (!skip.count(t.pid)) found.push_back(t);
    }
    return found;
}

// What the tag names, given time to finish a stop: once the processes are listed, each is watched by pid (no second
// listing) until all have exited, or until none has exited for `stallMs` (a process that is ending ends within it; one
// left serving never does), or `limitMs` has passed. The ones still alive, which endProcessesTagged then ends. Until
// 2026-12-04 supervision_functional listed the processes every 100 ms for 5 s whatever happened, and each listing ran `ps`: a run
// that left a process (supervision_functional_abandoned_leaks_detected) spent 8 s there on a busy bench.
inline std::vector<Tagged> awaitTaggedGone(const std::string& tag, const std::set<pid_t>& excluded = {},
                                           int stallMs = 1000, int limitMs = 5000) {
    std::vector<Tagged> alive = processesTagged(tag, excluded);
    const auto now = [] { return std::chrono::steady_clock::now(); };
    const auto start = now();
    auto lastExit = start;
    while (!alive.empty()) {
        const std::size_t before = alive.size();
        std::erase_if(alive, [](const Tagged& t) { return ::kill(t.pid, 0) != 0 && errno == ESRCH; });
        if (alive.size() != before) lastExit = now();
        if (alive.empty() || now() - lastExit >= std::chrono::milliseconds(stallMs) ||
            now() - start >= std::chrono::milliseconds(limitMs))
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return alive;
}

// TERM, a few seconds' grace, then KILL, each by exact pid. Returns what it found; says each on stderr.
inline std::vector<Tagged> endProcessesTagged(const std::string& tag, const std::set<pid_t>& excluded = {}) {
    const std::vector<Tagged> first = processesTagged(tag, excluded);
    for (const Tagged& t : first) {
        std::fprintf(stderr, "leftover: pid %ld still alive: %.200s\n", static_cast<long>(t.pid), t.command.c_str());
        ::kill(t.pid, SIGTERM);
    }
    for (int i = 0; i < 30 && !first.empty(); ++i) {
        bool any = false;
        for (const Tagged& t : first) any = any || ::kill(t.pid, 0) == 0;
        if (!any) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    for (const Tagged& t : first) {
        if (::kill(t.pid, 0) == 0) ::kill(t.pid, SIGKILL);
    }
    return first;
}

// A shell, in a group of its own, that waits for `testPid` to be gone and then ends what the tag names (the same
// TERM, then KILL, by exact pid). Returns its pid, or -1. The test ends it (endWatchdog) when it finishes.
inline pid_t watchdog(pid_t testPid, const std::string& tag) {
    static const char* script =
        "t=$1; tag=$2\n"
        "while kill -0 \"$t\" 2>/dev/null; do sleep 1; done\n"
        "for sig in TERM KILL; do\n"
        "  for p in $(/bin/ps -axo pid=,ppid=,command= | awk -v tag=\"$tag\" -v me=$$ "
        "'index($0, tag) && $1 != me && $2 != me {print $1}'); do kill -$sig \"$p\" 2>/dev/null; done\n"
        "  sleep 2\n"
        "done\n";
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    std::string a0 = "/bin/sh", a1 = "-c", a2 = script, a3 = "watchdog", a4 = std::to_string(testPid), a5 = tag;
    char* argv[] = {a0.data(), a1.data(), a2.data(), a3.data(), a4.data(), a5.data(), nullptr};
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, "/bin/sh", &files, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&files);
    return rc == 0 ? pid : -1;
}

inline void endWatchdog(pid_t pid) {
    if (pid <= 0) return;
    ::kill(pid, SIGKILL);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
}

} // namespace nexus::test
