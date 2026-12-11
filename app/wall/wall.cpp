// nexus engine, layer A5: public runner and POSIX spawn orchestration (fork, clean FDs, wall setup, wait).
#include "internal.h"

#if !defined(_WIN32)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <limits>
#include <sstream>
#include <cstring>
#include <string>
#include <vector>

namespace nexus::app::wall {

#if !defined(__APPLE__) && !defined(__linux__)
namespace detail {
HostCapabilities probe_host_os() {
    HostCapabilities hc;
    hc.note = "unsupported OS";
    return hc;
}
bool apply_kernel_wall_in_child(const WallPlan& plan, int) { return plan.unwalled; }
}  // namespace detail
#endif

HostCapabilities probe_host_wall() { return detail::probe_host_os(); }

namespace {

#if !defined(_WIN32)
bool is_kept_fd(int fd, const int* sorted_keep, std::size_t keep_count) noexcept {
    for (std::size_t i = 0; i < keep_count; ++i) {
        if (sorted_keep[i] == fd) return true;
        if (sorted_keep[i] > fd) break;
    }
    return false;
}

void close_inherited_fds_except(const int* sorted_keep, std::size_t keep_count) noexcept {
#if defined(__linux__) && defined(SYS_close_range)
    {
        unsigned int cur = 3u;
        bool ok = true;
        for (std::size_t i = 0; i < keep_count; ++i) {
            const int kfd = sorted_keep[i];
            if (kfd < 3) continue;
            const auto uk = static_cast<unsigned int>(kfd);
            if (cur < uk) {
                if (::syscall(SYS_close_range, cur, uk - 1u, 0u) != 0) {
                    ok = false;
                    break;
                }
            }
            cur = uk + 1u;
        }
        if (ok && cur <= ~0u) {
            if (::syscall(SYS_close_range, cur, ~0u, 0u) == 0) {
                return;
            }
        }
    }
#endif
    // Fallback 1: enumerate /proc/self/fd (Linux) or /dev/fd (macOS/POSIX) so arbitrarily high FDs are closed.
    const char* const fd_dirs[] = {"/proc/self/fd", "/dev/fd"};
    for (const char* dpath : fd_dirs) {
        DIR* dp = ::opendir(dpath);
        if (dp == nullptr) continue;
        const int dfd = ::dirfd(dp);
        std::vector<int> to_close;
        while (struct dirent* de = ::readdir(dp)) {
            if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
            long v = 0;
            bool digits = true;
            for (const char* p = de->d_name; *p != '\0'; ++p) {
                if (*p < '0' || *p > '9' || v > (INT_MAX / 10)) {
                    digits = false;
                    break;
                }
                v = v * 10 + (*p - '0');
            }
            if (!digits) continue;
            const int fd = static_cast<int>(v);
            if (fd < 3 || fd == dfd || is_kept_fd(fd, sorted_keep, keep_count)) continue;
            to_close.push_back(fd);
        }
        ::closedir(dp);
        for (int fd : to_close) {
            (void)::close(fd);
        }
        return;
    }

    // Fallback 2: full RLIMIT_NOFILE sweep (never truncating at 1024).
    long max_fd = ::sysconf(_SC_OPEN_MAX);
    struct rlimit rl{};
    if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
        max_fd = static_cast<long>(rl.rlim_cur);
    }
    if (max_fd < 4096) max_fd = 4096;
    if (max_fd > 1048576) max_fd = 1048576;
    for (int fd = 3; fd < static_cast<int>(max_fd); ++fd) {
        if (is_kept_fd(fd, sorted_keep, keep_count)) continue;
        (void)::close(fd);
    }
}

void set_cloexec(int fd) {
    if (fd >= 0) (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
}

void read_available(int fd, std::string& dst, bool& open_flag) {
    char buf[4096];
    ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n > 0) {
        dst.append(buf, static_cast<std::size_t>(n));
    } else if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
        ::close(fd);
        open_flag = false;
    }
}
#endif

}  // namespace

