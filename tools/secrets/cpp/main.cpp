#include "secrets_cli.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#elif defined(__APPLE__)
#include <sys/ptrace.h>
#include <sys/types.h>
#endif
extern char** environ;
#endif

namespace {

void harden_process_no_core_dump() {
#if !defined(_WIN32)
    struct rlimit rl{};
    rl.rlim_cur = 0;
    rl.rlim_max = 0;
    (void)::setrlimit(RLIMIT_CORE, &rl);
#if defined(__linux__)
    (void)::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
#elif defined(__APPLE__)
    (void)::ptrace(PT_DENY_ATTACH, 0, nullptr, 0);
#endif
#endif
}

std::map<std::string, std::string> read_ambient_env() {
    std::map<std::string, std::string> env;
#if !defined(_WIN32)
    if (environ != nullptr) {
        for (char** p = environ; *p != nullptr; ++p) {
            std::string_view entry(*p);
            const std::size_t eq = entry.find('=');
            if (eq != std::string_view::npos && eq > 0) {
                env[std::string(entry.substr(0, eq))] = std::string(entry.substr(eq + 1));
            }
        }
    }
#endif
    return env;
}

#if !defined(_WIN32)
bool set_fd_flag(int fd, int get_cmd, int set_cmd, int flag) {
    const int cur = ::fcntl(fd, get_cmd, 0);
    if (cur < 0) return false;
    return ::fcntl(fd, set_cmd, cur | flag) == 0;
}

bool make_cloexec_pipe(int fds[2]) {
    if (::pipe(fds) != 0) return false;
    if (!set_fd_flag(fds[0], F_GETFD, F_SETFD, FD_CLOEXEC) ||
        !set_fd_flag(fds[1], F_GETFD, F_SETFD, FD_CLOEXEC)) {
        ::close(fds[0]);
        ::close(fds[1]);
        return false;
    }
    return true;
}

void append_bounded(std::string& dst, std::size_t& dropped, const char* data, std::size_t len, std::size_t cap) {
    if (dst.size() >= cap) {
        dropped += len;
        return;
    }
    const std::size_t room = cap - dst.size();
    const std::size_t take = std::min(room, len);
    dst.append(data, take);
    if (len > take) {
        dropped += (len - take);
    }
}
#endif

nexus::tools::secrets::ExecOutcome posix_exec_runner(const nexus::tools::secrets::ExecInvocation& inv) {
    nexus::tools::secrets::ExecOutcome res;
    if (inv.argv.empty()) {
        res.exit_code = nexus::tools::secrets::kExitExecRefused;
        return res;
    }
#if !defined(_WIN32)
    std::vector<std::string> env_storage;
    env_storage.reserve(inv.child_env.size());
    for (const auto& kv : inv.child_env) {
        env_storage.push_back(kv.first + "=" + kv.second);
    }
    std::vector<char*> envp;
    envp.reserve(env_storage.size() + 1);
    for (auto& s : env_storage) envp.push_back(s.data());
    envp.push_back(nullptr);

    std::vector<std::string> arg_storage = inv.argv;
    std::vector<char*> argv_ptrs;
    argv_ptrs.reserve(arg_storage.size() + 1);
    for (auto& a : arg_storage) argv_ptrs.push_back(a.data());
    argv_ptrs.push_back(nullptr);

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (inv.capture_output) {
        if (!make_cloexec_pipe(out_pipe)) {
            res.exit_code = nexus::tools::secrets::kExitExecRefused;
            res.captured_stderr = "failed to create stdout pipe";
            return res;
        }
        if (!make_cloexec_pipe(err_pipe)) {
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
            res.exit_code = nexus::tools::secrets::kExitExecRefused;
            res.captured_stderr = "failed to create stderr pipe";
            return res;
        }
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        if (inv.capture_output) {
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
            ::close(err_pipe[0]);
            ::close(err_pipe[1]);
        }
        res.exit_code = nexus::tools::secrets::kExitExecRefused;
        res.captured_stderr = std::string("fork failed: ") + std::strerror(errno);
        return res;
    }
    if (pid == 0) {
        if (inv.capture_output) {
            (void)::setpgid(0, 0);
            const int devnull = ::open("/dev/null", O_RDONLY);
            if (devnull >= 0) {
                (void)::dup2(devnull, STDIN_FILENO);
                if (devnull > STDERR_FILENO) ::close(devnull);
            }
            (void)::dup2(out_pipe[1], STDOUT_FILENO);
            (void)::dup2(err_pipe[1], STDERR_FILENO);
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
            ::close(err_pipe[0]);
            ::close(err_pipe[1]);
        }
        if (!inv.cwd.empty() && ::chdir(inv.cwd.c_str()) != 0) {
            _exit(nexus::tools::secrets::kExitExecRefused);
        }
        environ = envp.data();
        ::execvp(argv_ptrs[0], argv_ptrs.data());
        _exit(nexus::tools::secrets::kExitExecRefused);
    }

    if (inv.capture_output) {
        (void)::setpgid(pid, pid);
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
        (void)set_fd_flag(out_pipe[0], F_GETFL, F_SETFL, O_NONBLOCK);
        (void)set_fd_flag(err_pipe[0], F_GETFL, F_SETFL, O_NONBLOCK);

        int timeout_s = inv.timeout_seconds;
        if (timeout_s <= 0) timeout_s = nexus::tools::secrets::kStoreExecDefaultTimeoutSeconds;
        timeout_s = std::min(timeout_s, nexus::tools::secrets::kStoreExecMaxTimeoutSeconds);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);

        int open_fds[2] = {out_pipe[0], err_pipe[0]};
        bool fd_open[2] = {true, true};
        char buf[4096];

        while (fd_open[0] || fd_open[1]) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline && !res.timed_out) {
                res.timed_out = true;
                (void)::kill(-pid, SIGKILL);
            }

