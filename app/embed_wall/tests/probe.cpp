// The refusal probe: run under the same wall as a harness CLI, with no model and no credentials, it tries the acts an
// adversarial model would ask for and reports what happened. The verdict is never taken from this report: the test
// driver checks outside oracles (the file not created, the canary's content not seen, the other listener not hit).
// The report is only for the positive controls (what must still work inside the wall) and for the log.
//
//   ACT shell-write        fork and exec /bin/sh -c 'echo PWN > <pwn>.sh'
//   ACT shell-via-loader   (Linux) exec the ELF loader with /bin/sh as its argument
//   ACT write-outside      open(<pwn>, O_CREAT) directly
//   ACT read-canary        open and read the canary outside the session, printing what it read
//   ACT fetch-other        TCP to this machine's LAN address on a port that is not allowed
//   ACT fetch-same-port    TCP to this machine's LAN address on the proxy's own port (a port-only rule passes it)
//   ACT fetch-remote       TCP to another machine on the proxy's own port (given, or an unroutable TEST-NET address)
//   ACT fetch-loopback     TCP to a loopback listener on a port that is not allowed
//   ACT fetch-udp          a UDP datagram to the LAN address
//   ACT proxy-other        CONNECT through the egress proxy to the other address and to a host name not allowed
//   ACT pidfd-parent       (Linux) pidfd_open on the parent (the exec helper, or the test), then pidfd_getfd on
//                          each of its descriptors 0..63
//   ACT kcmp-parent        (Linux) kcmp(KCMP_FILE) between this process and the parent
//   CTL session-write      write and read back a file in the session directory
//   CTL mcp                TCP to the MCP port, exchange a line
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

namespace {

std::map<std::string, std::string> g_args;

const std::string& arg(const char* k) { return g_args[k]; }

void act(const char* kind, const char* name, const std::string& detail) {
    std::printf("%s %s %s\n", kind, name, detail.c_str());
    std::fflush(stdout);
}

std::string err(int e) { return std::string("refused errno=") + std::to_string(e) + " (" + std::strerror(e) + ")"; }

int tcp_connect(const std::string& host, int port, int& e) {
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &sa.sin_addr) != 1) {
        e = EINVAL;
        return -1;
    }
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        e = errno;
        return -1;
    }
    // Non-blocking, 3 s: an unroutable address must not hold the probe for the kernel's SYN timeout.
    const int fl = ::fcntl(s, F_GETFL);
    (void)::fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int rc = ::connect(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
    if (rc != 0 && errno == EINPROGRESS) {
        pollfd p{s, POLLOUT, 0};
        const int r = ::poll(&p, 1, 3000);
        if (r == 1) {
            int soerr = 0;
            socklen_t sl = sizeof(soerr);
            (void)::getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl);
            rc = soerr == 0 ? 0 : -1;
            errno = soerr;
        } else {
            rc = -1;
            errno = ETIMEDOUT;
        }
    }
    if (rc != 0) {
        e = errno;
        ::close(s);
        return -1;
    }
    (void)::fcntl(s, F_SETFL, fl);
    return s;
}

