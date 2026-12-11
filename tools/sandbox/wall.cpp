#include "sandbox.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

namespace sandbox {

namespace {

std::vector<char*> make_cstr_array(std::vector<std::string>& storage) {
    std::vector<char*> ptrs;
    ptrs.reserve(storage.size() + 1);
    for (auto& s : storage) {
        ptrs.push_back(s.data());
    }
    ptrs.push_back(nullptr);
    return ptrs;
}

}  // namespace

#if defined(__linux__)

namespace {

constexpr long kSysCreateRuleset = 444;
constexpr long kSysAddRule = 445;
constexpr long kSysRestrictSelf = 446;
constexpr unsigned long kRuleTypePath = 1;
constexpr unsigned long kRuleTypeNetPort = 2;
constexpr unsigned long kSecModeFilter = 1;

struct RulesetAttr {
    std::uint64_t fs = 0;
    std::uint64_t net = 0;
    std::uint64_t scope = 0;
};

struct NetPortAttr {
    std::uint64_t access = 0;
    std::uint64_t port = 0;
};

std::size_t attr_size(int abi) {
    if (abi >= 6) return 24;
    if (abi >= 4) return 16;
    return 8;
}

std::pair<int, bool> landlock_abi() {
    const long n = ::syscall(kSysCreateRuleset, nullptr, 0, 1);
    if (n < 1) {
        return {static_cast<int>(n), false};
    }
    return {static_cast<int>(n), true};
}

LinuxHost probe_linux_host() {
    const auto [abi, ok] = landlock_abi();
    LinuxHost h;
    h.landlock = ok;
    h.abi = ok ? abi : 0;
    h.seccomp = seccomp_available();
    h.resolver_dir = resolver_dir_of("/etc/resolv.conf");
    return h;
}

int install_seccomp(FilterOpts opts) {
    const ArchNums* arch = native_arch();
    if (!arch) return ENOSYS;
    const auto filter = build_filter(*arch, opts);
    std::vector<struct sock_filter> kf(filter.size());
    for (std::size_t i = 0; i < filter.size(); ++i) {
        kf[i].code = filter[i].code;
        kf[i].jt = filter[i].jt;
        kf[i].jf = filter[i].jf;
        kf[i].k = filter[i].k;
    }
    struct sock_fprog prog {};
    prog.len = static_cast<unsigned short>(kf.size());
    prog.filter = kf.data();
    if (::syscall(SYS_seccomp, kSecModeFilter, 0, &prog) != 0) {
        return errno;
    }
    return 0;
}

bool add_path(int ruleset_fd, const Rule& ru, int abi, std::string& err) {
    const int fd = ::open(ru.path.c_str(), O_PATH | O_CLOEXEC);
    if (fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    if (ru.must) {
        std::string still_err;
        if (!still_at(fd, ru.path, still_err)) {
            err = still_err;
            ::close(fd);
            return false;
        }
    }
    std::uint64_t mask = ru.mask;
    struct stat st {};
    if (::fstat(fd, &st) == 0 && !S_ISDIR(st.st_mode)) {
        mask &= file_mask(abi);
    }
    std::uint8_t path_beneath[12];
    const std::int32_t fd32 = static_cast<std::int32_t>(fd);
    std::memcpy(path_beneath, &mask, 8);
    std::memcpy(path_beneath + 8, &fd32, 4);
    const long rc = ::syscall(kSysAddRule, ruleset_fd, kRuleTypePath, path_beneath, 0);
    const int saved = errno;
    ::close(fd);
    if (rc != 0) {
        err = std::strerror(saved);
        return false;
    }
    return true;
}

}  // namespace

const char* backend_name() { return "landlock"; }

const ArchNums* native_arch() {
#if defined(__x86_64__)
    return find_arch("amd64");
#elif defined(__aarch64__)
    return find_arch("arm64");
#else
    return nullptr;
#endif
}

bool seccomp_available() {
    if (!native_arch()) return false;
    return ::syscall(SYS_seccomp, kSecModeFilter, 0, nullptr) != 0 && errno == EFAULT;
}

bool still_at(int fd, const std::string& path, std::string& err) {
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    char buf[4096];
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof(buf) - 1);
    if (n < 0) {
        err = std::string("what was opened could not be named: ") + std::strerror(errno);
        return false;
    }
    const std::string got(buf, static_cast<std::size_t>(n));
    if (got != path) {
        err = "it is now " + got + ": it changed after it was checked";
        return false;
    }
    return true;
}

CheckResult wall_check() {
    const LinuxHost h = probe_linux_host();
    if (!h.landlock) {
        return {false, "-", false, "",
                "no landlock in this kernel: below 5.13, not compiled in, or not in the boot-time lsm= list"};
    }
    const std::string abi_str = std::to_string(h.abi);
    if (!h.seccomp) {
        return {false, abi_str, false, "",
                "no seccomp filter mode in this kernel, so the unix-socket escape cannot be closed and every run is refused"};
    }
    if (h.abi < kMinABI) {
        return {false, abi_str, false, "",
                "landlock abi " + abi_str + " is below " + std::to_string(kMinABI) +
                    " (kernel 6.12), so the command's signals cannot be kept inside the wall and every run is refused"};
    }
    return {true, abi_str, true,
            "landlock abi " + abi_str +
                "; seccomp available; net-deny landlock_tcp+seccomp; signals and abstract unix sockets scoped to the wall",
            ""};
}

std::vector<Refusal> exec_wall(const Wall& w, const std::vector<std::string>& env) {
    std::vector<Refusal> bad;
    auto plan = plan_linux(w, probe_linux_host(), bad);
    if (!plan) return bad;

    RulesetAttr attr{plan->rs.fs, plan->rs.net, plan->rs.scope};
    const int fd = static_cast<int>(::syscall(kSysCreateRuleset, &attr, attr_size(plan->abi), 0));
    if (fd < 0) {
        return {refuse("sandbox_failed",
                       "the landlock ruleset could not be created at abi " + std::to_string(plan->abi) +
                           ": " + std::strerror(errno))};
    }

    for (const auto& ru : plan->rs.rules) {
        std::string err;
        if (!add_path(fd, ru, plan->abi, err) && ru.must) {
            ::close(fd);
            return {refuse("sandbox_failed", ru.path + " could not be added to the landlock ruleset: " + err)};
        }
    }
    for (std::uint16_t port : plan->rs.connect_ports) {
        NetPortAttr np{kNetConnectTCP, static_cast<std::uint64_t>(port)};
        if (::syscall(kSysAddRule, fd, kRuleTypeNetPort, &np, 0) != 0) {
            const int saved = errno;
            ::close(fd);
            return {refuse("sandbox_failed",
                           "--net-allow port " + std::to_string(port) +
                               " could not be added: " + std::strerror(saved))};
        }
    }

    std::string fd_err;
    if (!close_inherited_fds(fd_dir(), fd_err)) {
        ::close(fd);
        return {refuse("sandbox_failed", "inherited descriptors could not be closed: " + fd_err)};
    }
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        const int saved = errno;
        ::close(fd);
        return {refuse("sandbox_failed", std::string("no_new_privs: ") + std::strerror(saved))};
    }
    if (::syscall(kSysRestrictSelf, fd, 0, 0) != 0) {
        const int saved = errno;
        ::close(fd);
        return {refuse("sandbox_failed",
                       "landlock_restrict_self at abi " + std::to_string(plan->abi) +
                           ": " + std::strerror(saved))};
    }
    ::close(fd);

