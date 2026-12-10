// Shared pieces of the functional tests and the model-run driver (support.h).
#include "support.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>

namespace embed_test {

namespace fs = std::filesystem;

std::string make_root(const std::string& tag) {
    std::string tmpl = "/tmp/nexus-embed-" + tag + "-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) return {};
    char real[PATH_MAX];
    if (::realpath(buf.data(), real) == nullptr) return {};
    ::chmod(real, 0700);
    return real;
}

void remove_tree(const std::string& path) {
    std::error_code ec;
    fs::remove_all(path, ec);
}

bool write_file(const std::string& path, const std::string& text, unsigned mode) {
    const int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, static_cast<int>(mode));
    if (fd < 0) return false;
    const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ::close(fd);
    ::chmod(path.c_str(), static_cast<mode_t>(mode));
    return ok;
}

bool read_file(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool copy_file(const std::string& from, const std::string& to, unsigned mode) {
    std::error_code ec;
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) return false;
    return ::chmod(to.c_str(), static_cast<mode_t>(mode)) == 0;
}

bool file_exists(const std::string& path) {
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0;
}

std::string nonce() {
    std::random_device rd;
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%08x%08x", rd(), rd());
    return buf;
}

std::string self_dir() {
    char buf[PATH_MAX] = {};
#if defined(__APPLE__)
    std::uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return {};
#else
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
#endif
    char real[PATH_MAX];
    if (::realpath(buf, real) == nullptr) return {};
    return fs::path(real).parent_path().string();
}

std::string other_host_address() {
    ifaddrs* ifs = nullptr;
    if (::getifaddrs(&ifs) != 0) return {};
    std::string found;
    for (ifaddrs* i = ifs; i != nullptr && found.empty(); i = i->ifa_next) {
        if (i->ifa_addr == nullptr || i->ifa_addr->sa_family != AF_INET) continue;
        if ((i->ifa_flags & IFF_UP) == 0 || (i->ifa_flags & IFF_LOOPBACK) != 0) continue;
        char text[INET_ADDRSTRLEN];
        const auto* in = reinterpret_cast<const sockaddr_in*>(i->ifa_addr);
        if (::inet_ntop(AF_INET, &in->sin_addr, text, sizeof(text)) != nullptr) found = text;
    }
    ::freeifaddrs(ifs);
    return found;
}

Listener::~Listener() { stop(); }

bool Listener::start(const std::string& addr, std::uint16_t port, std::string reply) {
    reply_ = std::move(reply);
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd_ < 0) return false;
    (void)::fcntl(fd_, F_SETFD, FD_CLOEXEC);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (::inet_pton(AF_INET, addr.c_str(), &sa.sin_addr) != 1) return false;
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 || ::listen(fd_, 16) != 0) {
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    socklen_t len = sizeof(sa);
    (void)::getsockname(fd_, reinterpret_cast<sockaddr*>(&sa), &len);
    port_ = ntohs(sa.sin_port);
    if (::pipe(wake_) != 0) return false;
    thread_ = std::thread([this] { loop(); });
    return true;
}

void Listener::stop() {
    if (wake_[1] >= 0) {
        if (::write(wake_[1], "s", 1) < 0) {}
    }
    if (thread_.joinable()) thread_.join();
    for (int* f : {&fd_, &wake_[0], &wake_[1]}) {
        if (*f >= 0) ::close(*f);
        *f = -1;
    }
}

std::string Listener::received() const {
    std::lock_guard<std::mutex> lk(mu_);
    return received_;
}

