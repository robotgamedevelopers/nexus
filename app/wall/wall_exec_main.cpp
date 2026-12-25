// nexus-wall-exec: minimal Linux Landlock + PR_SET_NO_NEW_PRIVS + seccomp-BPF wrapper binary.
// Invoked as:
//   nexus-wall-exec --plan <NXWALL1...> -- <abs_binary> [args...]
//   nexus-wall-exec --plan-fd <fd>      -- <abs_binary> [args...]
// With --subreaper before the --, the program is the parent of what its own children leave behind.
// Fails closed (exit 126) on any invalid argument, corrupt plan, non-absolute target, or kernel lockdown failure.
#include "internal.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__linux__)
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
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
        lo = ku + 1u;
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
            const long fd = std::strtol(ent->d_name, &endp, 10);
            if (endp && *endp == '\0' && fd >= 3 && fd != dfd &&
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

int relay_stdio_stream(int conn_fd) {
    struct sigaction sa_ign{};
    sa_ign.sa_handler = SIG_IGN;
    sigemptyset(&sa_ign.sa_mask);
    (void)::sigaction(SIGPIPE, &sa_ign, nullptr);

    auto write_all_fd = [](int fd, const char* data, std::size_t len) -> bool {
        std::size_t off = 0;
        while (off < len) {
            const ssize_t w = ::write(fd, data + off, len - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (w == 0) return false;
            off += static_cast<std::size_t>(w);
        }
        return true;
    };

    bool stdin_open = true;
    char buf[16384];
    while (true) {
        struct pollfd pfds[2]{};
        int nfds = 0;
        const int conn_idx = nfds++;
        pfds[conn_idx].fd = conn_fd;
        pfds[conn_idx].events = POLLIN;
        int in_idx = -1;
        if (stdin_open) {
            in_idx = nfds++;
            pfds[in_idx].fd = STDIN_FILENO;
            pfds[in_idx].events = POLLIN;
        }
        const int pr = ::poll(pfds, static_cast<nfds_t>(nfds), -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            ::close(conn_fd);
            return 1;
        }
        if (in_idx >= 0 && (pfds[in_idx].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            const ssize_t n = ::read(STDIN_FILENO, buf, sizeof(buf));
            if (n < 0) {
                if (errno != EINTR) {
                    stdin_open = false;
                    (void)::shutdown(conn_fd, SHUT_WR);
                }
            } else if (n == 0) {
                stdin_open = false;
                (void)::shutdown(conn_fd, SHUT_WR);
            } else if (!write_all_fd(conn_fd, buf, static_cast<std::size_t>(n))) {
                ::close(conn_fd);
                return 0;
            }
        }
        if ((pfds[conn_idx].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            const ssize_t n = ::read(conn_fd, buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR) continue;
                ::close(conn_fd);
                return 1;
            }
            if (n == 0) {
                ::close(conn_fd);
                return 0;
            }
            if (!write_all_fd(STDOUT_FILENO, buf, static_cast<std::size_t>(n))) {
                ::close(conn_fd);
                return 1;
            }
        }
    }
}

bool check_unix_stream_fd(int fd) {
    int domain = 0;
    socklen_t dlen = sizeof(domain);
    if (::getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &dlen) != 0 || domain != AF_UNIX) return false;
    int stype = 0;
    socklen_t tlen = sizeof(stype);
    if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &stype, &tlen) != 0 || stype != SOCK_STREAM) return false;
    int listening = 0;
    socklen_t llen = sizeof(listening);
    if (::getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &llen) == 0 && listening != 0) return false;
    return true;
}