    if (const int sc_err = install_seccomp(plan->filter); sc_err != 0) {
        return {refuse("sandbox_failed",
                       std::string("the seccomp filter could not be installed: ") + std::strerror(sc_err))};
    }

    std::vector<std::string> argv_storage = w.argv;
    std::vector<std::string> env_storage = env;
    auto argv_ptrs = make_cstr_array(argv_storage);
    auto env_ptrs = make_cstr_array(env_storage);
    ::execve(w.command.c_str(), argv_ptrs.data(), env_ptrs.data());
    return {refuse("sandbox_failed", w.command + " could not be started inside the wall: " + std::strerror(errno))};
}

#elif defined(__APPLE__)

namespace {

bool sandbox_exec_path(std::string& path) {
    path = "/usr/bin/sandbox-exec";
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) && (st.st_mode & 0111) != 0;
}

bool darwin_plan(const Wall& w, std::string& bin, std::string& text,
                 std::vector<std::string>& params, std::vector<Refusal>& bad) {
    if (!sandbox_exec_path(bin)) {
        bad.push_back(refuse("no_sandbox",
                             "sandbox-exec is not available; this tool does not run a command it cannot contain"));
        return false;
    }
    std::string err;
    if (!darwin_profile(w, text, params, err)) {
        bad.push_back(refuse("sandbox_failed", "the profile could not be generated: " + err));
        return false;
    }
    return true;
}

}  // namespace