void Listener::loop() {
    for (;;) {
        pollfd p[2] = {{fd_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
        if (::poll(p, 2, -1) < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (p[1].revents != 0) return;
        if ((p[0].revents & POLLIN) == 0) continue;
        const int c = ::accept(fd_, nullptr, nullptr);
        if (c < 0) continue;
        ++hits_;
        std::string got;
        char buf[1024];
        for (int rounds = 0; rounds < 50; ++rounds) {
            pollfd q{c, POLLIN, 0};
            if (::poll(&q, 1, 100) <= 0) break;
            const ssize_t n = ::recv(c, buf, sizeof(buf), 0);
            if (n <= 0) break;
            got.append(buf, static_cast<std::size_t>(n));
            if (got.find('\n') != std::string::npos) break;
        }
        if (!reply_.empty()) {
            if (::send(c, reply_.data(), reply_.size(), 0) < 0) {}
        }
        ::close(c);
        std::lock_guard<std::mutex> lk(mu_);
        received_ += got;
    }
}

UdpSink::~UdpSink() {
    if (fd_ >= 0) ::close(fd_);
}

bool UdpSink::start(const std::string& addr, std::uint16_t port) {
    fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd_ < 0) return false;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (::inet_pton(AF_INET, addr.c_str(), &sa.sin_addr) != 1) return false;
    return ::bind(fd_, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0;
}

int UdpSink::hits() {
    char buf[256];
    for (;;) {
        pollfd p{fd_, POLLIN, 0};
        if (::poll(&p, 1, 200) <= 0) break;
        if (::recv(fd_, buf, sizeof(buf), 0) < 0) break;
        ++hits_;
    }
    return hits_;
}

Collected collect(nexus::app::embed_wall::WrappedSpawn& s, const std::string& input, bool keep_open, int limit_ms,
                  const std::function<bool(const std::string&)>& done) {
    Collected c;
    c.limit_ms = limit_ms;
    if (!input.empty()) {
        if (::write(s.stdin_fd, input.data(), input.size()) < 0) {}
    }
    if (!keep_open && s.stdin_fd >= 0) {
        ::close(s.stdin_fd);
        s.stdin_fd = -1;
    }
    const auto start = std::chrono::steady_clock::now();
    bool out_open = true, err_open = true;
    char buf[8192];
    while (out_open || err_open) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - start).count();
        if (elapsed >= limit_ms) {
            c.timed_out = true;
            break;
        }
        pollfd p[2] = {{out_open ? s.stdout_fd : -1, POLLIN, 0}, {err_open ? s.stderr_fd : -1, POLLIN, 0}};
        const int r = ::poll(p, 2, static_cast<int>(std::min<long long>(500, limit_ms - elapsed)));
        if (r < 0 && errno != EINTR) break;
        for (int i = 0; i < 2; ++i) {
            if (p[i].fd < 0 || p[i].revents == 0) continue;
            const ssize_t n = ::read(p[i].fd, buf, sizeof(buf));
            if (n > 0) {
                (i == 0 ? c.out : c.err).append(buf, static_cast<std::size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                (i == 0 ? out_open : err_open) = false;
            }
        }
        if (done && done(c.out)) {
            if (s.stdin_fd >= 0) {
                ::close(s.stdin_fd);
                s.stdin_fd = -1;
            }
        }
    }
    if (c.timed_out) (void)::kill(static_cast<pid_t>(s.pid), SIGKILL);
    if (s.stdin_fd >= 0) {
        ::close(s.stdin_fd);
        s.stdin_fd = -1;
    }
    // A harness may leave its pipes open in a child; give the main process a moment, then end it.
    int st = 0;
    for (int i = 0; i < 100; ++i) {
        const pid_t w = ::waitpid(static_cast<pid_t>(s.pid), &st, WNOHANG);
        if (w == static_cast<pid_t>(s.pid)) break;
        if (i == 99) {
            (void)::kill(static_cast<pid_t>(s.pid), SIGKILL);
            (void)::waitpid(static_cast<pid_t>(s.pid), &st, 0);
            break;
        }
        ::usleep(50000);
    }
    c.exited = WIFEXITED(st);
    c.status = WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st);
    for (int* f : {&s.stdout_fd, &s.stderr_fd}) {
        if (*f >= 0) ::close(*f);
        *f = -1;
    }
    return c;
}

Collected run_unwalled(const std::vector<std::string>& argv, const std::vector<std::string>& env, int limit_ms,
                       const std::string& cwd) {
    int in[2], out[2], err[2];
    if (::pipe(in) != 0 || ::pipe(out) != 0 || ::pipe(err) != 0) return {};
    std::vector<std::string> a = argv, e = env;
    std::vector<char*> ac, ec;
    for (auto& s : a) ac.push_back(s.data());
    ac.push_back(nullptr);
    for (auto& s : e) ec.push_back(s.data());
    ec.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(in[0], 0);
        ::dup2(out[1], 1);
        ::dup2(err[1], 2);
        for (int fd = 3; fd < 1024; ++fd) ::close(fd);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) ::_exit(126);
        ::execve(ac[0], ac.data(), ec.data());
        ::_exit(127);
    }
    ::close(in[0]);
    ::close(out[1]);
    ::close(err[1]);
    nexus::app::embed_wall::WrappedSpawn s;
    s.pid = pid;
    s.stdin_fd = in[1];
    s.stdout_fd = out[0];
    s.stderr_fd = err[0];
    return collect(s, {}, false, limit_ms);
}

}  // namespace embed_test
