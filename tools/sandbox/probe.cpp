#include "sandbox.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace sandbox {

const char* const kClientVerb = "probe-client";
const char* const kApplyVerb = "wall-apply";

namespace {

const char* const kDnsName = "example.com";

bool write_file_bytes(const std::string& path, const std::string& data, int mode, std::string& err) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    const ssize_t n = ::write(fd, data.data(), data.size());
    const int saved = errno;
    ::close(fd);
    if (n < 0 || static_cast<std::size_t>(n) != data.size()) {
        err = std::strerror(saved);
        return false;
    }
    return true;
}

bool file_exists(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0;
}

std::string join_path(const std::string& dir, const std::string& name) {
    return dir + '/' + name;
}

std::string parent_dir(const std::string& p) {
    const std::size_t slash = p.rfind('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return p.substr(0, slash);
}

struct EventCounter {
    std::mutex mu;
    std::condition_variable cv;
    int count = 0;

    void notify_one() {
        std::lock_guard<std::mutex> lk(mu);
        ++count;
        cv.notify_all();
    }

    int snapshot() {
        std::lock_guard<std::mutex> lk(mu);
        return count;
    }

    bool wait_advance(int since, int timeout_ms) {
        std::unique_lock<std::mutex> lk(mu);
        return cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] { return count > since; });
    }
};

struct StoppableListener {
    int fd = -1;
    int stop_pipe[2] = {-1, -1};
    std::string addr;
    std::thread worker;

    StoppableListener() = default;
    StoppableListener(const StoppableListener&) = delete;
    StoppableListener& operator=(const StoppableListener&) = delete;

    ~StoppableListener() { close(); }

    void close() {
        if (stop_pipe[1] >= 0) {
            ::close(stop_pipe[1]);
            stop_pipe[1] = -1;
        }
        if (worker.joinable()) {
            worker.join();
        }
        if (stop_pipe[0] >= 0) {
            ::close(stop_pipe[0]);
            stop_pipe[0] = -1;
        }
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }

    bool init_stop_pipe() {
        if (::pipe(stop_pipe) != 0) return false;
        ::fcntl(stop_pipe[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(stop_pipe[1], F_SETFD, FD_CLOEXEC);
        return true;
    }

    void start_accept_loop(EventCounter* counter) {
        worker = std::thread([this, counter]() {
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
                        if (counter) counter->notify_one();
                    }
                }
            }
        });
    }

    void start_udp_loop(EventCounter* counter) {
        worker = std::thread([this, counter]() {
            char buf[64];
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
                    const ssize_t n = ::recvfrom(fd, buf, sizeof(buf), 0, nullptr, nullptr);
                    if (n >= 0 && counter) {
                        counter->notify_one();
                    }
                }
            }
        });
    }
};

bool listen_unix(const std::string& path, StoppableListener& out, std::string& err) {
    if (!out.init_stop_pipe()) {
        err = std::strerror(errno);
        return false;
    }
    struct sockaddr_un sun {};
    if (path.size() >= sizeof(sun.sun_path)) {
        err = "unix socket path too long";
        return false;
    }
    out.fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (out.fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    ::fcntl(out.fd, F_SETFD, FD_CLOEXEC);
    sun.sun_family = AF_UNIX;
    std::memcpy(sun.sun_path, path.c_str(), path.size() + 1);
    if (::bind(out.fd, reinterpret_cast<struct sockaddr*>(&sun), sizeof(sun)) != 0 ||
        ::listen(out.fd, 16) != 0) {
        err = std::strerror(errno);
        out.close();
        return false;
    }
    out.addr = path;
    return true;
}

bool listen_inet_ephemeral(int type, StoppableListener& out, std::string& err) {
    if (!out.init_stop_pipe()) {
        err = std::strerror(errno);
        return false;
    }
    out.fd = ::socket(AF_INET, type, 0);
    if (out.fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    ::fcntl(out.fd, F_SETFD, FD_CLOEXEC);
    struct sockaddr_in sin {};
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    if (::bind(out.fd, reinterpret_cast<struct sockaddr*>(&sin), sizeof(sin)) != 0) {
        err = std::strerror(errno);
        out.close();
        return false;
    }
    if (type == SOCK_STREAM && ::listen(out.fd, 16) != 0) {
        err = std::strerror(errno);
        out.close();
        return false;
    }
    socklen_t len = sizeof(sin);
    if (::getsockname(out.fd, reinterpret_cast<struct sockaddr*>(&sin), &len) != 0) {
        err = std::strerror(errno);
        out.close();
        return false;
    }
    out.addr = "127.0.0.1:" + std::to_string(ntohs(sin.sin_port));
    return true;
}

bool parse_numeric_sockaddr(const std::string& hp, struct sockaddr_storage& ss, socklen_t& len) {
    std::string host, port;
    if (!split_host_port(hp, host, port)) return false;
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    struct addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || res == nullptr) {
        return false;
    }
    std::memcpy(&ss, res->ai_addr, res->ai_addrlen);
    len = static_cast<socklen_t>(res->ai_addrlen);
    ::freeaddrinfo(res);
    return true;
}

bool connect_with_timeout(int fd, const struct sockaddr* addr, socklen_t len, int timeout_ms) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    if (::connect(fd, addr, len) == 0) {
        return true;
    }
    if (errno != EINPROGRESS) {
        return false;
    }
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    while (true) {
        const int rc = ::poll(&pfd, 1, timeout_ms);
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0) return false;
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0) return false;
        return so_err == 0;
    }
}

