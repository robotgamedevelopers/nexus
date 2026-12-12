// nexus engine, layer A5: macOS Seatbelt (/usr/bin/sandbox-exec) host probe & execution setup.
#include "internal.h"

#if defined(__APPLE__)

#include <TargetConditionals.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace nexus::app::wall::detail {

namespace {

bool is_exec_file(const char* p) {
    struct stat st{};
    return ::stat(p, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111) != 0;
}

std::string real_dir_if_valid(const std::string& p) {
    char buf[PATH_MAX];
    if (::realpath(p.c_str(), buf) == nullptr) return {};
    struct stat st{};
    if (::stat(buf, &st) != 0 || !S_ISDIR(st.st_mode)) return {};
    return std::string(buf);
}

std::vector<std::string> detect_xcode_opt_roots() {
#if TARGET_OS_IPHONE
    return {};
#else
    char buf[PATH_MAX];
    ssize_t n = ::readlink("/var/db/xcode_select_link", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    std::string target(buf);
    if (target.empty() || target[0] != '/') target = "/var/db/" + target;
    std::string resolved = real_dir_if_valid(target);
    if (resolved.empty()) return {};
    const std::string suffix = "/Developer";
    if (resolved.size() > suffix.size() && resolved.compare(resolved.size() - suffix.size(), suffix.size(), suffix) == 0) {
        resolved.erase(resolved.size() - suffix.size());
    }
    if (resolved == "/") return {};
    for (char ch : resolved) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20u || c == 0x7fu || ch == '"' || ch == '\\' || ch == '(' || ch == ')') return {};
    }
    for (const std::string& r : darwin_system_roots()) {
        if (resolved == r || (resolved.size() > r.size() && resolved.compare(0, r.size(), r) == 0 && resolved[r.size()] == '/')) {
            return {};
        }
    }
    return {resolved};
#endif
}

bool probe_sandbox_exec(std::string& note) {
#if TARGET_OS_IPHONE
    note = "iOS target: sandbox-exec unavailable";
    return false;
#else
    if (!is_exec_file("/usr/bin/sandbox-exec")) {
        note = "/usr/bin/sandbox-exec missing";
        return false;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        note = "fork failed probing sandbox-exec";
        return false;
    }
    if (pid == 0) {
        int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            if (devnull > 2) ::close(devnull);
        }
        const char* argv[] = {"sandbox-exec", "-p", "(version 1)(allow default)", "/usr/bin/true", nullptr};
        const char* envp[] = {"PATH=/usr/bin:/bin", nullptr};
        ::execve("/usr/bin/sandbox-exec", const_cast<char* const*>(argv), const_cast<char* const*>(envp));
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        note = "Seatbelt /usr/bin/sandbox-exec available";
        return true;
    }
    note = "sandbox-exec rejected test profile (already sandboxed?)";
    return false;
#endif
}

}  // namespace

HostCapabilities probe_host_os() {
    HostCapabilities hc;
    hc.os = TargetOS::macos;
#if defined(__aarch64__) || defined(__arm64__)
    hc.arch = CpuArch::arm64;
#elif defined(__x86_64__)
    hc.arch = CpuArch::x86_64;
#else
    hc.arch = CpuArch::unknown;
#endif
    hc.sandbox_exec_available = probe_sandbox_exec(hc.note);
    hc.darwin_opt_roots = detect_xcode_opt_roots();
    return hc;
}

bool apply_kernel_wall_in_child(const WallPlan&, int) { return true; }

}  // namespace nexus::app::wall::detail

#endif
