// nexus engine, layer A5: Linux Landlock (ABI 1..8) + PR_SET_NO_NEW_PRIVS + seccomp-BPF host probe & child lockdown.
#include "internal.h"

#if defined(__linux__)

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#ifndef SYS_landlock_create_ruleset
#define SYS_landlock_create_ruleset 444
#endif
#ifndef SYS_landlock_add_rule
#define SYS_landlock_add_rule 445
#endif
#ifndef SYS_landlock_restrict_self
#define SYS_landlock_restrict_self 446
#endif
#ifndef SYS_seccomp
#if defined(__aarch64__)
#define SYS_seccomp 277
#else
#define SYS_seccomp 317
#endif
#endif

namespace nexus::app::wall::detail {

namespace {

constexpr unsigned long kLandlockCreateVersion = 1u << 0;
constexpr unsigned long kRulePathBeneath = 1;
constexpr unsigned long kRuleNetPort = 2;
constexpr std::uint64_t kNetBindTCP = 1ull << 0;
constexpr std::uint64_t kNetConnectTCP = 1ull << 1;
constexpr int kLinuxOPath =
#ifdef O_PATH
    O_PATH
#else
    0x200000
#endif
    ;

struct RulesetAttr {
    std::uint64_t fs;
    std::uint64_t net;
    std::uint64_t scope;
};

struct NetPortAttr {
    std::uint64_t access;
    std::uint64_t port;
};

int probe_landlock_abi() {
    long abi = ::syscall(SYS_landlock_create_ruleset, nullptr, 0, kLandlockCreateVersion);
    return (abi >= 1) ? static_cast<int>(abi) : 0;
}

bool probe_seccomp() {
    errno = 0;
    long r = ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, nullptr);
    return r == -1 && errno == EFAULT;
}

std::string detect_resolver_dir() {
    char buf[PATH_MAX];
    if (::realpath("/etc/resolv.conf", buf) == nullptr) return {};
    std::string p(buf);
    std::size_t sl = p.rfind('/');
    if (sl == std::string::npos || sl == 0) return {};
    std::string dir = p.substr(0, sl);
    for (const std::string& root : linux_system_roots()) {
        if (dir == root || (dir.size() > root.size() && dir.compare(0, root.size(), root) == 0 && dir[root.size()] == '/')) {
            return {};
        }
    }
    return dir;
}

// The ports a bind to port 0 is given one of: two numbers on one line. Left at 0, 0 when it does not read as that.
void read_ephemeral_range(HostCapabilities& hc) {
    const int fd = ::open("/proc/sys/net/ipv4/ip_local_port_range", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[64];
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    unsigned low = 0, high = 0;
    if (std::sscanf(buf, "%u %u", &low, &high) != 2 || low == 0 || high < low || high > 65535) return;
    hc.ephemeral_low = static_cast<std::uint16_t>(low);
    hc.ephemeral_high = static_cast<std::uint16_t>(high);
}

std::uint64_t file_mask_for_abi(int abi) {
    std::uint64_t m = (1ull << 0) | (1ull << 1) | (1ull << 2);  // execute | write_file | read_file
    if (abi >= 3) m |= (1ull << 14);                             // truncate
    if (abi >= 5) m |= (1ull << 15);                             // ioctl_dev
    return m;
}

void write_err(int fd, const char* msg) {
    if (fd >= 0 && msg != nullptr) {
        std::size_t n = std::strlen(msg);
        if (::write(fd, msg, n) < 0) {}
    }
}

bool format_proc_self_dir(char* out, std::size_t cap) {
    // Read the procfs /proc/self target directly so PID namespaces mounted over host /proc
    // resolve the exact directory entry present in the mounted procfs instance.
    char target[32];
    const ssize_t n = ::readlink("/proc/self", target, sizeof(target) - 1);
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(target)) return false;
    if (target[0] < '1' || target[0] > '9') return false;
    for (ssize_t i = 0; i < n; ++i) {
        if (target[i] < '0' || target[i] > '9') return false;
    }
    target[n] = '\0';
    static const char prefix[] = "/proc/";
    const std::size_t plen = sizeof(prefix) - 1;
    if (plen + static_cast<std::size_t>(n) + 1 > cap) return false;
    std::memcpy(out, prefix, plen);
    std::memcpy(out + plen, target, static_cast<std::size_t>(n) + 1);
    return true;
}

void format_proc_fd(int fd, char* out, std::size_t cap) {
    static const char prefix[] = "/proc/self/fd/";
    std::size_t pos = 0;
    for (std::size_t i = 0; prefix[i] != '\0' && pos + 1 < cap; ++i) out[pos++] = prefix[i];
    char digits[24];
    int d = 0;
    unsigned int v = static_cast<unsigned int>(fd);
    if (v == 0) {
        digits[d++] = '0';
    } else {
        while (v > 0 && d < 23) {
            digits[d++] = static_cast<char>('0' + (v % 10));
            v /= 10;
        }
    }
    while (d > 0 && pos + 1 < cap) out[pos++] = digits[--d];
    out[pos] = '\0';
}

bool verify_fd_matches_path(int fd, const char* expected) {
    char link_name[64];
    format_proc_fd(fd, link_name, sizeof(link_name));
    char target[PATH_MAX];
    ssize_t n = ::readlink(link_name, target, sizeof(target) - 1);
    if (n <= 0) return false;
    target[n] = '\0';
    return std::strcmp(target, expected) == 0;
}

}  // namespace