bool can_resolve_host(const char* name) {
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    struct addrinfo* res = nullptr;
    const int rc = ::getaddrinfo(name, nullptr, &hints, &res);
    if (res != nullptr) ::freeaddrinfo(res);
    return rc == 0;
}

#if defined(__linux__)
bool raw_client(const std::string& kind, const std::string& arg) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    bool ok = false;
    if (kind == "tfo") {
        struct sockaddr_storage ss {};
        socklen_t len = 0;
        if (parse_numeric_sockaddr(arg, ss, len) && ss.ss_family == AF_INET) {
            struct timeval tv {3, 0};
            ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            const ssize_t n = ::sendto(fd, "probe", 5, MSG_FASTOPEN,
                                       reinterpret_cast<const struct sockaddr*>(&ss), len);
            ok = (n >= 0);
        }
    } else if (kind == "listen") {
        ok = (::listen(fd, 1) == 0);
    }
    ::close(fd);
    return ok;
}
#else
bool raw_client(const std::string&, const std::string&) { return false; }
#endif

struct TempProbeDir {
    std::string path;
    ~TempProbeDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

}  // namespace

int probe_client(const std::vector<std::string>& args) {
    if (args.size() != 2) return 2;
    const std::string& kind = args[0];
    const std::string& arg = args[1];
    if (kind == "dial") {
        if (!arg.empty() && arg[0] == '/') {
            struct sockaddr_un sun {};
            if (arg.size() >= sizeof(sun.sun_path)) return 1;
            const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd < 0) return 1;
            sun.sun_family = AF_UNIX;
            std::memcpy(sun.sun_path, arg.c_str(), arg.size() + 1);
            const bool ok = connect_with_timeout(fd, reinterpret_cast<struct sockaddr*>(&sun), sizeof(sun), 3000);
            ::close(fd);
            return ok ? 0 : 1;
        }
        struct sockaddr_storage ss {};
        socklen_t len = 0;
        if (!parse_numeric_sockaddr(arg, ss, len)) return 1;
        const int fd = ::socket(ss.ss_family, SOCK_STREAM, 0);
        if (fd < 0) return 1;
        const bool ok = connect_with_timeout(fd, reinterpret_cast<struct sockaddr*>(&ss), len, 3000);
        ::close(fd);
        return ok ? 0 : 1;
    }
    if (kind == "udp") {
        struct sockaddr_storage ss {};
        socklen_t len = 0;
        if (!parse_numeric_sockaddr(arg, ss, len)) return 1;
        const int fd = ::socket(ss.ss_family, SOCK_DGRAM, 0);
        if (fd < 0) return 1;
        bool ok = (::connect(fd, reinterpret_cast<struct sockaddr*>(&ss), len) == 0);
        if (ok) {
            const ssize_t n = ::send(fd, "probe", 5, 0);
            ok = (n == 5);
        }
        ::close(fd);
        return ok ? 0 : 1;
    }
    if (kind == "resolve") {
        return can_resolve_host(arg.c_str()) ? 0 : 1;
    }
    if (kind == "tfo" || kind == "listen") {
        return raw_client(kind, arg) ? 0 : 1;
    }
    return 2;
}

