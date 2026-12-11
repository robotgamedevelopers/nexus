// nexus-wall-exec: minimal Linux Landlock + PR_SET_NO_NEW_PRIVS + seccomp-BPF wrapper binary.
// Invoked as:
//   nexus-wall-exec --plan <NXWALL1...> -- <abs_binary> [args...]
//   nexus-wall-exec --plan-fd <fd>      -- <abs_binary> [args...]
// Fails closed (exit 126) on any invalid argument, corrupt plan, non-absolute target, or kernel lockdown failure.
#include "internal.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__linux__)
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

extern char** environ;

namespace {

bool read_all_fd(int fd, std::string& out) {
    out.clear();
    char buf[4096];
    constexpr std::size_t kMaxPlanBytes = 1024u * 1024u;
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) break;
        if (out.size() + static_cast<std::size_t>(n) > kMaxPlanBytes) return false;
        out.append(buf, static_cast<std::size_t>(n));
    }
    return true;
}

void close_all_fds_above_stderr(const std::vector<int>& keep_fds) {
    std::vector<int> kept;
    kept.reserve(keep_fds.size());
    for (int fd : keep_fds) {
        if (fd >= 3) kept.push_back(fd);
    }
    std::sort(kept.begin(), kept.end());
    kept.erase(std::unique(kept.begin(), kept.end()), kept.end());

#if defined(__NR_close_range)
    bool cr_ok = true;
    unsigned int lo = 3u;
    for (int k : kept) {
        const unsigned int ku = static_cast<unsigned int>(k);
        if (lo < ku) {
            if (::syscall(__NR_close_range, lo, ku - 1u, 0u) != 0) {
                cr_ok = false;
                break;
            }
        }
        if (ku >= lo) lo = ku + 1u;
    }
    if (cr_ok && ::syscall(__NR_close_range, lo, ~0u, 0u) == 0) {
        return;
    }
#endif
    // Fallback if close_range is unavailable: collect all open fds first, close the directory
    // stream, and only then close unlisted fds (never mutating /proc/self/fd mid-readdir).
    DIR* d = ::opendir("/proc/self/fd");
    if (d != nullptr) {
        const int dfd = ::dirfd(d);
        std::vector<int> to_close;
        while (struct dirent* ent = ::readdir(d)) {
            if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
            char* endp = nullptr;
            errno = 0;
            const long fd = std::strtol(ent->d_name, &endp, 10);
            if (errno == 0 && endp && *endp == '\0' && fd >= 3 && fd <= INT_MAX && fd != dfd &&
                !std::binary_search(kept.begin(), kept.end(), static_cast<int>(fd))) {
                to_close.push_back(static_cast<int>(fd));
            }
        }
        ::closedir(d);
        for (int fd : to_close) ::close(fd);
        return;
    }
    const long max_fd = ::sysconf(_SC_OPEN_MAX);
    const int lim = (max_fd > 3 && max_fd < 65536) ? static_cast<int>(max_fd) : 4096;
    for (int fd = 3; fd < lim; ++fd) {
        if (!std::binary_search(kept.begin(), kept.end(), fd)) ::close(fd);
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string plan_text;
    bool have_plan = false;
    int plan_fd = -1;
    int sep = -1;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--") == 0) {
            sep = i;
            break;
        }
        if (std::strcmp(argv[i], "--plan") == 0 && i + 1 < argc) {
            plan_text = argv[++i];
            have_plan = true;
        } else if (std::strcmp(argv[i], "--plan-fd") == 0 && i + 1 < argc) {
            char* endp = nullptr;
            errno = 0;
            const long fd_val = std::strtol(argv[++i], &endp, 10);
            if (errno != 0 || !endp || *endp != '\0' || fd_val < 3 || fd_val > 100000) {
                std::fprintf(stderr, "nexus-wall-exec: invalid --plan-fd\n");
                return 126;
            }
            plan_fd = static_cast<int>(fd_val);
        } else {
            std::fprintf(stderr, "nexus-wall-exec: unknown argument '%s'\n", argv[i]);
            return 126;
        }
    }

    if (sep < 0 || sep + 1 >= argc) {
        std::fprintf(stderr, "nexus-wall-exec: missing '-- <abs_binary>'\n");
        return 126;
    }

    if (plan_fd >= 0) {
        const bool ok = read_all_fd(plan_fd, plan_text);
        ::close(plan_fd);
        if (!ok) {
            std::fprintf(stderr, "nexus-wall-exec: failed reading --plan-fd\n");
            return 126;
        }
        have_plan = true;
    }

    if (!have_plan || plan_text.empty()) {
        std::fprintf(stderr, "nexus-wall-exec: missing wall plan\n");
        return 126;
    }


    const char* target = argv[sep + 1];
    if (target == nullptr || target[0] != '/') {
        std::fprintf(stderr, "nexus-wall-exec: target binary must be an absolute path\n");
        return 126;
    }

    nexus::app::wall::WallPlan plan;
    plan.os = nexus::app::wall::TargetOS::linux_os;
    plan.unwalled = false;
    std::string perr;
    if (!nexus::app::wall::deserialize_linux_plan(plan_text, plan.linux_plan, &perr)) {
        std::fprintf(stderr, "nexus-wall-exec: invalid plan: %s\n", perr.c_str());
        return 126;
    }

    // Close every inherited fd > 2 except caller-named keep_fds (dial_fds); plan_fd is already closed above.
    close_all_fds_above_stderr(plan.linux_plan.keep_fds);

    if (!nexus::app::wall::detail::apply_kernel_wall_in_child(plan, STDERR_FILENO)) {
        std::fprintf(stderr, "nexus-wall-exec: failed to apply Linux Landlock/seccomp wall\n");
        return 126;
    }

    struct sigaction sa_pipe{};
    sa_pipe.sa_handler = SIG_DFL;
    sigemptyset(&sa_pipe.sa_mask);
    sa_pipe.sa_flags = 0;
    (void)::sigaction(SIGPIPE, &sa_pipe, nullptr);

    std::vector<char*> target_argv;
    for (int i = sep + 1; i < argc; ++i) target_argv.push_back(argv[i]);
    target_argv.push_back(nullptr);

    ::execve(target_argv[0], target_argv.data(), environ);
    std::fprintf(stderr, "nexus-wall-exec: execve('%s') failed: errno %d\n", target_argv[0], errno);
    return 126;
}
#else
int main() {
    std::fprintf(stderr, "nexus-wall-exec: Linux-only helper binary\n");
    return 126;
}
#endif