HostCapabilities probe_host_os() {
    HostCapabilities hc;
    hc.os = TargetOS::linux_os;
#if defined(__aarch64__) || defined(__arm64__)
    hc.arch = CpuArch::arm64;
#elif defined(__x86_64__)
    hc.arch = CpuArch::x86_64;
#else
    hc.arch = CpuArch::unknown;
#endif
    hc.landlock_abi = probe_landlock_abi();
    hc.landlock_available = hc.landlock_abi >= 1;
    hc.seccomp_available = probe_seccomp();
    hc.resolver_dir = detect_resolver_dir();
    read_ephemeral_range(hc);
    hc.note = "Landlock ABI " + std::to_string(hc.landlock_abi) +
              (hc.seccomp_available ? "; seccomp available" : "; no seccomp");
    return hc;
}

bool apply_kernel_wall_in_child(const WallPlan& plan, int err_fd) {
    if (plan.unwalled) return true;
    const LinuxWallPlan& lp = plan.linux_plan;
    if (lp.seccomp_required && lp.seccomp_program.empty()) {
        write_err(err_fd, "wall plan requires seccomp but carries no program\n");
        return false;
    }
    const int abi = lp.abi;
    const std::size_t attr_size = (abi >= 6) ? 24 : ((abi >= 4) ? 16 : 8);
    RulesetAttr attr{lp.handled_fs, lp.handled_net, lp.scoped};
    long ruleset_fd = ::syscall(SYS_landlock_create_ruleset, &attr, attr_size, 0);
    if (ruleset_fd < 0) {
        write_err(err_fd, "landlock_create_ruleset failed\n");
        return false;
    }

    // Procfs dentries/inodes can be evicted under cgroup or VFS dentry reclaim unless pinned by an open file
    // description; evicting a procfs inode invalidates its Landlock path_beneath rule for the lifetime of the
    // domain. Therefore, after close_all_fds_above_stderr / close_inherited_fds_except has already run, each
    // granted /proc/* rule keeps an O_PATH descriptor (moved to high fd >= 512 without FD_CLOEXEC) open across
    // execve (note: if the walled program later closes all descriptors >= 512 via closefrom, it drops its own
    // /proc/<pid> dentry pin while PlatformWallEnforcer keeps linux_proc_ro_files() pinned outside the wall).
    // Boundary note: the /proc/<pid> rule covers the initial walled PID across execve; a forked child
    // gets a new PID without its own /proc/<child_pid> Landlock rule (unless run in a private PID+procfs
    // namespace), while /proc/<initial_pid>/status and the static linux_proc_ro_files() remain readable.
    int pinned_proc_fds[32];
    std::size_t pinned_count = 0;
    auto close_pinned = [&]() noexcept {
        for (std::size_t i = 0; i < pinned_count; ++i) {
            if (pinned_proc_fds[i] >= 0) ::close(pinned_proc_fds[i]);
        }
        pinned_count = 0;
    };

    for (const LandlockRule& ru : lp.rules) {
        // Every rule path is opened without following a symlink, and must name itself: a symlink in the last
        // component (O_NOFOLLOW gives an fd on the link itself) or in any component before it (the fd's path is
        // then not the rule's) is never granted. A rule that must hold fails the wall; an optional one is skipped
        // (merged-/usr hosts make /bin, /lib and /lib64 symlinks into /usr, which has its own rule).
        const bool is_proc_rule = (ru.path == "/proc/self" || ru.path.compare(0, 6, "/proc/") == 0);
        char self_proc[48];
        const char* rule_path = ru.path.c_str();
        if (ru.path == "/proc/self") {
            if (!format_proc_self_dir(self_proc, sizeof(self_proc))) {
                close_pinned();
                ::close(static_cast<int>(ruleset_fd));
                write_err(err_fd, "landlock resolve /proc/self failed\n");
                return false;
            }
            rule_path = self_proc;
        }
        int fd = ::open(rule_path, kLinuxOPath | O_NOFOLLOW | O_CLOEXEC, 0);
        if (fd < 0) {
            if (ru.must) {
                close_pinned();
                ::close(static_cast<int>(ruleset_fd));
                write_err(err_fd, "landlock open path failed\n");
                return false;
            }
            continue;
        }
        struct stat lst{};
        const bool is_link = ::fstat(fd, &lst) != 0 || S_ISLNK(lst.st_mode);
        if (is_link || !verify_fd_matches_path(fd, rule_path)) {
            ::close(fd);
            if (ru.must) {
                close_pinned();
                ::close(static_cast<int>(ruleset_fd));
                write_err(err_fd, "landlock path is or passes through a symlink (or changed)\n");
                return false;
            }
            continue;
        }
        std::uint64_t mask = ru.access;
        if (!S_ISDIR(lst.st_mode)) mask &= file_mask_for_abi(abi);

        std::uint8_t packed[12];
        std::int32_t fd32 = static_cast<std::int32_t>(fd);
        std::memcpy(packed, &mask, 8);
        std::memcpy(packed + 8, &fd32, 4);
        long rc = ::syscall(SYS_landlock_add_rule, ruleset_fd, kRulePathBeneath, packed, 0);
        if (rc != 0) {
            ::close(fd);
            if (ru.must) {
                close_pinned();
                ::close(static_cast<int>(ruleset_fd));
                write_err(err_fd, "landlock_add_rule path failed\n");
                return false;
            }
            continue;
        }
        if (is_proc_rule) {
            int pin_fd = ::fcntl(fd, F_DUPFD, 512);
            if (pin_fd >= 0) {
                ::close(fd);
            } else {
                (void)::fcntl(fd, F_SETFD, 0);
                pin_fd = fd;
            }
            if (pinned_count < (sizeof(pinned_proc_fds) / sizeof(pinned_proc_fds[0]))) {
                pinned_proc_fds[pinned_count++] = pin_fd;
            }
        } else {
            ::close(fd);
        }
    }

    for (std::uint16_t port : lp.connect_ports) {
        NetPortAttr np{kNetConnectTCP, static_cast<std::uint64_t>(port)};
        if (::syscall(SYS_landlock_add_rule, ruleset_fd, kRuleNetPort, &np, 0) != 0) {
            close_pinned();
            ::close(static_cast<int>(ruleset_fd));
            write_err(err_fd, "landlock_add_rule net port failed\n");
            return false;
        }
    }
    for (std::uint16_t port : lp.bind_ports) {
        NetPortAttr np{kNetBindTCP, static_cast<std::uint64_t>(port)};
        if (::syscall(SYS_landlock_add_rule, ruleset_fd, kRuleNetPort, &np, 0) != 0) {
            close_pinned();
            ::close(static_cast<int>(ruleset_fd));
            write_err(err_fd, "landlock_add_rule bind port failed\n");
            return false;
        }
    }

    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        close_pinned();
        ::close(static_cast<int>(ruleset_fd));
        write_err(err_fd, "prctl PR_SET_NO_NEW_PRIVS failed\n");
        return false;
    }
    if (::syscall(SYS_landlock_restrict_self, ruleset_fd, 0) != 0) {
        close_pinned();
        ::close(static_cast<int>(ruleset_fd));
        write_err(err_fd, "landlock_restrict_self failed\n");
        return false;
    }
    ::close(static_cast<int>(ruleset_fd));

    if (!lp.seccomp_program.empty()) {
        struct sock_fprog prog{};
        prog.len = static_cast<unsigned short>(lp.seccomp_program.size());
        prog.filter = const_cast<struct sock_filter*>(
            reinterpret_cast<const struct sock_filter*>(lp.seccomp_program.data()));
        if (::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) != 0) {
            close_pinned();
            write_err(err_fd, "seccomp filter install failed\n");
            return false;
        }
    }
    return true;
}

}  // namespace nexus::app::wall::detail

#endif
