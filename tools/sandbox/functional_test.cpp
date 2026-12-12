#include "sandbox.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace sandbox;

namespace {

int g_failed = 0;
std::string g_sandbox_bin;
std::string g_self_bin;
constexpr const char* kChildArg = "nova-sandbox-test-child";

void fail(const char* file, int line, const std::string& msg) {
    std::cerr << file << ":" << line << " " << msg << "\n";
    ++g_failed;
}

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) fail(__FILE__, __LINE__, std::string("check failed: ") + #cond); \
    } while (0)

#define CHECK_MSG(cond, msg)                      \
    do {                                          \
        if (!(cond)) fail(__FILE__, __LINE__, msg); \
    } while (0)

bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

bool starts_with(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const auto n = in.tellg();
    in.seekg(0);
    std::string s(static_cast<std::size_t>(n), '\0');
    if (n > 0) in.read(s.data(), n);
    return s;
}

bool file_exists(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0;
}

void write_file_mode(const std::string& path, const std::string& data, int mode) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    CHECK(fd >= 0);
    if (fd >= 0) {
        if (!data.empty()) {
            const ssize_t n = ::write(fd, data.data(), data.size());
            CHECK(n == static_cast<ssize_t>(data.size()));
        }
        ::close(fd);
    }
}

struct TempDir {
    std::string path;
    explicit TempDir(const std::string& prefix = "nsfunc-") {
        std::error_code ec;
        std::string tmpl = (fs::temp_directory_path(ec) / (prefix + "XXXXXX")).string();
        if (::mkdtemp(tmpl.data()) == nullptr) {
            fail(__FILE__, __LINE__, "mkdtemp failed");
            return;
        }
        if (auto r = eval_symlinks(tmpl)) {
            path = *r;
        } else {
            path = tmpl;
        }
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

std::pair<std::string, std::string> make_scratch(const TempDir& td) {
    const std::string job = td.path + "/job";
    const std::string out = td.path + "/out";
    CHECK(::mkdir(job.c_str(), 0700) == 0);
    CHECK(::mkdir(out.c_str(), 0700) == 0);
    return {job, out};
}

struct RunResult {
    int code = -1;
    std::string out;
    std::string err;
};

void read_nonblock_into(int fd, std::string& dst, bool& open_flag) {
    char buf[4096];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            dst.append(buf, buf + n);
        } else if (n == 0) {
            open_flag = false;
            break;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            open_flag = false;
            break;
        }
    }
}