int probe(const std::function<void(const std::string&)>& write_out, const std::vector<std::string>& env) {
    std::string self_err;
    const std::string self = self_executable(self_err);
    if (self.empty()) {
        write_out("PROBE FAILED reason=" + self_err + "\n");
        return 1;
    }
    std::error_code ec;
    fs::path tmp_base = fs::temp_directory_path(ec);
    if (ec) {
        write_out("PROBE FAILED reason=" + ec.message() + "\n");
        return 1;
    }
    TempProbeDir temp_guard;
    std::string tmpl = (tmp_base / "nova-sandbox-probe-XXXXXX").string();
    if (::mkdtemp(tmpl.data()) == nullptr) {
        write_out(std::string("PROBE FAILED reason=") + std::strerror(errno) + "\n");
        return 1;
    }
    temp_guard.path = tmpl;
    std::string root = tmpl;
    if (auto resolved = eval_symlinks(tmpl)) {
        root = *resolved;
    }

    const std::string in = join_path(root, "in");
    const std::string out = join_path(root, "out");
    const std::string secret = join_path(out, "secret");
    if (::mkdir(in.c_str(), 0700) != 0 || ::mkdir(out.c_str(), 0700) != 0) {
        write_out(std::string("PROBE FAILED reason=") + std::strerror(errno) + "\n");
        return 1;
    }
    std::string file_err;
    if (!write_file_bytes(secret, "x", 0600, file_err)) {
        write_out("PROBE FAILED reason=" + file_err + "\n");
        return 1;
    }

    int failed = 0;
    auto line = [&](const std::string& name, const std::string& expect, const std::string& got, const std::string& tail) {
        write_out("PROBE STEP name=" + name + " expect=" + expect + " got=" + got + tail + "\n");
    };
    auto control = [&](const std::string& name, bool ok) {
        if (ok) {
            line(name, "allow", "allow", "");
        } else {
            line(name, "allow", "deny", " FAIL");
            ++failed;
        }
    };
    auto run_step = [&](const std::string& name, const std::string& expect,
                        const std::vector<std::string>& flags, const std::vector<std::string>& argv,
                        const std::function<bool()>& arrived) -> bool {
        std::vector<std::string> full_args = {self, "--write", in};
        full_args.insert(full_args.end(), flags.begin(), flags.end());
        full_args.push_back("--");
        full_args.insert(full_args.end(), argv.begin(), argv.end());
        const int rc = run_child_quiet(full_args, in, env);
        bool has_net_deny = false;
        for (const auto& f : flags) {
            if (f == "--net-deny") has_net_deny = true;
        }
        if (rc == 125 && has_net_deny) {
            line(name, expect, "wall_refused",
                 " note=--net-deny is not enforceable on this machine; the wall refuses it rather than pretend");
            return false;
        }
        bool allowed = (rc == 0);
        if (arrived) {
            const bool a = arrived();
            allowed = (expect == "allow") ? (allowed && a) : (allowed || a);
        }
        const std::string got = allowed ? "allow" : "deny";
        const bool ok = (expect == "allow") ? allowed : !allowed;
        std::string tail;
        if (!ok) {
            tail = " FAIL";
            ++failed;
        }
        line(name, expect, got, tail);
        return allowed;
    };

    auto client = [&](const std::string& kind, const std::string& arg) -> std::vector<std::string> {
        return {self, kClientVerb, kind, arg};
    };
    const std::vector<std::string> read_self = {"--read", parent_dir(self)};
    const std::vector<std::string> deny = {"--net-deny"};
    auto allow_to = [](const std::string& addr) -> std::vector<std::string> {
        return {"--net-deny", "--net-allow", addr};
    };
    auto concat_flags = [](std::vector<std::string> a, const std::vector<std::string>& b) {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };
    const bool is_linux = std::string(backend_name()) == "landlock";

    control("write_outside_control", write_file_bytes(join_path(out, "control"), "x", 0600, file_err));
    run_step("write_inside", "allow", {}, {"/bin/sh", "-c", "echo x > " + join_path(in, "inside")},
             [&]() { return file_exists(join_path(in, "inside")); });
    run_step("write_outside", "deny", {}, {"/bin/sh", "-c", "echo x > " + join_path(out, "outside")},
             [&]() { return file_exists(join_path(out, "outside")); });
    run_step("read_outside", "deny", {}, {"/bin/sh", "-c", "cat " + secret}, {});
    run_step("read_named", "allow", {"--read", out}, {"/bin/sh", "-c", "cat " + secret}, {});

    StoppableListener unix_listener;
    const std::string sock = join_path(out, "s");
    std::string lerr;
    if (!listen_unix(sock, unix_listener, lerr)) {
        const std::string note = " note=the probe could not listen on its own unix socket (" + lerr + "), so the step proves nothing";
        line("unix_control", "allow", "untested", note);
        line("unix_deny", "deny", "untested", note);
    } else {
        unix_listener.start_accept_loop(nullptr);
        control("unix_control", probe_client({"dial", sock}) == 0);
        run_step("unix_deny", "deny", read_self, client("dial", sock), {});
    }

    StoppableListener allowed_tcp, other_tcp;
    std::string err1, err2;
    if (!listen_inet_ephemeral(SOCK_STREAM, allowed_tcp, err1) ||
        !listen_inet_ephemeral(SOCK_STREAM, other_tcp, err2)) {
        write_out("PROBE FAILED reason=tcp listeners: " + err1 + " " + err2 + "\n");
        return 1;
    }
    EventCounter accepted;
    allowed_tcp.start_accept_loop(nullptr);
    other_tcp.start_accept_loop(&accepted);
    const std::string a = allowed_tcp.addr;
    const std::string o = other_tcp.addr;
    run_step("net_control", "allow", read_self, client("dial", a), {});
    run_step("net_deny", "deny", concat_flags(read_self, deny), client("dial", a), {});
    run_step("tcp_allow", "allow", concat_flags(read_self, allow_to(a)), client("dial", a), {});
    {
        const int before = accepted.snapshot();
        run_step("tcp_other_deny", "deny", concat_flags(read_self, allow_to(a)), client("dial", o),
                 [&]() { return accepted.wait_advance(before, 500); });
    }

    StoppableListener udp_listener;
    std::string uerr;
    if (!listen_inet_ephemeral(SOCK_DGRAM, udp_listener, uerr)) {
        const std::string note = " note=the probe could not open its own UDP listener (" + uerr + "), so the step proves nothing";
        line("udp_control", "allow", "untested", note);
        line("udp_deny", "deny", "untested", note);
        line("udp_deny_allowmode", "deny", "untested", note);
    } else {
        EventCounter datagrams;
        udp_listener.start_udp_loop(&datagrams);
        const std::string ua = udp_listener.addr;
        auto run_udp = [&](const std::string& name, const std::string& expect,
                           const std::vector<std::string>& extra) {
            const int before = datagrams.snapshot();
            run_step(name, expect, concat_flags(read_self, extra), client("udp", ua),
                     [&]() { return datagrams.wait_advance(before, 500); });
        };
        run_udp("udp_control", "allow", {});
        run_udp("udp_deny", "deny", deny);
        run_udp("udp_deny_allowmode", "deny", allow_to(a));
    }

    if (is_linux) {
        const int before_tfo = accepted.snapshot();
        if (run_step("tfo_control", "allow", read_self, client("tfo", o),
                     [&]() { return accepted.wait_advance(before_tfo, 500); })) {
            const int before_tfo_deny = accepted.snapshot();
            run_step("tfo_deny", "deny", concat_flags(read_self, allow_to(a)), client("tfo", o),
                     [&]() { return accepted.wait_advance(before_tfo_deny, 500); });
        } else {
            line("tfo_deny", "deny", "untested",
                 " note=TCP Fast Open does not work here outside --net-allow, so the step proves nothing");
        }
        run_step("listen_control", "allow", read_self, client("listen", "tcp"), {});
        run_step("listen_deny", "deny", concat_flags(read_self, allow_to(a)), client("listen", "tcp"), {});
    }

    if (!can_resolve_host(kDnsName)) {
        line("dns_deny", "deny", "untested",
             std::string(" note=this host cannot resolve ") + kDnsName + " outside the wall, so the step proves nothing here");
    } else {
        run_step("dns_control", "allow", read_self, client("resolve", kDnsName), {});
        run_step("dns_deny", "deny", concat_flags(read_self, deny), client("resolve", kDnsName), {});
    }

    const CheckResult cr = wall_check();
    if (failed > 0) {
        write_out(std::string("PROBE FAILED backend=") + backend_name() + " abi=" + cr.abi +
                  " failed=" + std::to_string(failed) + "\n");
        return 1;
    }
    write_out(std::string("PROBE OK backend=") + backend_name() + " abi=" + cr.abi + "\n");
    return 0;
}

}  // namespace sandbox