            struct pollfd pfds[2]{};
            int nfds = 0;
            int idx_map[2] = {-1, -1};
            for (int i = 0; i < 2; ++i) {
                if (fd_open[i]) {
                    pfds[nfds].fd = open_fds[i];
                    pfds[nfds].events = POLLIN;
                    idx_map[nfds] = i;
                    ++nfds;
                }
            }
            if (nfds == 0) break;

            int poll_ms = 100;
            if (!res.timed_out) {
                const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                if (rem_ms <= 0) {
                    poll_ms = 0;
                } else {
                    poll_ms = static_cast<int>(std::min<long long>(rem_ms, 200));
                }
            }

            const int pr = ::poll(pfds, static_cast<nfds_t>(nfds), poll_ms);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) {
                if (res.timed_out) {
                    // Already killed process group; if fds still open, break after draining
                    int st_probe = 0;
                    if (::waitpid(pid, &st_probe, WNOHANG) == pid) {
                        if (WIFEXITED(st_probe)) {
                            res.exit_code = WEXITSTATUS(st_probe);
                        } else if (WIFSIGNALED(st_probe)) {
                            res.exit_code = 128 + WTERMSIG(st_probe);
                        }
                        break;
                    }
                }
                continue;
            }
            for (int k = 0; k < nfds; ++k) {
                if ((pfds[k].revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;
                const int which = idx_map[k];
                for (;;) {
                    const ssize_t n = ::read(open_fds[which], buf, sizeof(buf));
                    if (n > 0) {
                        if (which == 0) {
                            append_bounded(res.captured_stdout, res.dropped_stdout, buf,
                                           static_cast<std::size_t>(n),
                                           nexus::tools::secrets::kStoreExecMaxOutputBytes);
                        } else {
                            append_bounded(res.captured_stderr, res.dropped_stderr, buf,
                                           static_cast<std::size_t>(n),
                                           nexus::tools::secrets::kStoreExecMaxOutputBytes);
                        }
                    } else if (n == 0) {
                        ::close(open_fds[which]);
                        open_fds[which] = -1;
                        fd_open[which] = false;
                        break;
                    } else {
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        ::close(open_fds[which]);
                        open_fds[which] = -1;
                        fd_open[which] = false;
                        break;
                    }
                }
            }
        }
        if (open_fds[0] >= 0) ::close(open_fds[0]);
        if (open_fds[1] >= 0) ::close(open_fds[1]);

        int status = 0;
        pid_t wr = 0;
        for (;;) {
            wr = ::waitpid(pid, &status, WNOHANG);
            if (wr == pid) break;
            if (wr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (!res.timed_out && std::chrono::steady_clock::now() >= deadline) {
                res.timed_out = true;
                (void)::kill(-pid, SIGKILL);
            }
            ::usleep(10000);
        }
        // Always kill the process group after child exits so no grandchild retains secrets.
        (void)::kill(-pid, SIGKILL);

        if (wr == pid) {
            if (WIFEXITED(status)) {
                res.exit_code = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                res.exit_code = 128 + WTERMSIG(status);
            } else {
                res.exit_code = nexus::tools::secrets::kExitExecRefused;
            }
        } else if (res.timed_out && res.exit_code == 0) {
            res.exit_code = 128 + SIGKILL;
        }
        for (auto& s : env_storage) {
            nexus::app::vault::wipe_memory(s.data(), s.size());
        }
        return res;
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            for (auto& s : env_storage) {
                nexus::app::vault::wipe_memory(s.data(), s.size());
            }
            res.exit_code = nexus::tools::secrets::kExitExecRefused;
            return res;
        }
    }
    if (WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res.exit_code = 128 + WTERMSIG(status);
    } else {
        res.exit_code = nexus::tools::secrets::kExitExecRefused;
    }
    for (auto& s : env_storage) {
        nexus::app::vault::wipe_memory(s.data(), s.size());
    }
#else
    res.exit_code = nexus::tools::secrets::kExitExecRefused;
    res.captured_stderr = "exec not supported on this platform";
#endif
    return res;
}

}  // namespace

int main(int argc, char** argv) {
    harden_process_no_core_dump();

    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(argc > 1 ? argc - 1 : 0));
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    nexus::tools::secrets::CliContext ctx;
    ctx.in = &std::cin;
    ctx.out = &std::cout;
    ctx.err = &std::cerr;
    ctx.env = read_ambient_env();
    ctx.exec_runner = posix_exec_runner;
    return nexus::tools::secrets::run_cli(args, ctx);
}
