// Test-only: runs nexus_ssh's job command line under /bin/sh in the test's own directory, as sshd runs it with the
// login shell, and reads what it prints. POSIX only. Every wait is bounded; nothing leaves this machine.
#pragma once

#if !defined(_WIN32)

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace ssh_job_sh {

struct Ran {
    std::optional<int> code;  // nothing: killed at its bound
    std::string output;       // stdout and stderr together
};

// Starts /bin/sh -c `line` in a session of its own, with only `env`, in `cwd`; stdin /dev/null; stdout and stderr to
// `out_fd` (or /dev/null when it is -1). Returns its pid, or -1.
inline pid_t start(const std::string& line, const std::map<std::string, std::string>& env, const std::string& cwd,
                   int out_fd) {
    std::vector<std::string> env_strings;
    for (const auto& [k, v] : env) env_strings.push_back(k + "=" + v);
    std::vector<char*> envp;
    for (auto& s : env_strings) envp.push_back(s.data());
    envp.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid != 0) return pid;
    ::setsid();
    // Only 0, 1 and 2 go to the shell: a descriptor it inherited past them (the pipe's own ends, another call's pipe
    // in a test that runs calls at once) would be held open by the job it detaches, and its call would never end.
    const int null_fd = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    ::dup2(null_fd, 0);
    ::dup2(out_fd >= 0 ? out_fd : null_fd, 1);
    ::dup2(out_fd >= 0 ? out_fd : null_fd, 2);
    for (int fd = 3; fd < 1024; ++fd) ::close(fd);
    if (::chdir(cwd.c_str()) != 0) ::_exit(126);
    const char* argv[] = {"/bin/sh", "-c", line.c_str(), nullptr};
    ::execve("/bin/sh", const_cast<char* const*>(argv), envp.data());
    ::_exit(127);
}

// Ends what start() started: its session's group, and the process itself in case it has not yet made its own session
// (a kill of the group then finds none).
inline void kill_started(pid_t pid) {
    ::kill(-pid, SIGKILL);
    ::kill(pid, SIGKILL);
}

// Runs `line` to its end, at most `bound_seconds`; at the bound its process group is killed and code is nothing.
inline Ran run(const std::string& line, const std::map<std::string, std::string>& env, const std::string& cwd,
               int bound_seconds) {
    Ran ran;
    int fds[2];
    if (::pipe(fds) != 0) return ran;
    const pid_t pid = start(line, env, cwd, fds[1]);
    ::close(fds[1]);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(bound_seconds);
    bool killed = false;
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                               std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            kill_started(pid);
            killed = true;
            break;
        }
        pollfd p{fds[0], POLLIN, 0};
        const int r = ::poll(&p, 1, static_cast<int>(left.count()));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) continue;
        char buf[65536];
        const ssize_t n = ::read(fds[0], buf, sizeof buf);
        if (n <= 0) break;
        ran.output.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fds[0]);
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (!killed && WIFEXITED(status)) ran.code = WEXITSTATUS(status);
    else if (!killed && WIFSIGNALED(status)) ran.code = 128 + WTERMSIG(status);
    return ran;
}

inline bool exists(const std::string& path) {
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0;
}

inline long long size_of(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 ? static_cast<long long>(st.st_size) : -1;
}

inline bool write_file(const std::string& path, const std::string& text) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && ok;
}

inline std::string read_file(const std::string& path) {
    std::string out;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return out;
    char buf[4096];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return out;
}

// Waits until `done()` holds, at most `bound_seconds`, looking every 10 ms. False at the bound.
template <class F>
bool settle(F done, int bound_seconds = 10) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(bound_seconds);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

// A fresh directory under the current one (the test's own), made absolute.
inline std::string make_home(const char* prefix) {
    char cwd[4096];
    if (::getcwd(cwd, sizeof cwd) == nullptr) return {};
    std::string tmpl = std::string(cwd) + "/" + prefix + "-XXXXXX";
    if (::mkdtemp(tmpl.data()) == nullptr) return {};
    char real[4096];
    if (::realpath(tmpl.c_str(), real) == nullptr) return {};
    return real;
}

inline std::map<std::string, std::string> job_env(const std::string& home) {
    return {{"HOME", home}, {"SHELL", "/bin/sh"}, {"PATH", "/usr/bin:/bin:/usr/sbin:/sbin"}, {"LANG", "C"}};
}

}  // namespace ssh_job_sh

#endif
