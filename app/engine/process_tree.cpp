#include "app/engine/process_tree.h"

#include <algorithm>
#include <map>
#include <set>

#if !defined(_WIN32)
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <dirent.h>
#include <fcntl.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#endif

namespace nexus::app::engine {

namespace {

#if defined(__linux__)
// /proc/<pid>/stat: "pid (comm) state ppid ...", the start time its 22nd field. The name may hold ')' and blanks.
bool read_one(std::int64_t pid, ProcessId& out) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%lld/stat", static_cast<long long>(pid));
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[2048];
    ssize_t n = 0;
    do {
        n = ::read(fd, buf, sizeof(buf) - 1);
    } while (n < 0 && errno == EINTR);
    ::close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    const char* close = std::strrchr(buf, ')');
    if (close == nullptr) return false;
    char state = 0;
    long long ppid = 0;
    unsigned long long started = 0;
    if (std::sscanf(close + 1,
                    " %c %lld %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &state, &ppid,
                    &started) != 3) {
        return false;
    }
    out = ProcessId{pid, ppid, started};
    return true;
}
#elif defined(__APPLE__)
ProcessId row_of(const kinfo_proc& kp) {
    return ProcessId{kp.kp_proc.p_pid, kp.kp_eproc.e_ppid,
                     static_cast<std::uint64_t>(kp.kp_proc.p_starttime.tv_sec) * 1000000ULL +
                         static_cast<std::uint64_t>(kp.kp_proc.p_starttime.tv_usec)};
}
bool read_one(std::int64_t pid, ProcessId& out) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(pid)};
    kinfo_proc kp{};
    std::size_t len = sizeof(kp);
    if (::sysctl(mib, 4, &kp, &len, nullptr, 0) != 0 || len < sizeof(kp)) return false;
    out = row_of(kp);
    return true;
}
#endif

#if defined(__linux__) || defined(__APPLE__)
// Signals the process `p` names, and no other that has its number now.
bool signal_process(const ProcessId& p, int sig) {
    ProcessId now;
    if (p.pid <= 1 || !read_one(p.pid, now) || now.started != p.started) return false;
    return ::kill(static_cast<pid_t>(p.pid), sig) == 0;
}
#endif

}  // namespace

bool read_process_ids(std::vector<ProcessId>& out) {
    out.clear();
#if defined(__linux__)
    DIR* dir = ::opendir("/proc");
    if (dir == nullptr) return false;
    while (const dirent* e = ::readdir(dir)) {
        const char* n = e->d_name;
        if (*n == '\0' || std::strspn(n, "0123456789") != std::strlen(n)) continue;
        ProcessId row;
        if (read_one(std::stoll(n), row)) out.push_back(row);
    }
    ::closedir(dir);
    return true;
#elif defined(__APPLE__)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    std::vector<kinfo_proc> procs;
    // The table grows between the size's query and the read: each try asks again with room to spare.
    for (int attempt = 0; attempt < 8; ++attempt) {
        std::size_t len = 0;
        if (::sysctl(mib, 4, nullptr, &len, nullptr, 0) != 0) return false;
        procs.resize(len / sizeof(kinfo_proc) + len / sizeof(kinfo_proc) / 4 + 32);
        len = procs.size() * sizeof(kinfo_proc);
        if (::sysctl(mib, 4, procs.data(), &len, nullptr, 0) != 0) continue;
        procs.resize(len / sizeof(kinfo_proc));
        for (const kinfo_proc& kp : procs) out.push_back(row_of(kp));
        return true;
    }
    return false;
#else
    return false;
#endif
}

std::vector<ProcessId> descendants_of(const std::vector<ProcessId>& table, std::int64_t root) {
    std::multimap<std::int64_t, const ProcessId*> children;
    for (const ProcessId& p : table) children.emplace(p.ppid, &p);
    std::vector<ProcessId> found;
    std::set<std::int64_t> seen{root};
    std::int64_t at = root;
    for (std::size_t next = 0;; ++next) {
        const auto [first, last] = children.equal_range(at);
        for (auto it = first; it != last; ++it) {
            if (seen.insert(it->second->pid).second) found.push_back(*it->second);
        }
        if (next >= found.size()) return found;
        at = found[next].pid;
    }
}

std::size_t end_descendants(std::int64_t leader) {
#if defined(__linux__) || defined(__APPLE__)
    if (leader <= 1) return 0;
    (void)::kill(static_cast<pid_t>(leader), SIGSTOP);
    std::map<std::pair<std::int64_t, std::uint64_t>, ProcessId> stopped;
    // Each reading that finds a new process stops it, and a stopped one starts none, so the readings end; the bound is
    // for a table that never settles (a process past our signals that goes on forking).
    for (int round = 0; round < 256; ++round) {
        std::vector<ProcessId> table;
        if (!read_process_ids(table)) break;
        bool more = false;
        for (const ProcessId& p : descendants_of(table, leader)) {
            if (!stopped.emplace(std::make_pair(p.pid, p.started), p).second) continue;
            more = true;
            (void)signal_process(p, SIGSTOP);
        }
        if (!more) break;
    }
    std::size_t killed = 0;
    for (const auto& [id, p] : stopped) {
        (void)id;
        if (signal_process(p, SIGKILL)) ++killed;
    }
    return killed;
#else
    (void)leader;
    return 0;
#endif
}

}  // namespace nexus::app::engine
