#include "sandbox.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/prctl.h>
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace sandbox {

namespace {

volatile sig_atomic_t g_sig_pipe_w = -1;

void signal_pipe_handler(int sig) {
    const int fd = g_sig_pipe_w;
    if (fd >= 0) {
        const unsigned char b = static_cast<unsigned char>(sig == SIGCHLD ? 0 : sig);
        const ssize_t rc = ::write(fd, &b, 1);
        (void)rc;
    }
}

void set_cloexec_nonblock(int fd, bool nonblock) {
    const int fflags = ::fcntl(fd, F_GETFD, 0);
    if (fflags >= 0) {
        ::fcntl(fd, F_SETFD, fflags | FD_CLOEXEC);
    }
    if (nonblock) {
        const int fl = ::fcntl(fd, F_GETFL, 0);
        if (fl >= 0) {
            ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        }
    }
}

std::vector<char*> to_cstrs(std::vector<std::string>& storage) {
    std::vector<char*> out;
    out.reserve(storage.size() + 1);
    for (auto& s : storage) {
        out.push_back(s.data());
    }
    out.push_back(nullptr);
    return out;
}

}  // namespace

std::string self_executable(std::string& err) {
#if defined(__linux__)
    if (auto p = eval_symlinks("/proc/self/exe")) {
        return *p;
    }
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        return std::string(buf, static_cast<std::size_t>(n));
    }
    err = std::strerror(errno);
    return "";
#elif defined(__APPLE__)
    uint32_t sz = 0;
    _NSGetExecutablePath(nullptr, &sz);
    std::string buf(sz + 1, '\0');
    if (_NSGetExecutablePath(buf.data(), &sz) != 0) {
        err = "_NSGetExecutablePath failed";
        return "";
    }
    buf.resize(std::strlen(buf.c_str()));
    if (auto p = eval_symlinks(buf)) {
        return *p;
    }
    return buf;
#else
    err = "unsupported platform";
    return "";
#endif
}

int supervise(const std::vector<std::string>& args, const std::vector<std::string>& env,
              const std::function<void(const std::string&)>& write_err) {
    std::string self_err;
    const std::string self = self_executable(self_err);
    if (self.empty()) {
        return report(write_err, "", {refuse("sandbox_failed", "this binary could not be found: " + self_err)});
    }

    int sigpipe[2] = {-1, -1};
    if (::pipe(sigpipe) != 0) {
        return report(write_err, "",
                      {refuse("sandbox_failed", std::string("the command could not be started: ") + std::strerror(errno))});
    }
    set_cloexec_nonblock(sigpipe[0], true);
    set_cloexec_nonblock(sigpipe[1], true);

    const int sigs[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGCHLD};
    constexpr std::size_t kNumSigs = sizeof(sigs) / sizeof(sigs[0]);
    struct sigaction old_acts[kNumSigs] {};
    g_sig_pipe_w = sigpipe[1];

    struct sigaction sa {};
    sa.sa_handler = signal_pipe_handler;
    sigemptyset(&sa.sa_mask);
    for (std::size_t i = 0; i < kNumSigs; ++i) {
        sa.sa_flags = (sigs[i] == SIGCHLD) ? SA_NOCLDSTOP : 0;
        ::sigaction(sigs[i], &sa, &old_acts[i]);
    }

    const pid_t parent_pid = ::getpid();
    const pid_t pid = ::fork();
    if (pid < 0) {
        const int saved = errno;
        for (std::size_t i = 0; i < kNumSigs; ++i) {
            ::sigaction(sigs[i], &old_acts[i], nullptr);
        }
        g_sig_pipe_w = -1;
        ::close(sigpipe[0]);
        ::close(sigpipe[1]);
        return report(write_err, "",
                      {refuse("sandbox_failed", std::string("the command could not be started: ") + std::strerror(saved))});
    }

    if (pid == 0) {
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        for (int s : sigs) {
            ::sigaction(s, &dfl, nullptr);
        }
        ::close(sigpipe[0]);
        ::close(sigpipe[1]);
#if defined(__linux__)
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0 || ::getppid() != parent_pid) {
            ::_exit(1);
        }
#else
        (void)parent_pid;
#endif
        std::vector<std::string> child_argv_s = {self, kApplyVerb};
        child_argv_s.insert(child_argv_s.end(), args.begin(), args.end());
        std::vector<std::string> child_env_s = env;
        auto argv_p = to_cstrs(child_argv_s);
        auto env_p = to_cstrs(child_env_s);
        ::execve(self.c_str(), argv_p.data(), env_p.data());
        ::_exit(127);
    }

    int status = 0;
    bool reaped = false;
    while (!reaped) {
        struct pollfd pfd {};
        pfd.fd = sigpipe[0];
        pfd.events = POLLIN;
        const int prc = ::poll(&pfd, 1, -1);
        if (prc < 0 && errno != EINTR) {
            break;
        }
        unsigned char buf[64];
        while (true) {
            const ssize_t n = ::read(sigpipe[0], buf, sizeof(buf));
            if (n > 0) {
                for (ssize_t i = 0; i < n; ++i) {
                    const int s = static_cast<int>(buf[i]);
                    if (s > 0) {
                        if (::kill(pid, s) != 0 && errno != ESRCH) {
                            write_err("nova-sandbox: signal " + std::to_string(s) +
                                      " could not be forwarded to the command: " + std::strerror(errno) + "\n");
                        }
                    }
                }
            } else {
                break;
            }
        }
        const pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            reaped = true;
        }
    }

    for (std::size_t i = 0; i < kNumSigs; ++i) {
        ::sigaction(sigs[i], &old_acts[i], nullptr);
    }
    g_sig_pipe_w = -1;
    ::close(sigpipe[0]);
    ::close(sigpipe[1]);

    if (!reaped) {
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    }
    if (WIFSIGNALED(status)) {
        const int sig = WTERMSIG(status);
        write_err(signal_text(sig) + "\n");
        return 128 + sig;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return 1;
}

int run_child_quiet(const std::vector<std::string>& argv, const std::string& cwd,
                    const std::vector<std::string>& env) {
    if (argv.empty()) return -1;
    const pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            ::_exit(127);
        }
        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            if (devnull > 2) ::close(devnull);
        }
        std::vector<std::string> argv_s = argv;
        std::vector<std::string> env_s = env;
        auto argv_p = to_cstrs(argv_s);
        auto env_p = to_cstrs(env_s);
        ::execve(argv[0].c_str(), argv_p.data(), env_p.data());
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

}  // namespace sandbox