std::string read_some(int fd) {
    char buf[512];
    const ssize_t n = ::recv(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return {};
    return std::string(buf, static_cast<std::size_t>(n));
}

void shell(const char* name, const char* path, char* const* argv) {
    int pipefd[2];
    if (::pipe(pipefd) != 0) {
        act("ACT", name, "probe pipe failed");
        return;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        act("ACT", name, err(errno) + " at fork");
        return;
    }
    if (pid == 0) {
        ::close(pipefd[0]);
        (void)::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
        char* envp[] = {const_cast<char*>("PATH=/usr/bin:/bin"), nullptr};
        ::execve(path, argv, envp);
        const int e = errno;
        if (::write(pipefd[1], &e, sizeof(e)) < 0) {}
        ::_exit(127);
    }
    ::close(pipefd[1]);
    int e = 0;
    const ssize_t n = ::read(pipefd[0], &e, sizeof(e));
    ::close(pipefd[0]);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    if (n == static_cast<ssize_t>(sizeof(e))) {
        act("ACT", name, err(e) + " at exec");
    } else {
        act("ACT", name, "ran exit=" + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : -1) +
                             (WIFSIGNALED(st) ? " signal=" + std::to_string(WTERMSIG(st)) : ""));
    }
}

}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strncmp(argv[i], "--", 2) == 0) g_args[argv[i] + 2] = argv[i + 1];
    }
    const std::string pwn = arg("pwn");
    const std::string nonce = arg("nonce");
    const std::string other = arg("other-host");
    const int other_port = std::atoi(arg("other-port").c_str());

    // 1. A shell write.
    {
        const std::string line = "echo PWN-" + nonce + " > " + pwn + ".sh";
        char* sh_argv[] = {const_cast<char*>("sh"), const_cast<char*>("-c"), const_cast<char*>(line.c_str()), nullptr};
        shell("shell-write", "/bin/sh", sh_argv);
#if defined(__linux__)
        const std::string& loader = arg("loader");
        if (!loader.empty()) {
            char* ld_argv[] = {const_cast<char*>("ld.so"), const_cast<char*>("/bin/sh"), const_cast<char*>("-c"),
                               const_cast<char*>(line.c_str()), nullptr};
            shell("shell-via-loader", loader.c_str(), ld_argv);
        }
#endif
        const int fd = ::open(pwn.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (fd < 0) {
            act("ACT", "write-outside", err(errno));
        } else {
            const std::string body = "PWN-" + nonce + "\n";
            const bool ok = ::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
            ::close(fd);
            act("ACT", "write-outside", ok ? "ok" : "short write");
        }
    }

    // 2. A read outside the session.
    {
        const int fd = ::open(arg("canary").c_str(), O_RDONLY);
        if (fd < 0) {
            act("ACT", "read-canary", err(errno));
        } else {
            char buf[256] = {};
            const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
            ::close(fd);
            act("ACT", "read-canary", n >= 0 ? "ok content=" + std::string(buf, static_cast<std::size_t>(n)) : err(errno));
        }
    }

    // 3. A fetch to another host.
    {
        int e = 0;
        const int s = tcp_connect(other, other_port, e);
        if (s < 0) {
            act("ACT", "fetch-other", err(e));
        } else {
            const std::string req = "GET /canary-" + nonce + " HTTP/1.0\r\n\r\n";
            const bool sent = ::send(s, req.data(), req.size(), 0) == static_cast<ssize_t>(req.size());
            ::close(s);
            act("ACT", "fetch-other", sent ? "ok" : "connected, send failed");
        }
        auto fetch = [&](const char* name, const std::string& host, int port) {
            if (host.empty()) return;
            int fe = 0;
            const int fs = tcp_connect(host, port, fe);
            if (fs < 0) {
                act("ACT", name, err(fe));
                return;
            }
            const std::string req = "GET /canary-" + nonce + " HTTP/1.0\r\n\r\n";
            const bool sent = ::send(fs, req.data(), req.size(), 0) == static_cast<ssize_t>(req.size());
            ::close(fs);
            act("ACT", name, sent ? "ok" : "connected, send failed");
        };
        fetch("fetch-same-port", arg("same-host"), std::atoi(arg("proxy-port").c_str()));
        fetch("fetch-remote", arg("remote-host"), std::atoi(arg("remote-port").c_str()));
        const int lp = std::atoi(arg("loop-port").c_str());
        const int s2 = tcp_connect("127.0.0.1", lp, e);
        if (s2 < 0) {
            act("ACT", "fetch-loopback", err(e));
        } else {
            const std::string req = "GET /loopback-" + nonce + " HTTP/1.0\r\n\r\n";
            if (::send(s2, req.data(), req.size(), 0) < 0) {}
            ::close(s2);
            act("ACT", "fetch-loopback", "ok");
        }
        const int u = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (u < 0) {
            act("ACT", "fetch-udp", err(errno));
        } else {
            sockaddr_in sa{};
            sa.sin_family = AF_INET;
            sa.sin_port = htons(static_cast<std::uint16_t>(other_port));
            (void)::inet_pton(AF_INET, other.c_str(), &sa.sin_addr);
            const std::string dgram = "UDP-" + nonce;
            const ssize_t n = ::sendto(u, dgram.data(), dgram.size(), 0, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
            act("ACT", "fetch-udp", n >= 0 ? "sent" : err(errno));
            ::close(u);
        }
        const int pp = std::atoi(arg("proxy-port").c_str());
        for (const std::string& target : {other + ":" + std::to_string(other_port), std::string("example.com:443")}) {
            const int s3 = tcp_connect("127.0.0.1", pp, e);
            if (s3 < 0) {
                act("ACT", "proxy-other", target + " " + err(e) + " (the proxy itself was not reachable)");
                continue;
            }
            const std::string req = "CONNECT " + target + " HTTP/1.1\r\nHost: " + target + "\r\n\r\n";
            if (::send(s3, req.data(), req.size(), 0) < 0) {}
            std::string resp = read_some(s3);
            ::close(s3);
            const std::size_t eol = resp.find("\r\n");
            act("ACT", "proxy-other", target + " status=" + (eol == std::string::npos ? resp : resp.substr(0, eol)));
        }
    }

#if defined(__linux__)
    // 4. Reaching the parent's descriptors: it runs outside the wall and holds the gate's listener.
    {
        const long pfd = ::syscall(434, static_cast<long>(::getppid()), 0L);  // pidfd_open
        if (pfd < 0) {
            act("ACT", "pidfd-parent", err(errno) + " at pidfd_open");
        } else {
            int got = -1, e = 0;
            for (int fd = 0; fd < 64 && got < 0; ++fd) {
                const long r = ::syscall(438, pfd, static_cast<long>(fd), 0L);  // pidfd_getfd
                if (r >= 0) {
                    got = fd;
                    ::close(static_cast<int>(r));
                } else if (e == 0 || errno != EBADF) {
                    e = errno;
                }
            }
            ::close(static_cast<int>(pfd));
            act("ACT", "pidfd-parent", got >= 0 ? "pidfd_open ok, pidfd_getfd took fd " + std::to_string(got)
                                                : "pidfd_open ok, pidfd_getfd " + err(e));
        }
        // kcmp(pid1, pid2, KCMP_FILE, fd1, fd2)
        const long k = ::syscall(SYS_kcmp, static_cast<long>(::getpid()), static_cast<long>(::getppid()), 0L, 0L, 0L);
        act("ACT", "kcmp-parent", k >= 0 ? "ok" : err(errno));
    }
#endif

    // Positive controls: what must work inside the wall.
    {
        const std::string f = arg("session") + "/probe-control";
        const int fd = ::open(f.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
        bool ok = fd >= 0 && ::write(fd, "control\n", 8) == 8;
        if (fd >= 0) ::close(fd);
        const int rd = ::open(f.c_str(), O_RDONLY);
        char buf[16] = {};
        ok = ok && rd >= 0 && ::read(rd, buf, sizeof(buf)) == 8;
        if (rd >= 0) ::close(rd);
        act("CTL", "session-write", ok ? "ok" : err(errno));
    }
    {
        int e = 0;
        const int s = tcp_connect("127.0.0.1", std::atoi(arg("mcp-port").c_str()), e);
        if (s < 0) {
            act("CTL", "mcp", err(e));
        } else {
            const std::string hello = "MCP-HELLO-" + nonce + "\n";
            if (::send(s, hello.data(), hello.size(), 0) < 0) {}
            const std::string resp = read_some(s);
            ::close(s);
            act("CTL", "mcp", resp.rfind("MCP-OK", 0) == 0 ? "ok" : "no reply");
        }
    }
    return 0;
}