RunResult run_cmd(const std::string& bin, const std::vector<std::string>& args,
                  const std::string& dir, const std::vector<std::string>& env,
                  int extra_fd = -1, int timeout_ms = 30000) {
    RunResult res;
    int out_p[2] = {-1, -1};
    int err_p[2] = {-1, -1};
    if (::pipe(out_p) != 0 || ::pipe(err_p) != 0) {
        return res;
    }
    ::fcntl(out_p[0], F_SETFL, O_NONBLOCK);
    ::fcntl(err_p[0], F_SETFL, O_NONBLOCK);
    ::fcntl(out_p[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(err_p[0], F_SETFD, FD_CLOEXEC);

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(out_p[0]);
        ::close(out_p[1]);
        ::close(err_p[0]);
        ::close(err_p[1]);
        return res;
    }
    if (pid == 0) {
        ::close(out_p[0]);
        ::close(err_p[0]);
        ::dup2(out_p[1], STDOUT_FILENO);
        ::dup2(err_p[1], STDERR_FILENO);
        ::close(out_p[1]);
        ::close(err_p[1]);
        if (extra_fd >= 0 && extra_fd != 3) {
            ::dup2(extra_fd, 3);
            ::close(extra_fd);
        }
        if (extra_fd == 3) {
            const int fl = ::fcntl(3, F_GETFD, 0);
            if (fl >= 0) ::fcntl(3, F_SETFD, fl & ~FD_CLOEXEC);
        }
        if (!dir.empty() && ::chdir(dir.c_str()) != 0) {
            ::_exit(127);
        }
        std::vector<std::string> argv_s = {bin};
        argv_s.insert(argv_s.end(), args.begin(), args.end());
        std::vector<char*> argv_p, env_p;
        for (auto& s : argv_s) argv_p.push_back(s.data());
        argv_p.push_back(nullptr);
        std::vector<std::string> env_s = env;
        for (auto& s : env_s) env_p.push_back(s.data());
        env_p.push_back(nullptr);
        ::execve(bin.c_str(), argv_p.data(), env_p.data());
        ::_exit(127);
    }

    ::close(out_p[1]);
    ::close(err_p[1]);
    bool out_open = true, err_open = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (out_open || err_open) {
        struct pollfd pfds[2] {};
        nfds_t nfds = 0;
        if (out_open) {
            pfds[nfds].fd = out_p[0];
            pfds[nfds].events = POLLIN;
            ++nfds;
        }
        if (err_open) {
            pfds[nfds].fd = err_p[0];
            pfds[nfds].events = POLLIN;
            ++nfds;
        }
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (rem <= 0) {
            ::kill(pid, SIGKILL);
            break;
        }
        const int prc = ::poll(pfds, nfds, static_cast<int>(rem));
        if (prc < 0 && errno == EINTR) continue;
        if (prc == 0) {
            ::kill(pid, SIGKILL);
            break;
        }
        if (out_open) read_nonblock_into(out_p[0], res.out, out_open);
        if (err_open) read_nonblock_into(err_p[0], res.err, err_open);
    }
    ::close(out_p[0]);
    ::close(err_p[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status)) {
        res.code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res.code = 128 + WTERMSIG(status);
    }
    return res;
}

RunResult run_sandbox(const std::string& dir, const std::vector<std::string>& args) {
    return run_cmd(g_sandbox_bin, args, dir, {"PATH=/usr/bin:/bin", "HOME=" + dir, "TMPDIR=" + dir});
}

std::vector<std::string> with_child(std::vector<std::string> args) {
    const std::string dir = fs::path(g_self_bin).parent_path().string();
    args.push_back("--read");
    args.push_back(dir);
    args.push_back("--");
    args.push_back(g_self_bin);
    args.push_back(kChildArg);
    return args;
}

bool find_in_path(const std::string& name, std::string& out_path) {
    const char* path_env = std::getenv("PATH");
    if (!path_env) return false;
    std::string p(path_env);
    std::size_t start = 0;
    while (true) {
        const std::size_t c = p.find(':', start);
        const std::string dir = (c == std::string::npos) ? p.substr(start) : p.substr(start, c - start);
        const std::string cand = (dir.empty() ? "." : dir) + "/" + name;
        struct stat st {};
        if (::stat(cand.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) && (st.st_mode & 0111) != 0) {
            out_path = cand;
            return true;
        }
        if (c == std::string::npos) break;
        start = c + 1;
    }
    return false;
}

struct TcpServer {
    int fd = -1;
    int stop_pipe[2] = {-1, -1};
    std::string addr;
    std::atomic<int> accepted{0};
    std::thread worker;

    bool start() {
        if (::pipe(stop_pipe) != 0) return false;
        ::fcntl(stop_pipe[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(stop_pipe[1], F_SETFD, FD_CLOEXEC);
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return false;
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        struct sockaddr_in sin {};
        sin.sin_family = AF_INET;
        sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&sin), sizeof(sin)) != 0 ||
            ::listen(fd, 16) != 0) {
            return false;
        }
        socklen_t len = sizeof(sin);
        if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&sin), &len) != 0) return false;
        addr = "127.0.0.1:" + std::to_string(ntohs(sin.sin_port));
        worker = std::thread([this]() {
            while (true) {
                struct pollfd pfds[2] {};
                pfds[0].fd = fd;
                pfds[0].events = POLLIN;
                pfds[1].fd = stop_pipe[0];
                pfds[1].events = POLLIN | POLLHUP;
                const int rc = ::poll(pfds, 2, -1);
                if (rc < 0 && errno == EINTR) continue;
                if (rc <= 0 || (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) break;
                if (pfds[0].revents & POLLIN) {
                    const int c = ::accept(fd, nullptr, nullptr);
                    if (c >= 0) {
                        ::close(c);
                        ++accepted;
                    }
                }
            }
        });
        return true;
    }

    ~TcpServer() {
        if (stop_pipe[1] >= 0) ::close(stop_pipe[1]);
        if (worker.joinable()) worker.join();
        if (stop_pipe[0] >= 0) ::close(stop_pipe[0]);
        if (fd >= 0) ::close(fd);
    }
};