RunResult run_walled(const WallPolicySpec& spec, const SecretDetector& detector, bool capture_output,
                     WallObserver* observer) {
    const HostCapabilities host = probe_host_wall();
    const WallPlan plan = build_plan(spec, host, detector, observer);
    return run_walled_plan(plan, spec.preserve_fds, capture_output, observer);
}

namespace {

bool is_sbpl_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Returns true if profile contains an SBPL form matching "(<verb> default)" or "(<verb> default ...)".
bool has_sbpl_default_rule(const std::string& profile, const char* verb) noexcept {
    std::size_t vlen = 0;
    while (verb[vlen] != '\0') ++vlen;
    const std::size_t n = profile.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (profile[i] != '(') continue;
        std::size_t j = i + 1;
        while (j < n && is_sbpl_ws(profile[j])) ++j;
        if (j + vlen > n || profile.compare(j, vlen, verb) != 0) continue;
        j += vlen;
        if (j >= n || !is_sbpl_ws(profile[j])) continue;
        while (j < n && is_sbpl_ws(profile[j])) ++j;
        if (j + 7 > n || profile.compare(j, 7, "default") != 0) continue;
        j += 7;
        if (j < n && (profile[j] == ')' || is_sbpl_ws(profile[j]))) return true;
    }
    return false;
}

}  // namespace