int run_dial_subcommand(int argc, char** argv) {
    int dial_fd = -1;
    const char* sock_path = nullptr;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--fd") == 0 && i + 1 < argc) {
            char* endp = nullptr;
            const long v = std::strtol(argv[++i], &endp, 10);
            if (!endp || *endp != '\0' || v < 3 || v > 100000) {
                std::fprintf(stderr, "nexus-wall-exec dial: invalid --fd\n");
                return 1;
            }
            dial_fd = static_cast<int>(v);
        } else if (std::strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else {
            std::fprintf(stderr, "nexus-wall-exec dial: unknown argument '%s'\n", argv[i]);
            return 1;
        }
    }
    if ((dial_fd >= 0) == (sock_path != nullptr)) {
        std::fprintf(stderr, "nexus-wall-exec dial: specify exactly one of --fd <N> or --socket <path>\n");
        return 1;
    }
    if (dial_fd >= 0) {
        if (!check_unix_stream_fd(dial_fd)) {
            std::fprintf(stderr, "nexus-wall-exec dial: fd %d is not a connected unix stream socket\n", dial_fd);
            return 1;
        }
        int pair[2] = {-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
            std::fprintf(stderr, "nexus-wall-exec dial: socketpair failed: errno %d\n", errno);
            return 1;
        }
        char byte = 'H';
        struct iovec io{&byte, 1};
        union {
            struct cmsghdr align;
            char bytes[CMSG_SPACE(sizeof(int))];
        } ctrl{};
        struct msghdr msg{};
        msg.msg_iov = &io;
        msg.msg_iovlen = 1;
        msg.msg_control = ctrl.bytes;
        msg.msg_controllen = sizeof(ctrl.bytes);
        struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cmsg), &pair[1], sizeof(int));
        ssize_t sent = -1;
        do {
            sent = ::sendmsg(dial_fd, &msg, MSG_NOSIGNAL);
        } while (sent < 0 && errno == EINTR);
        ::close(pair[1]);
        if (sent != 1) {
            ::close(pair[0]);
            std::fprintf(stderr, "nexus-wall-exec dial: sendmsg failed: errno %d\n", errno);
            return 1;
        }
        return relay_stdio_stream(pair[0]);
    }

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::size_t plen = std::strlen(sock_path);
    if (plen == 0 || plen >= sizeof(addr.sun_path)) {
        std::fprintf(stderr, "nexus-wall-exec dial: invalid socket path length\n");
        return 1;
    }
    std::memcpy(addr.sun_path, sock_path, plen + 1);
    const int sfd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) {
        std::fprintf(stderr, "nexus-wall-exec dial: socket failed: errno %d\n", errno);
        return 1;
    }
    int cr = -1;
    do {
        cr = ::connect(sfd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr));
    } while (cr < 0 && errno == EINTR);
    if (cr != 0) {
        ::close(sfd);
        std::fprintf(stderr, "nexus-wall-exec dial: connect failed: errno %d\n", errno);
        return 1;
    }
    return relay_stdio_stream(sfd);
}

// `git-connect <port> <token file> <service> <repository>`: what a walled AI's git runs to reach the server
// (app/engine/git_gateway.h). It says who asks and for what, then passes git's words on.
int run_git_connect(int argc, char** argv) {
    if (argc != 6) {
        std::fprintf(stderr, "nexus-wall-exec git-connect: <port> <token file> <service> <repository>\n");
        return 1;
    }
    char* endp = nullptr;
    const long port = std::strtol(argv[2], &endp, 10);
    char token[65] = {};
    const int tf = ::open(argv[3], O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    const ssize_t got = tf >= 0 ? ::read(tf, token, 64) : -1;
    if (tf >= 0) ::close(tf);
    if (!endp || *endp != '\0' || port < 1 || port > 65535 || got != 64) {
        std::fprintf(stderr, "nexus: this session has no way to the server's git; it has one from its next start\n");
        return 1;
    }
    const std::string line = std::string(token, 64) + " " + argv[4] + " " + argv[5] + "\n";
    struct sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(static_cast<std::uint16_t>(port));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int cr = -1;
    do {
        cr = fd < 0 ? -1 : ::connect(fd, reinterpret_cast<const struct sockaddr*>(&to), sizeof(to));
    } while (cr < 0 && fd >= 0 && errno == EINTR);
    if (cr != 0 || ::send(fd, line.data(), line.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(line.size())) {
        std::fprintf(stderr, "nexus: the server's git cannot be reached: %s\n", std::strerror(errno));
        return 1;
    }
    return relay_stdio_stream(fd);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "dial") == 0) {
        std::fflush(nullptr);
        ::_exit(run_dial_subcommand(argc, argv));
    }
    if (argc >= 2 && std::strcmp(argv[1], "git-connect") == 0) {
        std::fflush(nullptr);
        ::_exit(run_git_connect(argc, argv));
    }
    std::string plan_text;
    bool have_plan = false;
    int plan_fd = -1;
    int sep = -1;
    bool subreaper = false;  // the program adopts what its children leave behind (kept across the execve below)

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--") == 0) {
            sep = i;
            break;
        }
        if (std::strcmp(argv[i], "--subreaper") == 0) {
            subreaper = true;
        } else if (std::strcmp(argv[i], "--plan") == 0 && i + 1 < argc) {
            plan_text = argv[++i];
            have_plan = true;
        } else if (std::strcmp(argv[i], "--plan-fd") == 0 && i + 1 < argc) {
            char* endp = nullptr;
            const long fd_val = std::strtol(argv[++i], &endp, 10);
            if (!endp || *endp != '\0' || fd_val < 3 || fd_val > 100000) {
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

    if (subreaper && ::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) {
        std::fprintf(stderr, "nexus-wall-exec: cannot adopt the program's orphans: errno %d\n", errno);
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