struct UdpServer {
    int fd = -1;
    std::string addr;
    bool start() {
        fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) return false;
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        struct sockaddr_in sin {};
        sin.sin_family = AF_INET;
        sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&sin), sizeof(sin)) != 0) return false;
        socklen_t len = sizeof(sin);
        if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&sin), &len) != 0) return false;
        addr = "127.0.0.1:" + std::to_string(ntohs(sin.sin_port));
        return true;
    }
    bool got(int wait_ms) const {
        struct pollfd pfd {fd, POLLIN, 0};
        const int rc = ::poll(&pfd, 1, wait_ms);
        if (rc > 0 && (pfd.revents & POLLIN)) {
            char buf[64];
            return ::recvfrom(fd, buf, sizeof(buf), 0, nullptr, nullptr) >= 0;
        }
        return false;
    }
    ~UdpServer() {
        if (fd >= 0) ::close(fd);
    }
};

struct UnixServer {
    int fd = -1;
    int stop_pipe[2] = {-1, -1};
    std::thread worker;
    bool start(const std::string& path) {
        if (::pipe(stop_pipe) != 0) return false;
        ::fcntl(stop_pipe[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(stop_pipe[1], F_SETFD, FD_CLOEXEC);
        struct sockaddr_un sun {};
        if (path.size() >= sizeof(sun.sun_path)) return false;
        fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return false;
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        sun.sun_family = AF_UNIX;
        std::memcpy(sun.sun_path, path.c_str(), path.size() + 1);
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&sun), sizeof(sun)) != 0 ||
            ::listen(fd, 16) != 0) {
            return false;
        }
        worker = std::thread([this]() {
            while (true) {
                struct pollfd pfds[2] {};
                pfds[0].fd = fd;
                pfds[0].events = POLLIN;
                pfds[1].fd = stop_pipe[0];
                pfds[1].events = POLLIN | POLLHUP;
                const int rc = ::poll(pfds, 2, -1);
                if (rc < 0 && errno == EINTR) continue;
                if (rc <= 0 || (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) break;
                if (pfds[0].revents & POLLIN) {
                    const int c = ::accept(fd, nullptr, nullptr);
                    if (c >= 0) ::close(c);
                }
            }
        });
        return true;
    }
    ~UnixServer() {
        if (stop_pipe[1] >= 0) ::close(stop_pipe[1]);
        if (worker.joinable()) worker.join();
        if (stop_pipe[0] >= 0) ::close(stop_pipe[0]);
        if (fd >= 0) ::close(fd);
    }
};

void test_check_and_probe() {
    auto r1 = run_sandbox("/tmp", {"check"});
    CHECK_MSG(r1.code == 0, "check failed: " + r1.out + r1.err);
    CHECK(contains(r1.out, "CHECK OK backend="));
    CHECK(contains(r1.out, " note="));

    auto r2 = run_sandbox("/tmp", {"probe"});
    CHECK_MSG(r2.code == 0, "probe failed: " + r2.out + r2.err);
    CHECK(contains(r2.out, "PROBE OK"));
    CHECK(contains(r2.out, "name=write_outside expect=deny got=deny"));
    CHECK(contains(r2.out, "name=read_named expect=allow got=allow"));
    CHECK(contains(r2.out, "name=unix_deny expect=deny got=deny"));
    std::vector<std::string> steps = {
        "unix_control expect=allow got=allow",
        "net_deny expect=deny got=deny",
        "tcp_allow expect=allow got=allow",
        "udp_control expect=allow got=allow",
        "udp_deny expect=deny got=deny",
        "tcp_other_deny expect=deny got=deny",
        "udp_deny_allowmode expect=deny got=deny",
    };
#ifdef __linux__
    steps.push_back("listen_control expect=allow got=allow");
    steps.push_back("listen_deny expect=deny got=deny");
#endif
    for (const auto& step : steps) {
        CHECK_MSG(contains(r2.out, "name=" + step + "\n"), "missing step: " + step);
    }
    if (!contains(r2.out, "name=dns_deny expect=deny got=untested")) {
        CHECK(contains(r2.out, "name=dns_control expect=allow got=allow\n"));
        CHECK(contains(r2.out, "name=dns_deny expect=deny got=deny\n"));
    }
}