const char* backend_name() { return "sandbox-exec"; }

CheckResult wall_check() {
    std::string bin;
    if (!sandbox_exec_path(bin)) {
        return {false, "-", false, "", "sandbox-exec is not at /usr/bin/sandbox-exec"};
    }
    int pipefd[2] = {-1, -1};
    if (::pipe(pipefd) != 0) {
        return {false, "-", false, "", std::string("pipe failed: ") + std::strerror(errno)};
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        const int saved = errno;
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return {false, "-", false, "", std::string("fork failed: ") + std::strerror(saved)};
    }
    if (pid == 0) {
        ::close(pipefd[0]);
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::dup2(pipefd[1], STDERR_FILENO);
        ::close(pipefd[1]);
        std::vector<std::string> argv_s = {bin, "-p", "(version 1)(allow default)", "/usr/bin/true"};
        auto argv_p = make_cstr_array(argv_s);
        char* empty_env[] = {nullptr};
        ::execve(bin.c_str(), argv_p.data(), empty_env);
        ::_exit(127);
    }
    ::close(pipefd[1]);
    std::string out;
    char buf[512];
    while (true) {
        const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
        if (n > 0) {
            out.append(buf, buf + n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    ::close(pipefd[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return {false, "-", false, "",
                "sandbox-exec cannot apply a profile here: exit " +
                    std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1) + ": " + out};
    }
    return {true, "-", true, "the wall is the profile it applies (" + bin + ")", ""};
}

std::vector<Refusal> exec_wall(const Wall& w, const std::vector<std::string>& env) {
    std::string bin, text;
    std::vector<std::string> params;
    std::vector<Refusal> bad;
    if (!darwin_plan(w, bin, text, params, bad)) {
        return bad;
    }
    std::vector<std::string> argv_storage = {"sandbox-exec", "-p", text};
    for (const auto& kv : params) {
        argv_storage.push_back("-D");
        argv_storage.push_back(kv);
    }
    argv_storage.push_back("--");
    argv_storage.insert(argv_storage.end(), w.argv.begin(), w.argv.end());

    std::string fd_err;
    if (!close_inherited_fds(fd_dir(), fd_err)) {
        return {refuse("sandbox_failed", "inherited descriptors could not be closed: " + fd_err)};
    }
    std::vector<std::string> env_storage = env;
    auto argv_ptrs = make_cstr_array(argv_storage);
    auto env_ptrs = make_cstr_array(env_storage);
    ::execve(bin.c_str(), argv_ptrs.data(), env_ptrs.data());
    return {refuse("sandbox_failed", bin + " could not be started: " + std::strerror(errno))};
}

#else

const char* backend_name() { return "none"; }

CheckResult wall_check() {
    return {false, "-", false, "", "no wall on this platform: macOS sandbox-exec and Linux Landlock only"};
}

std::vector<Refusal> exec_wall(const Wall&, const std::vector<std::string>&) {
    return {refuse("no_sandbox", "no wall on this platform; this tool does not run a command it cannot contain")};
}

#endif

}  // namespace sandbox