RunResult run_walled_plan(const WallPlan& plan, const std::vector<int>& preserve_fds, bool capture_output,
                          WallObserver* observer) {
    RunResult res;
    res.plan = plan;
    if (!res.plan.ok()) return res;
    if (res.plan.argv.empty()) {
        res.plan.refusals.push_back({"missing_argv", "argv must not be empty"});
        return res;
    }
    if (res.plan.resolved_command.empty()) {
        res.plan.refusals.push_back({"missing_command", "resolved_command must not be empty"});
        return res;
    }

    if (res.plan.unwalled && res.plan.role != SeatRole::admin) {
        res.plan.refusals.push_back({"non_admin_unwalled", "only admin seats may execute unwalled"});
        return res;
    }
    if (!res.plan.unwalled && res.plan.os == TargetOS::macos) {
        if (res.plan.darwin.profile_text.empty()) {
            res.plan.refusals.push_back(
                {"empty_macos_profile", "macOS walled plan must carry a non-empty Seatbelt profile"});
            return res;
        }
        if (!has_sbpl_default_rule(res.plan.darwin.profile_text, "deny") ||
            has_sbpl_default_rule(res.plan.darwin.profile_text, "allow")) {
            res.plan.refusals.push_back(
                {"unsafe_macos_profile",
                 "macOS walled Seatbelt profile must contain (deny default ...) and must not contain (allow default ...)"});
            return res;
        }
    }

#if defined(_WIN32)
    res.plan.refusals.push_back({"unsupported_os", "Win32 wall execution not implemented yet"});
    return res;
#elif !defined(__APPLE__) && !defined(__linux__)
    res.plan.refusals.push_back({"unsupported_os", "wall execution is not implemented on this host OS"});
    return res;
#else
#if defined(__APPLE__)
    constexpr TargetOS kCompiledHostOs = TargetOS::macos;
#elif defined(__linux__)
    constexpr TargetOS kCompiledHostOs = TargetOS::linux_os;
#endif
    if (res.plan.os != kCompiledHostOs) {
        res.plan.refusals.push_back({"plan_os_mismatch", "WallPlan target OS does not match compiled host OS"});
        return res;
    }
    // Pre-build argv and envp arrays BEFORE fork() so child executes zero heap allocations.
    std::string exec_binary = res.plan.resolved_command;
    std::vector<std::string> owned_args;
    if (!res.plan.unwalled && res.plan.os == TargetOS::macos) {
        exec_binary = "/usr/bin/sandbox-exec";
        owned_args.push_back("sandbox-exec");
        owned_args.push_back("-p");
        owned_args.push_back(res.plan.darwin.profile_text);
        for (const std::string& kv : res.plan.darwin.params) {
            owned_args.push_back("-D");
            owned_args.push_back(kv);
        }
        owned_args.push_back("--");
        owned_args.push_back(res.plan.resolved_command);
        for (std::size_t i = 1; i < res.plan.argv.size(); ++i) owned_args.push_back(res.plan.argv[i]);
    } else {
        owned_args.push_back(res.plan.argv[0]);
        for (std::size_t i = 1; i < res.plan.argv.size(); ++i) owned_args.push_back(res.plan.argv[i]);
    }

    std::vector<char*> c_argv;
    c_argv.reserve(owned_args.size() + 1);
    for (std::string& s : owned_args) c_argv.push_back(const_cast<char*>(s.c_str()));
    c_argv.push_back(nullptr);

    std::vector<std::string> owned_env = res.plan.env;
    std::vector<char*> c_envp;
    c_envp.reserve(owned_env.size() + 1);
    for (std::string& s : owned_env) c_envp.push_back(const_cast<char*>(s.c_str()));
    c_envp.push_back(nullptr);

    const char* cwd_cstr = res.plan.resolved_cwd.empty() ? nullptr : res.plan.resolved_cwd.c_str();
    const char* bin_cstr = exec_binary.c_str();

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    int fail_pipe[2] = {-1, -1};
    if (::pipe(fail_pipe) != 0) {
        res.plan.refusals.push_back({"os_pipe", "pipe failed"});
        return res;
    }
    set_cloexec(fail_pipe[0]);
    set_cloexec(fail_pipe[1]);

    if (capture_output) {
        if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
            if (out_pipe[0] >= 0) {
                ::close(out_pipe[0]);
                ::close(out_pipe[1]);
            }
            ::close(fail_pipe[0]);
            ::close(fail_pipe[1]);
            res.plan.refusals.push_back({"os_pipe", "stdout/stderr pipe failed"});
            return res;
        }
        set_cloexec(out_pipe[0]);
        set_cloexec(err_pipe[0]);
    }

    std::vector<int> keep_fds = res.plan.dial_fds;
    for (int pfd : preserve_fds) { if (pfd >= 3) keep_fds.push_back(pfd); }
    keep_fds.push_back(fail_pipe[1]);
    std::sort(keep_fds.begin(), keep_fds.end());
    keep_fds.erase(std::unique(keep_fds.begin(), keep_fds.end()), keep_fds.end());

    if (observer != nullptr) observer->on_step(WallStep::spawn, &res.plan);

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fail_pipe[0]);
        ::close(fail_pipe[1]);
        if (capture_output) {
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
            ::close(err_pipe[0]);
            ::close(err_pipe[1]);
        }
        res.plan.refusals.push_back({"os_fork", "fork failed"});
        return res;
    }

    if (pid == 0) {
        struct sigaction sa_pipe{};
        sa_pipe.sa_handler = SIG_DFL;
        sigemptyset(&sa_pipe.sa_mask);
        sa_pipe.sa_flags = 0;
        (void)::sigaction(SIGPIPE, &sa_pipe, nullptr);
        ::close(fail_pipe[0]);
        if (capture_output) {
            ::close(out_pipe[0]);
            ::close(err_pipe[0]);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::dup2(err_pipe[1], STDERR_FILENO);
            if (out_pipe[1] > 2) ::close(out_pipe[1]);
            if (err_pipe[1] > 2) ::close(err_pipe[1]);
        }
        int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) {
                ::dup2(devnull, STDIN_FILENO);
                ::close(devnull);
            }
        }
        if (cwd_cstr != nullptr && ::chdir(cwd_cstr) != 0) {
            const char msg[] = "chdir failed in child\n";
            if (::write(fail_pipe[1], msg, sizeof(msg) - 1) < 0) {}
            ::_exit(125);
        }
        for (int dfd : res.plan.dial_fds) {
            const int fl = ::fcntl(dfd, F_GETFD);
            if (fl >= 0) (void)::fcntl(dfd, F_SETFD, fl & ~FD_CLOEXEC);
        }
        for (int pfd : preserve_fds) {
            if (pfd >= 3) {
                const int fl = ::fcntl(pfd, F_GETFD);
                if (fl >= 0) (void)::fcntl(pfd, F_SETFD, fl & ~FD_CLOEXEC);
            }
        }
        set_cloexec(fail_pipe[1]);
        close_inherited_fds_except(keep_fds.data(), keep_fds.size());
        if (!detail::apply_kernel_wall_in_child(res.plan, fail_pipe[1])) {
            ::_exit(125);
        }
        ::execve(bin_cstr, c_argv.data(), c_envp.data());
        const char msg[] = "execve failed in child\n";
        if (::write(fail_pipe[1], msg, sizeof(msg) - 1) < 0) {}
        ::_exit(126);
    }

    ::close(fail_pipe[1]);
    if (capture_output) {
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
    }

    std::string exec_err;
    bool open_fail = true;
    bool open_out = capture_output;
    bool open_err = capture_output;
    while (open_fail || open_out || open_err) {
        struct pollfd fds[3]{};
        nfds_t count = 0;
        int idx_fail = -1, idx_out = -1, idx_err = -1;
        if (open_fail) {
            idx_fail = static_cast<int>(count);
            fds[count++] = {fail_pipe[0], POLLIN, 0};
        }
        if (open_out) {
            idx_out = static_cast<int>(count);
            fds[count++] = {out_pipe[0], POLLIN, 0};
        }
        if (open_err) {
            idx_err = static_cast<int>(count);
            fds[count++] = {err_pipe[0], POLLIN, 0};
        }
        int pr = ::poll(fds, count, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (idx_fail >= 0 && (fds[idx_fail].revents & (POLLIN | POLLHUP | POLLERR))) {
            read_available(fail_pipe[0], exec_err, open_fail);
        }
        if (idx_out >= 0 && (fds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            read_available(out_pipe[0], res.stdout_text, open_out);
        }
        if (idx_err >= 0 && (fds[idx_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            read_available(err_pipe[0], res.stderr_text, open_err);
        }
    }
    if (open_fail) ::close(fail_pipe[0]);
    if (open_out) ::close(out_pipe[0]);
    if (open_err) ::close(err_pipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (!exec_err.empty()) {
        res.plan.refusals.push_back({"sandbox_failed", exec_err});
        res.launched = false;
    } else {
        res.launched = true;
        if (WIFEXITED(status)) {
            res.exit_code = WEXITSTATUS(status);
        } else if (WIFSIGNALED(status)) {
            res.signal = WTERMSIG(status);
            res.exit_code = 128 + res.signal;
        }
    }
    if (observer != nullptr) observer->on_step(WallStep::finish, &res.plan);
    return res;
#endif
}


bool serialize_linux_plan(const LinuxWallPlan& plan, std::string& out, std::string* err) {
    out.clear();
    auto fail = [&](const std::string& msg) {
        if (err) *err = msg;
        return false;
    };
    for (const auto& r : plan.rules) {
        if (r.path.empty() || r.path[0] != '/') return fail("plan rule path is not absolute");
        for (char ch : r.path) {
            const auto c = static_cast<unsigned char>(ch);
            if (c < 0x20 || c == 0x7f) return fail("plan rule path holds a control character");
        }
    }
    if (plan.seccomp_required && plan.seccomp_program.empty()) return fail("plan requires seccomp but has no program");
    std::size_t kept = 0;
    for (int kfd : plan.keep_fds) {
        if (kfd >= 3) ++kept;
    }
    std::ostringstream oss;
    oss << "NXWALL1\n";
    oss << "abi=" << plan.abi << "\n";
    oss << "hfs=" << plan.handled_fs << "\n";
    oss << "hnet=" << plan.handled_net << "\n";
    oss << "scp=" << plan.scoped << "\n";
    oss << "sec=" << (plan.seccomp_required ? 1 : 0) << "\n";
    oss << "n=" << plan.rules.size() << "," << plan.connect_ports.size() << "," << plan.seccomp_program.size() << ","
        << kept << "\n";
    for (const auto& r : plan.rules) {
        oss << "R\t" << r.access << "\t" << (r.must ? 1 : 0) << "\t" << r.path << "\n";
    }
    for (std::uint16_t p : plan.connect_ports) {
        oss << "P\t" << p << "\n";
    }
    for (const auto& b : plan.seccomp_program) {
        oss << "B\t" << b.code << "\t" << static_cast<unsigned>(b.jt) << "\t"
            << static_cast<unsigned>(b.jf) << "\t" << b.k << "\n";
    }
    for (int kfd : plan.keep_fds) {
        if (kfd >= 3) oss << "F\t" << kfd << "\n";
    }
    oss << "END\n";
    out = oss.str();
    return true;
}

bool deserialize_linux_plan(std::string_view encoded, LinuxWallPlan& out, std::string* err) {
    out = LinuxWallPlan{};
    auto fail = [&](const char* msg) {
        if (err) *err = msg;
        return false;
    };
    std::istringstream iss{std::string(encoded)};
    std::string line;
    if (!std::getline(iss, line) || line != "NXWALL1") return fail("missing NXWALL1 header");
    bool saw_end = false;
    auto parse_u64 = [](const std::string& s, std::uint64_t& v) -> bool {
        if (s.empty()) return false;
        std::uint64_t acc = 0;
        for (char c : s) {
            if (c < '0' || c > '9') return false;
            const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
            if (acc > (std::numeric_limits<std::uint64_t>::max() - d) / 10) return false;
            acc = acc * 10 + d;
        }
        v = acc;
        return true;
    };
    bool saw_sec = false;
    bool saw_counts = false;
    bool saw_abi = false, saw_hfs = false, saw_hnet = false, saw_scp = false;
    // The serialiser writes each header line once; a second one is never ours, so it is refused, not last-wins.
    auto first_time = [](bool& seen) {
        if (seen) return false;
        seen = true;
        return true;
    };
    std::uint64_t want_r = 0, want_p = 0, want_b = 0, want_f = 0;
    while (std::getline(iss, line)) {
        if (line == "END") {
            saw_end = true;
            break;
        }
        if (line.rfind("sec=", 0) == 0) {
            if (saw_sec) return fail("duplicated header line");
            if (line != "sec=0" && line != "sec=1") return fail("invalid sec");
            out.seccomp_required = (line == "sec=1");
            saw_sec = true;
            continue;
        }
        if (line.rfind("n=", 0) == 0) {
            if (saw_counts) return fail("duplicated header line");
            const std::string v = line.substr(2);
            const std::size_t c1 = v.find(',');
            const std::size_t c2 = c1 == std::string::npos ? c1 : v.find(',', c1 + 1);
            const std::size_t c3 = c2 == std::string::npos ? c2 : v.find(',', c2 + 1);
            if (c3 == std::string::npos || !parse_u64(v.substr(0, c1), want_r) ||
                !parse_u64(v.substr(c1 + 1, c2 - c1 - 1), want_p) || !parse_u64(v.substr(c2 + 1, c3 - c2 - 1), want_b) ||
                !parse_u64(v.substr(c3 + 1), want_f)) {
                return fail("invalid section counts");
            }
            saw_counts = true;
            continue;
        }
        if (line.rfind("abi=", 0) == 0) {
            if (!first_time(saw_abi)) return fail("duplicated header line");
            std::uint64_t v = 0;
            if (!parse_u64(line.substr(4), v) || v > 1000) return fail("invalid abi");
            out.abi = static_cast<int>(v);
        } else if (line.rfind("hfs=", 0) == 0) {
            if (!first_time(saw_hfs)) return fail("duplicated header line");
            if (!parse_u64(line.substr(4), out.handled_fs)) return fail("invalid hfs");
        } else if (line.rfind("hnet=", 0) == 0) {
            if (!first_time(saw_hnet)) return fail("duplicated header line");
            if (!parse_u64(line.substr(5), out.handled_net)) return fail("invalid hnet");
        } else if (line.rfind("scp=", 0) == 0) {
            if (!first_time(saw_scp)) return fail("duplicated header line");
            if (!parse_u64(line.substr(4), out.scoped)) return fail("invalid scp");
        } else if (line.rfind("R\t", 0) == 0) {
            const std::size_t t1 = line.find('\t', 2);
            const std::size_t t2 = (t1 != std::string::npos) ? line.find('\t', t1 + 1) : std::string::npos;
            if (t1 == std::string::npos || t2 == std::string::npos) return fail("malformed R rule");
            LandlockRule r;
            std::uint64_t must_v = 0;
            if (!parse_u64(line.substr(2, t1 - 2), r.access) ||
                !parse_u64(line.substr(t1 + 1, t2 - t1 - 1), must_v) || must_v > 1) {
                return fail("invalid R rule values");
            }
            r.must = (must_v == 1);
            r.path = line.substr(t2 + 1);
            if (r.path.empty() || r.path[0] != '/') return fail("non-absolute R rule path");
            // The serialiser's own check, mirrored: NUL, tab, CR, DEL or any other control byte is refused here too.
            for (char ch : r.path) {
                const auto c = static_cast<unsigned char>(ch);
                if (c < 0x20 || c == 0x7f) return fail("R rule path holds a control character");
            }
            out.rules.push_back(std::move(r));
        } else if (line.rfind("F\t", 0) == 0) {
            std::uint64_t fd_v = 0;
            if (!parse_u64(line.substr(2), fd_v) || fd_v < 3 || fd_v > 100000) return fail("invalid keep fd");
            out.keep_fds.push_back(static_cast<int>(fd_v));
        } else if (line.rfind("P\t", 0) == 0) {
            std::uint64_t p = 0;
            if (!parse_u64(line.substr(2), p) || p == 0 || p > 65535) return fail("invalid P port");
            out.connect_ports.push_back(static_cast<std::uint16_t>(p));
        } else if (line.rfind("B\t", 0) == 0) {
            const std::size_t t1 = line.find('\t', 2);
            const std::size_t t2 = (t1 != std::string::npos) ? line.find('\t', t1 + 1) : std::string::npos;
            const std::size_t t3 = (t2 != std::string::npos) ? line.find('\t', t2 + 1) : std::string::npos;
            if (t1 == std::string::npos || t2 == std::string::npos || t3 == std::string::npos) {
                return fail("malformed B insn");
            }
            std::uint64_t code = 0, jt = 0, jf = 0, k = 0;
            if (!parse_u64(line.substr(2, t1 - 2), code) || code > 0xFFFFu ||
                !parse_u64(line.substr(t1 + 1, t2 - t1 - 1), jt) || jt > 0xFFu ||
                !parse_u64(line.substr(t2 + 1, t3 - t2 - 1), jf) || jf > 0xFFu ||
                !parse_u64(line.substr(t3 + 1), k) || k > 0xFFFFFFFFu) {
                return fail("invalid B insn values");
            }
            out.seccomp_program.push_back(BpfInsn{
                static_cast<std::uint16_t>(code),
                static_cast<std::uint8_t>(jt),
                static_cast<std::uint8_t>(jf),
                static_cast<std::uint32_t>(k),
            });
        } else {
            return fail("unknown plan line");
        }
    }
    if (!saw_end) return fail("missing END trailer");
    if (std::getline(iss, line)) return fail("data after END trailer");
    if (!saw_sec) return fail("missing sec line");
    if (!saw_counts) return fail("missing section counts");
    if (out.rules.size() != want_r || out.connect_ports.size() != want_p || out.seccomp_program.size() != want_b ||
        out.keep_fds.size() != want_f) {
        return fail("plan sections do not match their counts (truncated or rewritten plan)");
    }
    if (out.seccomp_required && out.seccomp_program.empty()) return fail("plan requires seccomp but carries no program");
    // Last, the parser stands on its own: it accepts only what serialize_linux_plan would emit for the plan it read,
    // byte for byte. Header order, section order, a missing header, a leading zero, a CR, a missing final newline:
    // anything the serialiser never writes is refused, whoever wrote it.
    std::string canonical;
    if (!serialize_linux_plan(out, canonical, nullptr) || canonical != encoded) {
        out = LinuxWallPlan{};
        return fail("plan is not in the serialiser's canonical form");
    }
    return true;
}

}  // namespace nexus::app::wall