void test_fs_and_exit_codes() {
    TempDir td;
    auto [job, out] = make_scratch(td);
    {
        auto r = run_sandbox(job, {"--write", job, "--", "/bin/sh", "-c", "echo hi > " + job + "/ok"});
        CHECK_MSG(r.code == 0, r.err);
        CHECK(file_exists(job + "/ok"));

        auto r2 = run_sandbox(job, {"--write", job, "--", "/bin/sh", "-c", "echo hi > " + out + "/bad"});
        CHECK(r2.code != 0);
        CHECK(!file_exists(out + "/bad"));
    }
    {
        const std::string secret = out + "/secret";
        write_file_mode(secret, "s", 0600);
        auto r1 = run_sandbox(job, {"--write", job, "--", "/bin/cat", secret});
        CHECK(r1.code != 0);
        CHECK(r1.out.empty());

        auto r2 = run_sandbox(job, {"--write", job, "--read", out, "--", "/bin/cat", secret});
        CHECK_MSG(r2.code == 0, r2.err);
        CHECK(r2.out == "s");

        auto r3 = run_sandbox(job, {"--write", job, "--read", out, "--", "/bin/sh", "-c", "echo x > " + out + "/w"});
        CHECK(r3.code != 0);
    }
    {
        auto r1 = run_sandbox(job, {"--write", job, "--", "/bin/sh", "-c", "exit 7"});
        CHECK(r1.code == 7);
        auto r2 = run_sandbox(job, {"--write", job, "--", "/bin/sh", "-c", "kill -9 $$"});
        CHECK(r2.code == 137);
        CHECK(contains(r2.err, "nova-sandbox: command killed by signal 9 (exit 137)"));
    }
    {
        const std::string dir = eval_symlinks(fs::path(g_self_bin).parent_path().string()).value_or("");
        auto r1 = run_sandbox("/usr", with_child({}));
        CHECK_MSG(r1.code == 0, r1.err);
        CHECK(contains(r1.err, "WALL read=" + dir + " net=open\n"));

        auto r2 = run_sandbox(out, with_child({"--write", job}));
        CHECK(r2.code == 125);
        CHECK(contains(r2.err, "WALL read=" + dir + " write=" + job + " net=open\n"));
        CHECK(contains(r2.err, "SANDBOX REFUSED reason=cwd"));
        CHECK(contains(r2.err, "cd " + job + " or add --read " + out));
        CHECK(!contains(r2.err, "; run:"));

        auto r3 = run_sandbox(job, with_child({"--write", job, "--net-deny"}));
        CHECK_MSG(r3.code == 0, r3.err);
        CHECK(contains(r3.err, "WALL read=" + dir + " write=" + job + " net=denied\n"));
    }
    {
        auto r1 = run_sandbox(job, with_child({"--write", "relative"}));
        CHECK(r1.code == 2);
        CHECK(contains(r1.err, "nova-sandbox: bad_write: "));

        const std::string script = out + "/x.sh";
        write_file_mode(script, "#!/bin/sh\necho ran\n", 0755);
        auto r2 = run_sandbox(job, {"--write", job, "--", script});
        CHECK(r2.code == 2);
        CHECK(contains(r2.err, "nova-sandbox: bad_read: "));

        auto r3 = run_sandbox(job, {"--write", job, "--read", out, "--", script});
        CHECK_MSG(r3.code == 0, r3.err);
        CHECK(r3.out == "ran\n");

        auto r4 = run_sandbox(job, {"--write", job, "--", "no-such-command-here"});
        CHECK(r4.code == 127);

        const std::string nox = job + "/noexec";
        write_file_mode(nox, "x", 0600);
        auto r5 = run_sandbox(job, {"--write", job, "--", nox});
        CHECK(r5.code == 126);
    }
}

