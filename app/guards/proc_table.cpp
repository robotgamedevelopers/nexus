#include "proc_table.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/types.h>
#elif defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace nexus::guards {

namespace {

/** All the command lines one reading takes, as v1 took of ps: past it the table is refused, whoever filled it. */
[[maybe_unused]] constexpr size_t kMaxTableArgs = 64u << 20;

/** NUL-separated words as one command line, blanks between, trailing blanks dropped. */
[[maybe_unused]] std::string joined(const char* p, size_t n) {
    std::string out(p, n);
    for (char& c : out) {
        if (c == '\0') c = ' ';
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

#if defined(__APPLE__)

std::string args_of(pid_t pid, const std::string& name) {
    int max_mib[2] = {CTL_KERN, KERN_ARGMAX};
    int argmax = 0;
    size_t size = sizeof(argmax);
    if (sysctl(max_mib, 2, &argmax, &size, nullptr, 0) != 0 || argmax <= 0) return name;
    std::vector<char> buf(static_cast<size_t>(argmax));
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, static_cast<int>(pid)};
    size = buf.size();
    if (sysctl(mib, 3, buf.data(), &size, nullptr, 0) != 0 || size < sizeof(int)) return name;
    int argc = 0;
    std::memcpy(&argc, buf.data(), sizeof(int));
    size_t i = sizeof(int);
    while (i < size && buf[i] != '\0') ++i;  // the executable's path
    while (i < size && buf[i] == '\0') ++i;  // its padding
    const size_t start = i;
    for (int n = 0; n < argc && i < size; ++n) {
        while (i < size && buf[i] != '\0') ++i;
        if (i < size) ++i;
    }
    const std::string out = joined(buf.data() + start, i - start);
    return out.empty() ? name : out;
}

bool read_table(std::vector<ProcRow>& out, std::string& why) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    std::vector<kinfo_proc> procs;
    // The table grows between the size query and the read; each try asks again with room to spare.
    for (int attempt = 0; attempt < 8; ++attempt) {
        size_t len = 0;
        if (sysctl(mib, 4, nullptr, &len, nullptr, 0) != 0) break;
        len += len / 4 + 32 * sizeof(kinfo_proc);
        procs.resize(len / sizeof(kinfo_proc));
        if (sysctl(mib, 4, procs.data(), &len, nullptr, 0) == 0) {
            procs.resize(len / sizeof(kinfo_proc));
            size_t held = 0;
            for (const auto& kp : procs) {
                ProcRow r;
                r.pid = kp.kp_proc.p_pid;
                r.ppid = kp.kp_eproc.e_ppid;
                r.name = std::string(kp.kp_proc.p_comm, strnlen(kp.kp_proc.p_comm, sizeof(kp.kp_proc.p_comm)));
                r.args = args_of(kp.kp_proc.p_pid, r.name);
                held += r.args.size();
                if (held > kMaxTableArgs) {
                    why = "process_table";
                    return false;
                }
                out.push_back(std::move(r));
            }
            return true;
        }
        if (errno != ENOMEM) break;
    }
    why = "process_table";
    return false;
}

#elif defined(__linux__)

bool read_file(const std::string& path, std::string& out) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    out.clear();
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return true;
}

bool read_table(std::vector<ProcRow>& out, std::string& why) {
    DIR* dir = ::opendir("/proc");
    if (dir == nullptr) {
        why = "process_table";
        return false;
    }
    size_t held = 0;
    while (const dirent* e = ::readdir(dir)) {
        const char* n = e->d_name;
        if (*n == '\0' || std::strspn(n, "0123456789") != std::strlen(n)) continue;
        std::string stat;
        if (!read_file(std::string("/proc/") + n + "/stat", stat)) continue;  // ended between reads
        // "pid (comm) state ppid ...": the name may hold spaces and parentheses, so it ends at the last ')'.
        const size_t open = stat.find('(');
        const size_t close = stat.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close < open) continue;
        ProcRow r;
        r.pid = std::stoll(n);
        r.name = stat.substr(open + 1, close - open - 1);
        const char* rest = stat.c_str() + close + 1;
        char state = 0;
        long long ppid = 0;
        if (std::sscanf(rest, " %c %lld", &state, &ppid) != 2) continue;
        r.ppid = ppid;
        std::string cmdline;
        r.args = read_file(std::string("/proc/") + n + "/cmdline", cmdline) ? joined(cmdline.data(), cmdline.size()) : "";
        if (r.args.empty()) r.args = r.name;
        held += r.args.size();
        if (held > kMaxTableArgs) {
            ::closedir(dir);
            why = "process_table";
            return false;
        }
        out.push_back(std::move(r));
    }
    ::closedir(dir);
    return true;
}

#else

bool read_table(std::vector<ProcRow>&, std::string& why) {
    why = "process_table";
    return false;
}

#endif

}  // namespace

bool read_process_table(std::vector<ProcRow>& out, std::string& why) {
    out.clear();
    return read_table(out, why);
}

}  // namespace nexus::guards