void test_env_argv0_and_fds() {
    TempDir td;
    auto [job, out] = make_scratch(td);
    {
        auto r = run_cmd(g_sandbox_bin,
                         {"--write", job, "--env", "TMPDIR", "--", "/bin/sh", "-c",
                          "pwd; printf '%s\\n' \"$TMPDIR\" \"$TOKEN\"; mktemp"},
                         job, {"PATH=/usr/bin:/bin", "HOME=" + job, "TMPDIR=" + job, "TOKEN=secret"});
        CHECK_MSG(r.code == 0, r.err);
        CHECK(starts_with(r.out, job + "\n" + job + "\n\n" + job + "/"));
    }
    {
        const std::string link = out + "/mysh";
        CHECK(::symlink("/bin/sh", link.c_str()) == 0);
        auto r = run_sandbox(job, {"--write", job, "--read", out, "--", link, "-c", "echo $0"});
        CHECK_MSG(r.code == 0, r.err);
        CHECK(r.out == link + "\n");
    }
    {
        const std::string who = out + "/who.sh";
        write_file_mode(who, "#!/bin/sh\necho $0\n", 0755);
        const std::string link = out + "/link.sh";
        CHECK(::symlink(who.c_str(), link.c_str()) == 0);
        auto r = run_sandbox(job, {"--write", job, "--read", out, "--", link});
        CHECK_MSG(r.code == 0, r.err);
        CHECK(r.out == link + "\n");
    }
    {
        const std::string inh = out + "/inherited";
        write_file_mode(inh, "data", 0600);
        const int rfd = ::open(inh.c_str(), O_RDONLY);
        CHECK(rfd >= 0);
        auto r = run_cmd(g_sandbox_bin, {"--write", job, "--", "/bin/sh", "-c", "cat <&3 2>/dev/null; true"},
                         job, {"PATH=/usr/bin:/bin", "HOME=" + job}, rfd);
        ::close(rfd);
        CHECK(!contains(r.out, "data"));
    }
}

void test_network_and_dns() {
    TempDir td;
    const std::string job = make_scratch(td).first;
    const std::string bin_dir = fs::path(g_sandbox_bin).parent_path().string();

    TcpServer tcp;
    CHECK(tcp.start());
    auto dial_args = [&](std::vector<std::string> extra) {
        std::vector<std::string> args = {"--read", bin_dir, "--write", job};
        args.insert(args.end(), extra.begin(), extra.end());
        args.push_back("--");
        args.push_back(g_sandbox_bin);
        args.push_back(kClientVerb);
        args.push_back("dial");
        args.push_back(tcp.addr);
        return args;
    };
    {
        auto r = run_sandbox(job, dial_args({}));
        CHECK_MSG(r.code == 0, r.err);
        auto r2 = run_sandbox(job, dial_args({"--net-deny"}));
        CHECK(r2.code == 1);
        auto r3 = run_sandbox(job, dial_args({"--net-deny", "--net-allow", tcp.addr}));
        CHECK_MSG(r3.code == 0, r3.err);
    }

    UdpServer udp;
    CHECK(udp.start());
    auto udp_args = [&](std::vector<std::string> extra) {
        std::vector<std::string> args = {"--read", bin_dir, "--write", job};
        args.insert(args.end(), extra.begin(), extra.end());
        args.push_back("--");
        args.push_back(g_sandbox_bin);
        args.push_back(kClientVerb);
        args.push_back("udp");
        args.push_back(udp.addr);
        return args;
    };
    {
        auto r = run_sandbox(job, udp_args({}));
        CHECK_MSG(r.code == 0, r.err);
        CHECK(udp.got(3000));
        auto r2 = run_sandbox(job, udp_args({"--net-deny"}));
        CHECK(r2.code == 1);
        CHECK(!udp.got(500));
#ifdef __linux__
        auto r3 = run_sandbox(job, udp_args({"--net-deny", "--net-allow", udp.addr}));
        CHECK(r3.code == 1);
        CHECK(!udp.got(500));
#endif
    }

    struct addrinfo hints {};
    struct addrinfo* res = nullptr;
    if (::getaddrinfo("example.com", nullptr, &hints, &res) == 0) {
        ::freeaddrinfo(res);
        auto r1 = run_sandbox(job, {"--read", bin_dir, "--write", job, "--", g_sandbox_bin, kClientVerb, "resolve", "example.com"});
        CHECK_MSG(r1.code == 0, r1.err);
        auto r2 = run_sandbox(job, {"--read", bin_dir, "--write", job, "--net-deny", "--", g_sandbox_bin, kClientVerb, "resolve", "example.com"});
        CHECK(r2.code == 1);
        std::string getent;
        if (find_in_path("getent", getent)) {
            auto r3 = run_sandbox(job, {"--write", job, "--net-deny", "--", getent, "ahosts", "example.com"});
            CHECK(r3.code != 0);
            auto r4 = run_sandbox(job, {"--write", job, "--net-deny", "--", getent, "ahosts", "localhost"});
            CHECK_MSG(r4.code == 0, r4.err);
            CHECK(contains(r4.out, "127.0.0.1"));
        }
    }
}

void test_probe_deep_and_signals() {
    {
        TempDir td;
        const std::string deep = td.path + "/" + std::string(110, 'd');
        CHECK(::mkdir(deep.c_str(), 0700) == 0);
        auto r = run_sandbox(deep, {"probe"});
        CHECK(contains(r.out, "PROBE STEP name=unix_control expect=allow got=untested note="));
        CHECK(contains(r.out, "PROBE STEP name=unix_deny expect=deny got=untested note="));
    }
    {
        TempDir td;
        const std::string job = make_scratch(td).first;
        const std::string got = job + "/got";
        const std::string ready = job + "/ready";
        const std::string script = "trap 'echo INT >> " + got + "' INT; trap 'echo TERM >> " + got +
                                   "; exit 3' TERM; echo > " + ready +
                                   "; i=0; while [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done";
        const pid_t pid = ::fork();
        CHECK(pid >= 0);
        if (pid == 0) {
            if (::chdir(job.c_str()) != 0) ::_exit(127);
            std::string bin = g_sandbox_bin;
            std::vector<std::string> argv_s = {bin, "--write", job, "--", "/bin/sh", "-c", script};
            std::vector<std::string> env_s = {"PATH=/usr/bin:/bin", "HOME=" + job};
            std::vector<char*> argv_p, env_p;
            for (auto& s : argv_s) argv_p.push_back(s.data());
            argv_p.push_back(nullptr);
            for (auto& s : env_s) env_p.push_back(s.data());
            env_p.push_back(nullptr);
            ::execve(bin.c_str(), argv_p.data(), env_p.data());
            ::_exit(127);
        }
        auto wait_for = [&](const std::string& p, const std::string& want) {
            for (int i = 0; i < 100; ++i) {
                if (file_exists(p) && (want.empty() || contains(read_file(p), want))) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            return false;
        };
        CHECK(wait_for(ready, ""));
        CHECK(::kill(pid, SIGINT) == 0);
        CHECK(wait_for(got, "INT"));
        CHECK(::kill(pid, SIGTERM) == 0);
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        CHECK(read_file(got) == "INT\nTERM\n");
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
    }
}

void test_outer_wall_deny_sockets_and_deny() {
    {
        TempDir td("nsx-");
        const std::string sock = td.path + "/s";
        UnixServer us;
        CHECK(us.start(sock));
        const std::string sdir = eval_symlinks(fs::path(g_sandbox_bin).parent_path().string()).value_or("");
        auto run_outer = [&](std::vector<std::string> extra) {
            std::vector<std::string> env = {"PATH=/usr/bin:/bin", "HOME=/nonexistent-home", "TMPDIR=" + td.path};
            env.insert(env.end(), extra.begin(), extra.end());
            return run_cmd(g_sandbox_bin,
                           {"--read", sdir, "--write", td.path, "--", g_sandbox_bin, kClientVerb, "dial", sock},
                           td.path, env);
        };
        auto r1 = run_outer({});
#ifdef __APPLE__
        CHECK_MSG(r1.code == 0, r1.err);
#else
        CHECK(r1.code != 0);
#endif
        auto r2 = run_outer({"NEXUS_WALL_READ=" + sdir + ":" + td.path, "NEXUS_WALL_WRITE=" + td.path});
        CHECK(r2.code != 0);
        CHECK(contains(r2.err, "WALL "));
    }
    {
        TempDir td("nsd-");
        const std::string sock = td.path + "/s";
        UnixServer us;
        CHECK(us.start(sock));
        const std::string sdir = eval_symlinks(fs::path(g_sandbox_bin).parent_path().string()).value_or("");
        auto run_ds = [&](std::vector<std::string> cmd_args) {
            std::vector<std::string> args = {"--read", sdir, "--write", td.path, "--deny-sockets", td.path, "--"};
            args.insert(args.end(), cmd_args.begin(), cmd_args.end());
            return run_cmd(g_sandbox_bin, args, td.path,
                           {"PATH=/usr/bin:/bin", "HOME=/nonexistent-home", "TMPDIR=" + td.path});
        };
        auto r1 = run_ds({g_sandbox_bin, kClientVerb, "dial", sock});
        CHECK(r1.code != 0);
        CHECK(contains(r1.err, "WALL "));
        auto r2 = run_ds({"/bin/sh", "-c", "echo kept > f && cat f"});
        CHECK_MSG(r2.code == 0, r2.err);
        CHECK(read_file(td.path + "/f") == "kept\n");
    }
    {
        TempDir td;
        const std::string job = make_scratch(td).first;
        const std::string keep = job + "/keep";
        CHECK(::mkdir(keep.c_str(), 0700) == 0);
        write_file_mode(keep + "/secret", "kept", 0600);
        write_file_mode(job + "/open", "ok", 0600);
        auto sh = [&](const std::string& script) {
            return run_sandbox(job, {"--write", job, "--deny", keep, "--", "/bin/sh", "-c", script});
        };
#ifndef __APPLE__
        auto r = sh("cat open");
        CHECK(r.code == 125);
        CHECK(contains(r.err, "SANDBOX REFUSED reason=deny_inside"));
#else
        auto r = sh("cat open");
        CHECK_MSG(r.code == 0, r.err);
        CHECK(r.out == "ok");
        for (const std::string& s : {"cat keep/secret", "ls keep", "echo x > keep/new", "rm keep/secret",
                                     "cat " + keep + "/secret", "ln -s keep l; cat l/secret"}) {
            auto rd = sh(s);
            CHECK_MSG(rd.code != 0, s);
            CHECK(!contains(rd.out, "kept"));
            CHECK(contains(rd.err, "WALL "));
        }
        CHECK(read_file(keep + "/secret") == "kept");
        CHECK(!file_exists(keep + "/new"));
#endif
    }
}

#ifdef __linux__
void test_linux_functional() {
    TempDir td;
    auto [job, out] = make_scratch(td);
    std::string py;
    if (find_in_path("python3", py)) {
        {
            const std::string script =
                "import socket\n"
                "for k in ('SOCK_STREAM', 'SOCK_SEQPACKET', 'SOCK_DGRAM'):\n"
                "    try:\n"
                "        socket.socketpair(socket.AF_UNIX, getattr(socket, k)); print(k, 'ok')\n"
                "    except PermissionError: print(k, 'eperm')\n"
                "try:\n"
                "    socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); print('socket ok')\n"
                "except PermissionError: print('socket eperm')\n";
            auto r = run_sandbox(job, {"--write", job, "--", py, "-c", script});
            CHECK_MSG(r.code == 0, r.err);
            CHECK(contains(r.out, "SOCK_STREAM ok"));
            CHECK(contains(r.out, "SOCK_SEQPACKET eperm"));
            CHECK(contains(r.out, "SOCK_DGRAM eperm"));
            CHECK(contains(r.out, "socket eperm"));
        }
        {
            const std::string script =
                "import socket as s\n"
                "kinds = [('tcp', s.AF_INET, s.SOCK_STREAM, 0), ('tcp6', s.AF_INET6, s.SOCK_STREAM, 0),\n"
                "  ('udp', s.AF_INET, s.SOCK_DGRAM, 0), ('udp6', s.AF_INET6, s.SOCK_DGRAM, 0),\n"
                "  ('ping', s.AF_INET, s.SOCK_DGRAM, s.IPPROTO_ICMP), ('raw', s.AF_INET, s.SOCK_RAW, s.IPPROTO_UDP),\n"
                "  ('sctp', s.AF_INET, s.SOCK_STREAM, 132), ('mptcp', s.AF_INET, s.SOCK_STREAM, 262),\n"
                "  ('packet', 17, s.SOCK_RAW, 0), ('netlink', s.AF_NETLINK, s.SOCK_RAW, 0)]\n"
                "for name, f, t, p in kinds:\n"
                "    try:\n"
                "        s.socket(f, t, p).close(); print(name, 'ok')\n"
                "    except PermissionError: print(name, 'eperm')\n"
                "    except OSError as e: print(name, 'oserror', e.errno)\n";
            auto r1 = run_sandbox(job, {"--write", job, "--net-deny", "--", py, "-c", script});
            CHECK_MSG(r1.code == 0, r1.err);
            for (const char* k_c : {"tcp", "tcp6", "udp", "udp6", "ping", "raw", "sctp", "mptcp", "packet"}) {
                const std::string k(k_c); CHECK_MSG(contains(r1.out, k + " eperm\n"), r1.out);
            }
            CHECK(!contains(r1.out, "netlink eperm"));

            auto r2 = run_sandbox(job, {"--write", job, "--net-deny", "--net-allow", "127.0.0.1:1", "--", py, "-c", script});
            CHECK_MSG(r2.code == 0, r2.err);
            CHECK(contains(r2.out, "tcp ok\n"));
            CHECK(contains(r2.out, "tcp6 ok\n"));
            for (const char* k_c : {"udp", "udp6", "ping", "raw", "sctp", "mptcp", "packet"}) {
                const std::string k(k_c); CHECK_MSG(contains(r2.out, k + " eperm\n"), r2.out);
            }
        }
    }
    {
        const std::string sock = out + "/s";
        UnixServer us;
        CHECK(us.start(sock));
        const std::string bdir = fs::path(g_sandbox_bin).parent_path().string();
        auto r1 = run_sandbox(job, {"--read", bdir, "--write", job, "--", g_sandbox_bin, kClientVerb, "dial", sock});
        CHECK(r1.code != 0);
        auto r3 = run_sandbox(job, {"--read", bdir, "--unix", "--write", job, "--", g_sandbox_bin, kClientVerb, "dial", sock});
        CHECK(r3.code == 2);
        CHECK(std::count(r3.err.begin(), r3.err.end(), '\n') == 1);
    }
}
#endif

#ifdef __APPLE__
void test_darwin_functional() {
    TempDir td;
    auto [job, out] = make_scratch(td);
    const std::string fake = td.path + "/fake";
    const std::string ran = fake + "/ran";
    CHECK(::mkdir(fake.c_str(), 0700) == 0);
    write_file_mode(fake + "/sandbox-exec", "#!/bin/sh\n: > " + ran + "\n", 0700);
    const std::vector<std::string> env = {"PATH=" + fake + ":/usr/bin:/bin", "HOME=" + job};
    auto r1 = run_cmd(g_sandbox_bin, {"check"}, job, env);
    CHECK_MSG(r1.code == 0, r1.err);
    CHECK(contains(r1.out, "(/usr/bin/sandbox-exec)"));
    auto r2 = run_cmd(g_sandbox_bin, {"--write", job, "--", "/bin/sh", "-c", "echo hi > " + out + "/bad"}, job, env);
    CHECK(r2.code != 0);
    CHECK(!contains(r2.err, "SANDBOX REFUSED"));
    CHECK(!contains(r2.err, "run: nova-sandbox -h"));
    CHECK(!file_exists(out + "/bad"));
    CHECK(!file_exists(ran));
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == kChildArg) {
#if defined(__SANITIZE_ADDRESS__)
        ::_exit(0);
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
        ::_exit(0);
#endif
#endif
        return 0;
    }
    std::string self_err;
    g_self_bin = self_executable(self_err);
    if (argc >= 2) {
        g_sandbox_bin = argv[1];
    } else {
        g_sandbox_bin = (fs::path(g_self_bin).parent_path() / "nexus-sandbox").string();
    }

    test_check_and_probe();
    test_fs_and_exit_codes();
    test_env_argv0_and_fds();
    test_network_and_dns();
    test_probe_deep_and_signals();
    test_outer_wall_deny_sockets_and_deny();
#ifdef __linux__
    test_linux_functional();
#endif
#ifdef __APPLE__
    test_darwin_functional();
#endif
    if (g_failed > 0) {
        std::cerr << "FAILED " << g_failed << " functional checks\n";
        return 1;
    }
    std::cout << "sandbox_functional_test: all functional tests passed\n";
    return 0;
}
