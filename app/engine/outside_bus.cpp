#include "app/engine/outside_bus.h"

#include "app/broker/bus_mcp.h"
#include "app/broker/timer_tools.h"
#include "app/bus/addressing.h"
#include "app/bus/nova_bus.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

constexpr std::uint64_t kRosterFreshMs = 30000;
constexpr std::uint64_t kRosterRetryMs = 5000;
constexpr std::uint64_t kHookBackoffInitMs = 1000;
constexpr std::uint64_t kHookBackoffMaxMs = 30000;
constexpr std::uint64_t kClientFrameMaxBytes = 1024u * 1024u;
constexpr std::uint64_t kClientStaleMs = 9000;

bool valid_loopback_endpoint(std::string_view ep) {
    constexpr std::string_view kLoop = "127.0.0.1:";
    if (ep.size() <= kLoop.size() || ep.substr(0, kLoop.size()) != kLoop) return false;
    const std::string_view port_sv = ep.substr(kLoop.size());
    std::uint32_t port = 0;
    const auto parsed = std::from_chars(port_sv.data(), port_sv.data() + port_sv.size(), port);
    return parsed.ec == std::errc{} && parsed.ptr == port_sv.data() + port_sv.size() && port >= 1 && port <= 65535;
}

std::string single_quoted(std::string_view s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out.push_back(c);
        }
    }
    out.push_back('\'');
    return out;
}

std::string unescape_tsv_field(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            const char next = in[++i];
            switch (next) {
                case 't': out.push_back('\t'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case '\\': out.push_back('\\'); break;
                default:
                    out.push_back('\\');
                    out.push_back(next);
                    break;
            }
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

struct ParsedBusFrame {
    std::string id;
    std::string from;
    std::string reply_to;
    std::string subject;
    std::string body;
};

bool parse_bus_tsv_line(std::string_view line, ParsedBusFrame& out) {
    if (!line.empty() && line.back() == '\n') line.remove_suffix(1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    std::string_view fields[5];
    std::size_t idx = 0;
    std::size_t start = 0;
    while (idx < 4) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string_view::npos) return false;
        fields[idx++] = line.substr(start, tab - start);
        start = tab + 1;
    }
    if (line.find('\t', start) != std::string_view::npos) return false;
    fields[4] = line.substr(start);
    out.id = unescape_tsv_field(fields[0]);
    out.from = unescape_tsv_field(fields[1]);
    const std::string rep = unescape_tsv_field(fields[2]);
    out.reply_to = (rep == "-") ? std::string{} : rep;
    out.subject = unescape_tsv_field(fields[3]);
    out.body = unescape_tsv_field(fields[4]);
    return !out.id.empty();
}

bool one_line_subject_ok(std::string_view s) {
    return !s.empty() && s.size() <= 512 && s.find_first_of("\r\n") == std::string_view::npos;
}

bool blank_utf8(std::string_view s) {
    for (unsigned char c : s) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return false;
    }
    return true;
}

bool valid_utf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t len = 0;
        std::uint32_t cp = 0, min_cp = 0;
        if (c < 0x80) {
            ++i;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            len = 2; cp = c & 0x1Fu; min_cp = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3; cp = c & 0x0Fu; min_cp = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4; cp = c & 0x07u; min_cp = 0x10000;
        } else {
            return false;
        }
        if (i + len > s.size()) return false;
        for (std::size_t j = 1; j < len; ++j) {
            const unsigned char cc = static_cast<unsigned char>(s[i + j]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if (cp < min_cp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += len;
    }
    return true;
}

bool has_spoof_keys(const broker::JsonValue& args) {
    if (!args.is_object()) return false;
    for (const auto& [k, _] : args.object_val) {
        if (k == "as" || k == "from" || k == "caller" || k == "ai" || k == "session" || k == "session_id") {
            return true;
        }
    }
    return false;
}

bool only_allowed_send_keys(const broker::JsonValue& args) {
    if (!args.is_object()) return false;
    for (const auto& [k, _] : args.object_val) {
        if (k != "to" && k != "subject" && k != "body" && k != "reply_to") return false;
    }
    return true;
}

std::string format_not_sent_one_line(const bus::OutboundMail& mail, std::string cause) {
    if (cause.empty()) cause = "nova-bus refused it";
    if (cause.back() != '.') cause += '.';
    return "Not sent to " + mail.endpoint + ": " + cause + " Send it again once that is put right.";
}

void wipe_string(std::string& s) {
    if (!s.empty()) {
        volatile char* p = s.data();
        for (std::size_t i = 0; i < s.size(); ++i) p[i] = '\0';
        s.clear();
    }
}

#if !defined(_WIN32)
struct LoginEnv {
    std::string home;
    std::string user;
    std::string shell;
};

LoginEnv read_login_env(std::string_view fallback_home) {
    LoginEnv out;
    struct passwd pw_buf{};
    struct passwd* pw = nullptr;
    char buf[4096];
    if (::getpwuid_r(::getuid(), &pw_buf, buf, sizeof(buf), &pw) == 0 && pw != nullptr) {
        if (pw->pw_dir && pw->pw_dir[0] == '/') out.home = pw->pw_dir;
        if (pw->pw_name && pw->pw_name[0] != '\0') out.user = pw->pw_name;
        if (pw->pw_shell && pw->pw_shell[0] == '/') out.shell = pw->pw_shell;
    }
    if (out.home.empty() && !fallback_home.empty()) out.home = std::string(fallback_home);
    if (out.shell.empty()) out.shell = "/bin/sh";
    return out;
}

void close_fd_quiet(int& fd) {
    if (fd >= 0) {
        (void)::close(fd);
        fd = -1;
    }
}

bool set_nonblocking_cloexec(int fd) {
    const int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl < 0 || ::fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return false;
    const int fdfl = ::fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0) (void)::fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
    return true;
}

bus::NovaBusSendEnd run_nova_bus_send_process(const std::string& bin,
                                              const std::vector<std::string>& args,
                                              const std::string& stdin_text,
                                              const std::string& fallback_home,
                                              const std::string& redis_addr,
                                              std::string bus_password,
                                              std::uint64_t deadline_s,
                                              const std::atomic<bool>& cancel_req) {
    bus::NovaBusSendEnd res;
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        wipe_string(bus_password);
        close_fd_quiet(in_pipe[0]); close_fd_quiet(in_pipe[1]);
        close_fd_quiet(out_pipe[0]); close_fd_quiet(out_pipe[1]);
        close_fd_quiet(err_pipe[0]); close_fd_quiet(err_pipe[1]);
        return res;
    }

    const LoginEnv login = read_login_env(fallback_home);
    std::vector<std::string> env_store;
    if (!login.home.empty()) env_store.push_back("HOME=" + login.home);
    if (!login.user.empty()) {
        env_store.push_back("USER=" + login.user);
        env_store.push_back("LOGNAME=" + login.user);
    }
    env_store.push_back("SHELL=" + login.shell);
    env_store.push_back("PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin");
    env_store.push_back("NOVA_BUS_REDIS=" + (redis_addr.empty() ? std::string("127.0.0.1:6379") : redis_addr));
    env_store.push_back("NOVA_BUS_USER=bus");
    std::size_t secret_idx = env_store.size();
    if (!bus_password.empty()) {
        env_store.push_back("NOVA_BUS_PASSWORD=" + bus_password);
    }
    wipe_string(bus_password);

    std::vector<std::string> argv_store;
    argv_store.reserve(args.size() + 1);
    argv_store.push_back(bin);
    for (const auto& a : args) argv_store.push_back(a);

    std::vector<char*> argv_ptrs;
    for (auto& s : argv_store) argv_ptrs.push_back(s.data());
    argv_ptrs.push_back(nullptr);

    std::vector<char*> env_ptrs;
    for (auto& s : env_store) env_ptrs.push_back(s.data());
    env_ptrs.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        if (secret_idx < env_store.size()) wipe_string(env_store[secret_idx]);
        close_fd_quiet(in_pipe[0]); close_fd_quiet(in_pipe[1]);
        close_fd_quiet(out_pipe[0]); close_fd_quiet(out_pipe[1]);
        close_fd_quiet(err_pipe[0]); close_fd_quiet(err_pipe[1]);
        return res;
    }
    if (pid == 0) {
        (void)::setpgid(0, 0);
        ::signal(SIGPIPE, SIG_DFL);
        (void)::dup2(in_pipe[0], STDIN_FILENO);
        (void)::dup2(out_pipe[1], STDOUT_FILENO);
        (void)::dup2(err_pipe[1], STDERR_FILENO);
        const long max_fd = ::sysconf(_SC_OPEN_MAX);
        const int hi = (max_fd > 0 && max_fd < 4096) ? static_cast<int>(max_fd) : 1024;
        for (int fd = 3; fd < hi; ++fd) (void)::close(fd);
        ::execve(bin.c_str(), argv_ptrs.data(), env_ptrs.data());
        ::_exit(errno == ENOENT ? 127 : 126);
    }

    (void)::setpgid(pid, pid);
    if (secret_idx < env_store.size()) wipe_string(env_store[secret_idx]);
    close_fd_quiet(in_pipe[0]);
    close_fd_quiet(out_pipe[1]);
    close_fd_quiet(err_pipe[1]);
    (void)set_nonblocking_cloexec(in_pipe[1]);
    (void)set_nonblocking_cloexec(out_pipe[0]);
    (void)set_nonblocking_cloexec(err_pipe[0]);

    res.launched = true;
    std::size_t in_off = 0;
    if (stdin_text.empty()) close_fd_quiet(in_pipe[1]);

    const auto start_tp = std::chrono::steady_clock::now();
    const auto limit = std::chrono::seconds(deadline_s > 0 ? deadline_s : bus::kNovaBusSendDeadlineS);
    bool exited = false;
    int status = 0;

    while (!exited || out_pipe[0] >= 0 || err_pipe[0] >= 0) {
        const auto elapsed = std::chrono::steady_clock::now() - start_tp;
        if (!exited && (elapsed >= limit || cancel_req.load(std::memory_order_relaxed))) {
            res.timed_out = (elapsed >= limit);
            (void)::kill(-pid, SIGKILL);
            (void)::kill(pid, SIGKILL);
            close_fd_quiet(in_pipe[1]);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            exited = true;
            if (!res.timed_out) {
                res.signaled = true;
                res.exit_code = SIGKILL;
            }
            break;
        }

        std::vector<pollfd> pfds;
        if (in_pipe[1] >= 0) pfds.push_back(pollfd{in_pipe[1], POLLOUT, 0});
        if (out_pipe[0] >= 0) pfds.push_back(pollfd{out_pipe[0], POLLIN, 0});
        if (err_pipe[0] >= 0) pfds.push_back(pollfd{err_pipe[0], POLLIN, 0});
        (void)::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 15);

        if (in_pipe[1] >= 0) {
            const ssize_t w = ::write(in_pipe[1], stdin_text.data() + in_off, stdin_text.size() - in_off);
            if (w > 0) {
                in_off += static_cast<std::size_t>(w);
                if (in_off >= stdin_text.size()) close_fd_quiet(in_pipe[1]);
            } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close_fd_quiet(in_pipe[1]);
            }
        }
        auto drain_fd = [](int& fd, std::string& dst) {
            if (fd < 0) return;
            char buf[4096];
            for (;;) {
                const ssize_t n = ::read(fd, buf, sizeof(buf));
                if (n > 0) {
                    if (dst.size() < 65536) dst.append(buf, static_cast<std::size_t>(n));
                } else if (n == 0) {
                    close_fd_quiet(fd);
                    break;
                } else {
                    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) close_fd_quiet(fd);
                    break;
                }
            }
        };
        drain_fd(out_pipe[0], res.out);
        drain_fd(err_pipe[0], res.err);

        if (!exited) {
            const pid_t w = ::waitpid(pid, &status, WNOHANG);
            if (w == pid) exited = true;
        }
    }

    close_fd_quiet(in_pipe[1]);
    close_fd_quiet(out_pipe[0]);
    close_fd_quiet(err_pipe[0]);

    if (!res.timed_out && exited) {
        if (WIFEXITED(status)) {
            res.exit_code = WEXITSTATUS(status);
            if (res.exit_code == 127 || res.exit_code == 126) res.launched = false;
        } else if (WIFSIGNALED(status)) {
            res.signaled = true;
            res.exit_code = WTERMSIG(status);
        }
    }
    return res;
}
#endif

}  // namespace

int run_bus_deliver_cli(const std::string& socket_path) {
#if defined(_WIN32)
    (void)socket_path;
    return 1;
#else
    ::signal(SIGPIPE, SIG_IGN);
    sockaddr_un addr{};
    if (socket_path.empty() || socket_path.size() >= sizeof(addr.sun_path)) return 1;
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socket_path.data(), socket_path.size());

    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 1;
#if defined(SO_NOSIGPIPE)
    {
        const int one = 1;
        (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
#endif
    {
        const int wide = 256 * 1024;
        (void)::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &wide, sizeof(wide));
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &wide, sizeof(wide));
    }
    timeval tv{};
    tv.tv_sec = 8;
    tv.tv_usec = 0;
    bool ok = ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 &&
              ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0 &&
              ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0;

    std::vector<char> buf(65536);
    while (ok) {
        const ssize_t n = ::read(STDIN_FILENO, buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) break;
        if (n < 0) {
            ok = false;
            break;
        }
        std::size_t sent = 0;
        while (sent < static_cast<std::size_t>(n)) {
            int flags = 0;
#if defined(MSG_NOSIGNAL)
            flags |= MSG_NOSIGNAL;
#endif
            const ssize_t w = ::send(fd, buf.data() + sent, static_cast<std::size_t>(n) - sent, flags);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) {
                ok = false;
                break;
            }
            sent += static_cast<std::size_t>(w);
        }
    }

    char receipt = 0;
    if (ok && ::shutdown(fd, SHUT_WR) == 0) {
        ssize_t n = 0;
        do {
            n = ::recv(fd, &receipt, 1, 0);
        } while (n < 0 && errno == EINTR);
        ok = (n == 1 && receipt == 'K');
    } else {
        ok = false;
    }
    (void)::close(fd);
    return ok ? 0 : 1;
#endif
}

bool parse_outside_bus_roster_json(std::string_view json_text,
                                   const std::vector<std::string>& local_ais,
                                   const std::map<std::string, std::string>& local_harnesses_lower,
                                   std::string_view default_redis,
                                   OutsideRosterSnapshot& out,
                                   std::string& why) {
    out = OutsideRosterSnapshot{};
    broker::JsonValue doc;
    std::string parse_why, status;
    if (!broker::parse_json(json_text, doc, parse_why, false, 8u * 1024u * 1024u) || !doc.is_object()) {
        why = "nova-config friend list JSON could not be parsed";
        return false;
    }
    const broker::JsonValue* result = doc.find("result");
    const broker::JsonValue* items = doc.find("items");
    if (result == nullptr || !result->is_object() || !result->get_string("status", status) || status != "ok" ||
        items == nullptr || !items->is_array()) {
        why = "nova-config could not read the AI registry";
        return false;
    }

    std::map<std::string, std::string> local_by_lower;
    for (const auto& ai : local_ais) {
        local_by_lower[bus::ascii_lower(ai)] = ai;
    }

    std::set<std::string> seen_enabled;
    for (const broker::JsonValue& item : items->array_val) {
        if (!item.is_object()) continue;
        std::string kind;
        if (!item.get_string("kind", kind) || kind != "friend") continue;
        const broker::JsonValue* fields = item.find("fields");
        if (fields == nullptr || !fields->is_object()) continue;
        bool enabled = false;
        if (!fields->get_bool("enabled", enabled) || !enabled) continue;
        std::string name, harness;
        if (!fields->get_string("name", name) || !bus::bus_peer_name(name)) continue;
        if (!fields->get_string("harness", harness) || harness.empty()) continue;

        const std::string low = bus::ascii_lower(name);
        if (!seen_enabled.insert(low).second) {
            why = "duplicate enabled friend row in nova-config for " + low;
            return false;
        }

        const auto lit = local_by_lower.find(low);
        if (lit == local_by_lower.end()) {
            out.outside_peers.insert(low);
            continue;
        }

        // Local AI inbox ownership (v1 src/server/bus_grants.cpp:178-184):
        // - harness must match local configured harness (when known)
        // - bus_owner == "nexus-server" -> bus_listener (or default_redis)
        // - bus_owner.empty() && !no_sandbox -> default_redis
        // - no_sandbox without bus_owner == "nexus-server" -> NOT hooked (never steal an external hook!)
        const auto hit = local_harnesses_lower.find(low);
        if (hit != local_harnesses_lower.end() && !hit->second.empty() &&
            bus::ascii_lower(harness) != hit->second) {
            continue;
        }
        std::string bus_owner, bus_listener;
        bool no_sandbox = false;
        if (const broker::JsonValue* startup = fields->find("startup"); startup != nullptr && startup->is_object()) {
            (void)startup->get_string("bus_owner", bus_owner);
            (void)startup->get_string("bus_listener", bus_listener);
            (void)startup->get_bool("no_sandbox", no_sandbox);
        }
        if (bus_owner == "nexus-server") {
            const std::string ep = valid_loopback_endpoint(bus_listener)
                                       ? bus_listener
                                       : (valid_loopback_endpoint(default_redis) ? std::string(default_redis) : std::string{});
            if (!ep.empty()) out.ai_inboxes[lit->second] = ep;
        } else if (bus_owner.empty() && !no_sandbox && valid_loopback_endpoint(default_redis)) {
            out.ai_inboxes[lit->second] = std::string(default_redis);
        }
    }
    out.loaded = true;
    return true;
}

struct OutsideBusRuntime::Impl {
    struct ClientConn {
        int fd = -1;
        std::string buf;
        std::uint64_t accepted_ms = 0;
    };

    struct HookSlot {
        std::string ai;
        std::string redis_addr;
        std::string sock_dir;
        std::string sock_path;
        int listen_fd = -1;
        int out_fd = -1;
#if !defined(_WIN32)
        pid_t pid = -1;
#else
        int pid = -1;
#endif
        std::string out_buf;
        std::vector<ClientConn> clients;
        std::uint64_t next_start_ms = 0;
        std::uint64_t backoff_ms = kHookBackoffInitMs;
        std::uint64_t refusals = 0;
        BusClaimGate claim_gate;
    };

    bus::BusEngine& bus;
    bus::OutsideBridge& bridge;
    std::shared_ptr<AsyncJobCoordinator> async_jobs;
    Config cfg;

    mutable std::mutex mu;
    OutsideRosterSnapshot roster;
    bool roster_refreshing = false;
    bool roster_ever_refreshed = false;
    bool demand_refresh_used = false;
    std::uint64_t roster_read_ms = 0;
    std::uint64_t roster_fail_ms = 0;

    std::map<std::string, HookSlot> hooks;  // key: local AI name

    Impl(bus::BusEngine& b, bus::OutsideBridge& br, std::shared_ptr<AsyncJobCoordinator> jobs, Config c)
        : bus(b), bridge(br), async_jobs(std::move(jobs)), cfg(std::move(c)) {}

    std::uint64_t now_ms() const { return cfg.now_ms ? cfg.now_ms() : 0ULL; }
    std::uint64_t steady_ms() const {
        if (cfg.steady_ms) return cfg.steady_ms();
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    }

    void log_line(const std::string& line) const {
        if (cfg.log) cfg.log(line);
        else std::fprintf(stderr, "%s\n", line.c_str());
    }

    std::string cache_file_path() const {
        if (cfg.state_dir.empty()) return {};
        return cfg.state_dir + "/broker/bus-roster.json";
    }

    std::string discover_default_redis() const {
        if (cfg.test_helpers.has_value() && !cfg.test_helpers->redis_addr.empty() &&
            valid_loopback_endpoint(cfg.test_helpers->redis_addr)) {
            return cfg.test_helpers->redis_addr;
        }
        if (!cfg.state_dir.empty()) {
            std::string text, why;
            broker::JsonValue doc;
            if (core::platform::read_file(cfg.state_dir + "/services.json", 1u << 20, text).ok() &&
                broker::parse_json(text, doc, why) && doc.is_object()) {
                if (const broker::JsonValue* sp = doc.find("nova-sprint"); sp && sp->is_object()) {
                    if (const broker::JsonValue* env = sp->find("env"); env && env->is_object()) {
                        std::string r;
                        if (env->get_string("NOVA_BUS_REDIS", r) && valid_loopback_endpoint(r)) return r;
                    }
                }
            }
        }
        std::string env_r;
        if (core::platform::environment_value("NOVA_BUS_REDIS", env_r) && valid_loopback_endpoint(env_r)) {
            return env_r;
        }
        return "127.0.0.1:6379";
    }

    std::string nova_bus_binary() const {
        if (cfg.test_helpers.has_value() && !cfg.test_helpers->nova_bus_bin.empty()) {
            return cfg.test_helpers->nova_bus_bin;
        }
        if (!cfg.nova_bin_dir.empty()) return cfg.nova_bin_dir + "/nova-bus";
        if (!cfg.login_home.empty()) return cfg.login_home + "/.local/bin/nova-bus";
        return "nova-bus";
    }

    std::string bus_deliver_binary() const {
        if (cfg.test_helpers.has_value() && !cfg.test_helpers->bus_deliver_bin.empty()) {
            return cfg.test_helpers->bus_deliver_bin;
        }
        std::string self;
        if (core::platform::self_path(self).ok() && !self.empty()) return self;
        return {};
    }

    void load_cached_roster() {
        const std::string path = cache_file_path();
        std::string text, why;
        broker::JsonValue doc;
        if (path.empty() || !core::platform::read_file(path, 1u << 20, text).ok() ||
            !broker::parse_json(text, doc, why) || !doc.is_object()) {
            return;
        }
        OutsideRosterSnapshot snap;
        if (const broker::JsonValue* peers = doc.find("outside_peers"); peers && peers->is_array()) {
            for (const auto& v : peers->array_val) {
                if (v.is_string() && bus::bus_peer_name(v.string_val)) {
                    snap.outside_peers.insert(bus::ascii_lower(v.string_val));
                }
            }
        }
        if (const broker::JsonValue* inboxes = doc.find("ai_inboxes"); inboxes && inboxes->is_object()) {
            for (const auto& [ai, v] : inboxes->object_val) {
                if (v.is_string() && valid_loopback_endpoint(v.string_val)) {
                    snap.ai_inboxes[ai] = v.string_val;
                }
            }
        }
        snap.loaded = true;
        apply_roster_snapshot(std::move(snap), /*write_cache=*/false);
    }

    void save_cached_roster(const OutsideRosterSnapshot& snap) const {
        const std::string path = cache_file_path();
        if (path.empty()) return;
        std::error_code ec;
        const std::filesystem::path p(path);
        std::filesystem::create_directories(p.parent_path(), ec);
        broker::JsonValue doc = broker::JsonValue::make_object();
        broker::JsonValue peers = broker::JsonValue::make_array();
        for (const auto& peer : snap.outside_peers) peers.array_val.push_back(broker::JsonValue::make_string(peer));
        broker::JsonValue inboxes = broker::JsonValue::make_object();
        for (const auto& [ai, ep] : snap.ai_inboxes) inboxes.set(ai, broker::JsonValue::make_string(ep));
        doc.set("outside_peers", std::move(peers));
        doc.set("ai_inboxes", std::move(inboxes));
        const std::string tmp = path + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) return;
            const std::string dumped = broker::dump_json(doc) + "\n";
            out.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
            if (!out.good()) return;
        }
#if !defined(_WIN32)
        (void)::chmod(tmp.c_str(), 0600);
#endif
        std::filesystem::rename(tmp, p, ec);
    }

    void apply_test_helper_overrides(OutsideRosterSnapshot& snap) const {
        if (!cfg.test_helpers.has_value()) return;
        const std::vector<std::string> locals = cfg.local_ais ? cfg.local_ais() : std::vector<std::string>{};
        std::set<std::string> local_low;
        for (const auto& a : locals) local_low.insert(bus::ascii_lower(a));
        for (const auto& peer : cfg.test_helpers->outside_peers) {
            const std::string low = bus::ascii_lower(peer);
            if (bus::bus_peer_name(low) && local_low.count(low) == 0) snap.outside_peers.insert(low);
        }
        for (const auto& [ai, ep] : cfg.test_helpers->ai_inboxes) {
            if (valid_loopback_endpoint(ep)) snap.ai_inboxes[ai] = ep;
        }
        // If test helpers supplied nova_bus_bin and neither explicit ai_inboxes nor a registry reader, hook all local AIs
        // on the mock Redis endpoint by default so simple mock tests work out of the box.
        if (snap.ai_inboxes.empty() && cfg.test_helpers->ai_inboxes.empty() && !roster_ever_refreshed) {
            std::string why;
            const bool has_reg = cfg.prepare_registry_read && static_cast<bool>(cfg.prepare_registry_read(why));
            if (!has_reg) {
                const std::string def_redis = discover_default_redis();
                for (const auto& ai : locals) snap.ai_inboxes[ai] = def_redis;
            }
        }
        if (!snap.outside_peers.empty() || !snap.ai_inboxes.empty()) snap.loaded = true;
    }

    void apply_roster_snapshot(OutsideRosterSnapshot snap, bool write_cache) {
        apply_test_helper_overrides(snap);
        std::vector<std::string> peers_vec(snap.outside_peers.begin(), snap.outside_peers.end());
        const std::vector<std::string> locals = cfg.local_ais ? cfg.local_ais() : std::vector<std::string>{};
        {
            std::lock_guard<std::mutex> lock(mu);
            roster = snap;
        }
        for (const auto& ai : locals) {
            for (const auto& peer : peers_vec) {
                (void)bus.add_outside_endpoint(ai, peer);
            }
        }
        if (write_cache) save_cached_roster(snap);
    }

    void maybe_schedule_roster_refresh(bool force = false) {
        if (!cfg.prepare_registry_read || !async_jobs) return;
        const std::uint64_t t = steady_ms();
        {
            std::lock_guard<std::mutex> lock(mu);
            if (roster_refreshing) return;
            if (!force) {
                if (roster_ever_refreshed && t < roster_read_ms + kRosterFreshMs) return;
                if (roster_fail_ms != 0 && t < roster_fail_ms + kRosterRetryMs) return;
            }
            roster_refreshing = true;
        }
        std::string prep_why;
        auto reader = cfg.prepare_registry_read(prep_why);
        if (!reader) {
            std::lock_guard<std::mutex> lock(mu);
            roster_refreshing = false;
            roster_fail_ms = t;
            return;
        }

        const std::vector<std::string> locals = cfg.local_ais ? cfg.local_ais() : std::vector<std::string>{};
        const std::map<std::string, std::string> harnesses =
            cfg.local_harnesses_lower ? cfg.local_harnesses_lower() : std::map<std::string, std::string>{};
        const std::string def_redis = discover_default_redis();

        struct SharedOut {
            bool ok = false;
            OutsideRosterSnapshot snap;
            std::string why;
        };
        auto out = std::make_shared<SharedOut>();

        AsyncJobSpec spec;
        spec.ai_name = "server";
        spec.session_id = "0";
        spec.tool_name = "outside_bus_roster";
        spec.passes_drain = true;
        spec.started_at_ms = t;
        spec.deadline_ms = t + 7000;
        spec.work = [reader = std::move(reader), locals, harnesses, def_redis, out](const std::atomic<bool>& cancel) -> std::string {
            if (cancel.load(std::memory_order_relaxed)) return "cancelled";
            std::string json_text;
            if (!reader(json_text, out->why)) return "fail";
            out->ok = parse_outside_bus_roster_json(json_text, locals, harnesses, def_redis, out->snap, out->why);
            return out->ok ? "ok" : "fail";
        };
        spec.on_reply = [this, out](std::string kind) {
            const std::uint64_t done_t = steady_ms();
            if (kind == "ok" && out->ok) {
                {
                    std::lock_guard<std::mutex> lock(mu);
                    roster_refreshing = false;
                    roster_ever_refreshed = true;
                    demand_refresh_used = false;
                    roster_read_ms = done_t;
                    roster_fail_ms = 0;
                }
                apply_roster_snapshot(std::move(out->snap), /*write_cache=*/true);
            } else {
                std::lock_guard<std::mutex> lock(mu);
                roster_refreshing = false;
                roster_fail_ms = done_t;
            }
        };
        spec.make_timeout_reply = [] { return "timeout"; };
        spec.make_cancel_reply = [] { return "cancelled"; };
        if (!async_jobs->submit(std::move(spec)).ok()) {
            std::lock_guard<std::mutex> lock(mu);
            roster_refreshing = false;
            roster_fail_ms = t;
        }
    }

#if !defined(_WIN32)
    void close_hook_fds_only(HookSlot& h) {
        for (auto& c : h.clients) close_fd_quiet(c.fd);
        h.clients.clear();
        close_fd_quiet(h.listen_fd);
        close_fd_quiet(h.out_fd);
        if (!h.sock_path.empty()) {
            (void)::unlink(h.sock_path.c_str());
            h.sock_path.clear();
        }
        if (!h.sock_dir.empty()) {
            (void)::rmdir(h.sock_dir.c_str());
            h.sock_dir.clear();
        }
    }

    bool start_hook(HookSlot& h, std::uint64_t t_ms) {
        const std::string nova_bus = nova_bus_binary();
        const std::string deliver_bin = bus_deliver_binary();
        if (nova_bus.empty() || deliver_bin.empty()) return false;

        char tmpl[] = "/tmp/nexus-bus-XXXXXX";
        if (::mkdtemp(tmpl) == nullptr) return false;
        (void)::chmod(tmpl, 0700);
        h.sock_dir = tmpl;
        h.sock_path = h.sock_dir + "/receive";

        sockaddr_un addr{};
        if (h.sock_path.size() >= sizeof(addr.sun_path)) {
            close_hook_fds_only(h);
            return false;
        }
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, h.sock_path.data(), h.sock_path.size());

        h.listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (h.listen_fd < 0 || !set_nonblocking_cloexec(h.listen_fd)) {
            close_hook_fds_only(h);
            return false;
        }
        if (::bind(h.listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::chmod(h.sock_path.c_str(), 0600) != 0 ||
            ::listen(h.listen_fd, 16) != 0) {
            close_hook_fds_only(h);
            return false;
        }

        int out_pipe[2] = {-1, -1};
        if (::pipe(out_pipe) != 0) {
            close_hook_fds_only(h);
            return false;
        }
        if (!set_nonblocking_cloexec(out_pipe[0])) {
            close_fd_quiet(out_pipe[0]);
            close_fd_quiet(out_pipe[1]);
            close_hook_fds_only(h);
            return false;
        }

        const std::string exec_cmd =
            "exec " + single_quoted(deliver_bin) + " bus-deliver " + single_quoted(h.sock_path);
        std::vector<std::string> argv_store = {nova_bus, "hook"};
        for (const auto& w : bus::outside_bus_as(h.ai)) argv_store.push_back(w);
        argv_store.push_back("--exec");
        argv_store.push_back(exec_cmd);

        const LoginEnv login = read_login_env(cfg.login_home);
        std::vector<std::string> env_store;
        if (!login.home.empty()) env_store.push_back("HOME=" + login.home);
        if (!login.user.empty()) {
            env_store.push_back("USER=" + login.user);
            env_store.push_back("LOGNAME=" + login.user);
        }
        env_store.push_back("SHELL=" + login.shell);
        env_store.push_back("PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin");
        env_store.push_back("NOVA_BUS_REDIS=" + h.redis_addr);
        env_store.push_back("NOVA_BUS_USER=bus");
        std::string pw = cfg.service_secret ? cfg.service_secret("NOVA_BUS_PASSWORD") : std::string{};
        std::size_t secret_idx = env_store.size();
        if (!pw.empty()) env_store.push_back("NOVA_BUS_PASSWORD=" + pw);
        wipe_string(pw);

        std::vector<char*> argv_ptrs;
        for (auto& s : argv_store) argv_ptrs.push_back(s.data());
        argv_ptrs.push_back(nullptr);

        std::vector<char*> env_ptrs;
        for (auto& s : env_store) env_ptrs.push_back(s.data());
        env_ptrs.push_back(nullptr);

        const pid_t pid = ::fork();
        if (pid < 0) {
            if (secret_idx < env_store.size()) wipe_string(env_store[secret_idx]);
            close_fd_quiet(out_pipe[0]);
            close_fd_quiet(out_pipe[1]);
            close_hook_fds_only(h);
            h.next_start_ms = t_ms + h.backoff_ms;
            h.backoff_ms = std::min(h.backoff_ms * 2, kHookBackoffMaxMs);
            return false;
        }
        if (pid == 0) {
            (void)::setpgid(0, 0);
            ::signal(SIGPIPE, SIG_DFL);
            const int devnull = ::open("/dev/null", O_RDONLY);
            if (devnull >= 0) {
                (void)::dup2(devnull, STDIN_FILENO);
                if (devnull > 2) (void)::close(devnull);
            }
            (void)::dup2(out_pipe[1], STDOUT_FILENO);
            (void)::dup2(out_pipe[1], STDERR_FILENO);
            const long max_fd = ::sysconf(_SC_OPEN_MAX);
            const int hi = (max_fd > 0 && max_fd < 4096) ? static_cast<int>(max_fd) : 1024;
            for (int fd = 3; fd < hi; ++fd) (void)::close(fd);
            ::execve(nova_bus.c_str(), argv_ptrs.data(), env_ptrs.data());
            ::_exit(errno == ENOENT ? 127 : 126);
        }

        (void)::setpgid(pid, pid);
        if (secret_idx < env_store.size()) wipe_string(env_store[secret_idx]);
        close_fd_quiet(out_pipe[1]);
        h.out_fd = out_pipe[0];
        h.pid = pid;
        h.out_buf.clear();
        return true;
    }

    bool verify_peer_in_hook_group(int cfd, pid_t hook_pid) const {
        if (hook_pid <= 0) return false;
        pid_t peer_pid = -1;
#if defined(__linux__)
        struct ucred cr{};
        socklen_t len = sizeof(cr);
        if (::getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cr, &len) == 0) peer_pid = cr.pid;
#elif defined(__APPLE__)
        socklen_t len = sizeof(peer_pid);
        if (::getsockopt(cfd, SOL_LOCAL, LOCAL_PEERPID, &peer_pid, &len) != 0) peer_pid = -1;
#endif
        if (peer_pid <= 0) return false;
        const pid_t pgid = ::getpgid(peer_pid);
        return pgid == hook_pid || peer_pid == hook_pid;
    }

    void handle_hook_stdout_line(HookSlot& h, std::string_view line) {
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.rfind("HOOK OK name=", 0) == 0) {
            (void)h.claim_gate.claimed(h.refusals > 0);
        }
    }

    void drain_hook_stdout(HookSlot& h) {
        if (h.out_fd < 0) return;
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(h.out_fd, buf, sizeof(buf));
            if (n > 0) {
                h.out_buf.append(buf, static_cast<std::size_t>(n));
                std::size_t nl = 0;
                while ((nl = h.out_buf.find('\n')) != std::string::npos) {
                    const std::string line = h.out_buf.substr(0, nl);
                    h.out_buf.erase(0, nl + 1);
                    handle_hook_stdout_line(h, line);
                }
                if (h.out_buf.size() > 16384) h.out_buf.clear();
            } else if (n == 0) {
                close_fd_quiet(h.out_fd);
                break;
            } else {
                if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) close_fd_quiet(h.out_fd);
                break;
            }
        }
    }

    void finish_client(ClientConn& c, bool ack) {
        if (c.fd >= 0 && ack) {
            const char k = 'K';
            int flags = 0;
#if defined(MSG_NOSIGNAL)
            flags |= MSG_NOSIGNAL;
#endif
            ssize_t w = 0;
            do {
                w = ::send(c.fd, &k, 1, flags);
            } while (w < 0 && errno == EINTR);
        }
        close_fd_quiet(c.fd);
    }

    void process_frame(HookSlot& h, ClientConn& c, std::string_view raw_line) {
        ParsedBusFrame frame;
        if (!parse_bus_tsv_line(raw_line, frame)) {
            log_line("nexus-server: message bus: refused malformed frame on " + h.ai);
            finish_client(c, /*ack=*/true);
            return;
        }

        const std::string sender_low = bus::ascii_lower(frame.from);
        // Demand roster refresh once before rejecting a syntactically valid non-local sender as unlisted (v1 bus_grants.cpp:83-86).
        if (sender_low != "sprint" && bus::bus_peer_name(frame.from) &&
            bus::refused_outside_sender_reason(bus.snapshot(), frame.from).empty()) {
            bool known = false;
            bool should_demand_refresh = false;
            {
                std::lock_guard<std::mutex> lock(mu);
                known = roster.outside_peers.count(sender_low) != 0;
                if (!known && cfg.prepare_registry_read && !demand_refresh_used) {
                    demand_refresh_used = true;
                    should_demand_refresh = true;
                }
            }
            if (!known && should_demand_refresh) {
                maybe_schedule_roster_refresh(/*force=*/true);
                ++h.refusals;
                finish_client(c, /*ack=*/false);
                return;
            }
            bool refreshing = false;
            {
                std::lock_guard<std::mutex> lock(mu);
                refreshing = roster_refreshing && roster.outside_peers.count(sender_low) == 0;
            }
            if (refreshing) {
                ++h.refusals;
                finish_client(c, /*ack=*/false);
                return;
            }
        }

        // Create a primary session on demand if the AI is wakeable and currently has no live tab (v1 hub.cpp:1803-1806).
        if (!bus.stopped(bus::ascii_lower(h.ai)) && bus.presence(h.ai).duty != bus::Duty::Off) {
            bool has_live = false;
            for (const auto& s : bus.snapshot().sessions) {
                if (!s.archived && bus::ascii_lower(s.ai_name) == bus::ascii_lower(h.ai)) {
                    has_live = true;
                    break;
                }
            }
            if (!has_live && cfg.ensure_ai_session) {
                (void)cfg.ensure_ai_session(h.ai);
            }
        }

        const bus::InboundResult res = bridge.receive(
            bus::InboundMail{bus::ascii_lower(h.ai), frame.id, frame.from, frame.subject, frame.body, frame.reply_to});
        if (res.acknowledge()) {
            h.refusals = 0;
            h.backoff_ms = kHookBackoffInitMs;
            (void)h.claim_gate.admitted();
            finish_client(c, /*ack=*/true);
        } else {
            ++h.refusals;
            finish_client(c, /*ack=*/false);
        }
    }

    void pump_hook_sockets(HookSlot& h, std::uint64_t t_ms) {
        if (h.listen_fd >= 0) {
            for (;;) {
                const int cfd = ::accept(h.listen_fd, nullptr, nullptr);
                if (cfd < 0) break;
                if (!set_nonblocking_cloexec(cfd) || !verify_peer_in_hook_group(cfd, h.pid)) {
                    (void)::close(cfd);
                    continue;
                }
                h.clients.push_back(ClientConn{cfd, {}, t_ms});
            }
        }

        for (auto it = h.clients.begin(); it != h.clients.end();) {
            char buf[8192];
            bool done = false;
            for (;;) {
                const ssize_t n = ::read(it->fd, buf, sizeof(buf));
                if (n > 0) {
                    it->buf.append(buf, static_cast<std::size_t>(n));
                    if (it->buf.size() > kClientFrameMaxBytes) {
                        log_line("nexus-server: message bus: frame exceeded size cap on " + h.ai);
                        finish_client(*it, /*ack=*/true);
                        done = true;
                        break;
                    }
                    if (const auto nl = it->buf.find('\n'); nl != std::string::npos) {
                        process_frame(h, *it, std::string_view(it->buf).substr(0, nl + 1));
                        done = true;
                        break;
                    }
                } else if (n == 0) {
                    if (!it->buf.empty()) {
                        process_frame(h, *it, it->buf);
                    } else {
                        finish_client(*it, /*ack=*/false);
                    }
                    done = true;
                    break;
                } else {
                    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                        finish_client(*it, /*ack=*/false);
                        done = true;
                    }
                    break;
                }
            }
            if (!done && t_ms > it->accepted_ms + kClientStaleMs) {
                finish_client(*it, /*ack=*/false);
                done = true;
            }
            if (done || it->fd < 0) {
                it = h.clients.erase(it);
            } else {
                ++it;
            }
        }
    }

    void reap_and_supervise_hooks() {
        const std::uint64_t t_ms = steady_ms();
        std::map<std::string, std::string> wanted;
        {
            std::lock_guard<std::mutex> lock(mu);
            wanted = roster.ai_inboxes;
        }

        // Remove hooks for AIs no longer owned or whose Redis endpoint changed.
        std::vector<std::string> drop;
        for (const auto& [ai, h] : hooks) {
            const auto wit = wanted.find(ai);
            if (wit == wanted.end() || wit->second != h.redis_addr) drop.push_back(ai);
        }
        if (!drop.empty()) release_subset(drop);

        for (auto& [ai, h] : hooks) {
            drain_hook_stdout(h);
            pump_hook_sockets(h, t_ms);
            if (h.pid > 0) {
                int status = 0;
                const pid_t w = ::waitpid(h.pid, &status, WNOHANG);
                if (w == h.pid || (w < 0 && errno == ECHILD)) {
                    drain_hook_stdout(h);
                    h.pid = -1;
                    close_hook_fds_only(h);
                    h.next_start_ms = t_ms + h.backoff_ms;
                    h.backoff_ms = std::min(h.backoff_ms * 2, kHookBackoffMaxMs);
                }
            }
        }

        for (const auto& [ai, redis] : wanted) {
            HookSlot& h = hooks[ai];
            h.ai = ai;
            h.redis_addr = redis;
            if (h.pid <= 0 && t_ms >= h.next_start_ms) {
                (void)start_hook(h, t_ms);
            }
        }
    }

    void release_subset(const std::vector<std::string>& names) {
        std::vector<pid_t> pids;
        for (const auto& name : names) {
            const auto it = hooks.find(name);
            if (it == hooks.end()) continue;
            if (it->second.pid > 0) {
                (void)::kill(-it->second.pid, SIGTERM);
                (void)::kill(it->second.pid, SIGTERM);
                pids.push_back(it->second.pid);
            }
            close_hook_fds_only(it->second);
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!pids.empty()) {
            for (auto it = pids.begin(); it != pids.end();) {
                int status = 0;
                const pid_t w = ::waitpid(*it, &status, WNOHANG);
                if (w == *it || (w < 0 && errno == ECHILD)) {
                    it = pids.erase(it);
                } else {
                    ++it;
                }
            }
            if (pids.empty()) break;
            if (std::chrono::steady_clock::now() >= deadline) {
                for (pid_t pid : pids) {
                    (void)::kill(-pid, SIGKILL);
                    (void)::kill(pid, SIGKILL);
                    int status = 0;
                    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
                }
                break;
            }
            ::usleep(10000);
        }
        for (const auto& name : names) hooks.erase(name);
    }
#endif
};

OutsideBusRuntime::OutsideBusRuntime(bus::BusEngine& bus,
                                     bus::OutsideBridge& bridge,
                                     std::shared_ptr<AsyncJobCoordinator> async_jobs,
                                     Config cfg)
    : impl_(std::make_unique<Impl>(bus, bridge, std::move(async_jobs), std::move(cfg))) {
    impl_->bus.set_outside_names_fn([this](const std::string&) -> std::set<std::string> {
        std::lock_guard<std::mutex> lock(impl_->mu);
        return impl_->roster.outside_peers;
    });
    impl_->bus.set_outside_sender_allow_fn([this](const std::string&, const std::string& sender_lower) -> bool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        return impl_->roster.outside_peers.count(sender_lower) != 0;
    });
    if (impl_->cfg.wake_refusal) {
        impl_->bus.set_outside_wake_refusal_fn(impl_->cfg.wake_refusal);
    }
}

OutsideBusRuntime::~OutsideBusRuntime() { release_all(); }

void OutsideBusRuntime::start() {
    impl_->load_cached_roster();
    OutsideRosterSnapshot initial;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        initial = impl_->roster;
    }
    impl_->apply_roster_snapshot(std::move(initial), /*write_cache=*/false);
    tick();
}

void OutsideBusRuntime::tick() {
    if (!impl_->cfg.live_allowed || !impl_->cfg.live_allowed()) {
        release_all();
        return;
    }
    impl_->maybe_schedule_roster_refresh(/*force=*/false);
#if !defined(_WIN32)
    impl_->reap_and_supervise_hooks();
#endif
}

void OutsideBusRuntime::release_all() {
#if !defined(_WIN32)
    if (impl_->hooks.empty()) return;
    std::vector<std::string> all;
    all.reserve(impl_->hooks.size());
    for (const auto& [ai, _] : impl_->hooks) all.push_back(ai);
    impl_->release_subset(all);
#endif
}

std::vector<int> OutsideBusRuntime::poll_fds() const {
    std::vector<int> out;
#if !defined(_WIN32)
    for (const auto& [_, h] : impl_->hooks) {
        if (h.listen_fd >= 0) out.push_back(h.listen_fd);
        if (h.out_fd >= 0) out.push_back(h.out_fd);
        for (const auto& c : h.clients) {
            if (c.fd >= 0) out.push_back(c.fd);
        }
    }
#endif
    return out;
}

std::size_t OutsideBusRuntime::active_hook_count() const {
    std::size_t n = 0;
#if !defined(_WIN32)
    for (const auto& [_, h] : impl_->hooks) {
        if (h.pid > 0) ++n;
    }
#endif
    return n;
}

bool OutsideBusRuntime::has_active_hook(const std::string& ai) const {
#if !defined(_WIN32)
    for (const auto& [name, h] : impl_->hooks) {
        if (bus::ascii_lower(name) == bus::ascii_lower(ai) && h.pid > 0) return true;
    }
#else
    (void)ai;
#endif
    return false;
}

std::optional<AsyncMcpToolPlan> OutsideBusRuntime::plan_outside_send(
    const broker::CallerContext& caller,
    const std::string& tool_name,
    const broker::JsonValue& args,
    std::optional<broker::BrokerInfraResult>* immediate_out) {
    if (immediate_out != nullptr) immediate_out->reset();
    if (tool_name != "nexus_bus_send" || broker::is_timer_send(args)) return std::nullopt;
    if (has_spoof_keys(args) || !only_allowed_send_keys(args)) return std::nullopt;
    if (const broker::JsonValue* to_v = args.find("to"); to_v != nullptr && to_v->is_array()) return std::nullopt;

    std::string to, subject, body, reply_to;
    if (!args.get_string("to", to) || !args.get_string("subject", subject) || !args.get_string("body", body)) {
        return std::nullopt;
    }
    (void)args.get_string("reply_to", reply_to);

    if (to.empty() || !one_line_subject_ok(subject) || body.size() > broker::kBusPromptBytes ||
        blank_utf8(body) || !valid_utf8(body) || caller.ai_name.empty()) {
        return std::nullopt;
    }

    const std::string to_low = bus::ascii_lower(to);
    if (to_low.rfind("nexus/", 0) == 0 || to_low.rfind("nexus-", 0) == 0 || to.find('/') != std::string::npos) {
        // If `nexus/<unknown>` is addressed and no local AI has that name, return v1's exact words (hub.cpp:1712).
        if (to_low.rfind("nexus/", 0) == 0 && to.find('/', 6) == std::string::npos && to.size() > 6) {
            const std::string sub = to.substr(6);
            const auto* ai = bus::find_ai(impl_->bus.snapshot(), sub);
            if (ai == nullptr) {
                broker::BrokerInfraResult r;
                r.ok = false;
                r.refused = true;
                r.text = "No nexus AI here is named " + sub + ". Check the name with nexus_bus_status who.";
                r.capability = "bus.peer.send";
                r.domain = caller.access_domain();
                if (immediate_out != nullptr) {
                    *immediate_out = std::move(r);
                    return std::nullopt;
                }
                AsyncMcpToolPlan imm;
                imm.work = [r](const std::atomic<bool>&) { return r; };
                return imm;
            }
        }
        return std::nullopt;
    }

    bus::BusState st;
    if (!impl_->bus.snapshot_checked(st).ok) return std::nullopt;
    const bus::ResolvedTarget target = bus::resolve_target(st, to);
    if (target.kind == bus::ResolvedTarget::Kind::Session ||
        target.kind == bus::ResolvedTarget::Kind::ContinuingNoLiveSession) {
        return std::nullopt;
    }
    if (!target.error.ok && target.error.code != "unknown_recipient") {
        return std::nullopt;
    }

    auto make_immediate_refusal = [&](std::string msg) -> std::optional<AsyncMcpToolPlan> {
        broker::BrokerInfraResult r;
        r.ok = false;
        r.refused = true;
        r.text = std::move(msg);
        r.capability = "bus.peer.send";
        r.domain = caller.access_domain();
        if (immediate_out != nullptr) {
            *immediate_out = std::move(r);
            return std::nullopt;
        }
        AsyncMcpToolPlan p;
        p.work = [r = std::move(r)](const std::atomic<bool>&) { return r; };
        return p;
    };

    bool in_roster = (target.kind == bus::ResolvedTarget::Kind::OutsideBridge);
    std::string sender_redis;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->roster.outside_peers.count(to_low) != 0) in_roster = true;
        for (const auto& [ai, ep] : impl_->roster.ai_inboxes) {
            if (bus::ascii_lower(ai) == bus::ascii_lower(caller.ai_name)) {
                sender_redis = ep;
                break;
            }
        }
    }

    if (!in_roster) {
        return make_immediate_refusal(
            to + " is not an AI of this nexus and not in your message bus roster, so nothing would read it. "
                 "Check the name with nexus_bus_status who; an AI outside nexus is reachable once it is enabled in "
                 "the fleet's nova-config.");
    }

    if (!reply_to.empty() && !bus::outside_bus_id(reply_to)) {
        return make_immediate_refusal(
            "Reply to an AI outside nexus with the message bus id of its message, or send without reply_to.");
    }

    if (!impl_->cfg.live_allowed || !impl_->cfg.live_allowed() || sender_redis.empty()) {
        return make_immediate_refusal(
            "Not sent to " + to + ": " + caller.ai_name +
            " has no message bus inbox on this nexus server, and an AI sends on the bus only from its own. "
            "Ask for its nova-config row to name the bus.");
    }

    // Ensure the endpoint is registered on BusEngine so BusEngine::send scans secrets and enqueues into OutsideBridge.
    (void)impl_->bus.add_outside_endpoint(caller.ai_name, to_low);

    std::uint64_t from_sid = 0;
    (void)std::from_chars(caller.session_id.data(), caller.session_id.data() + caller.session_id.size(), from_sid);
    if (from_sid == 0) return std::nullopt;

    bus::SendRequest ask;
    ask.from_session = from_sid;
    ask.from_ai = caller.ai_name;
    ask.to = to_low;
    ask.subject = subject;
    ask.body = body;
    ask.reply_to = reply_to;
    const bus::SendReceipt rc = impl_->bus.send(ask);
    if (!rc.status.ok) {
        return make_immediate_refusal(rc.status.message);
    }

    const std::uint64_t t_now = impl_->now_ms();
    const std::optional<bus::OutboundMail> taken = impl_->bridge.take_one(rc.message_id, t_now);
    if (!taken.has_value()) {
        return make_immediate_refusal("Not sent to " + to + ": the server could not mark the send in its store.");
    }

    bus::NovaBusSend cmd;
    const bus::Status cmd_st = bus::nova_bus_send(*taken, /*prefixed=*/false, cmd);
    if (!cmd_st.ok) {
        (void)impl_->bridge.finish(taken->key, bus::RelayOutcome::Refused, t_now, cmd_st.message, /*already_told=*/true);
        return make_immediate_refusal(format_not_sent_one_line(*taken, cmd_st.message));
    }

    const std::string bin = impl_->nova_bus_binary();
    std::string bus_pw = impl_->cfg.service_secret ? impl_->cfg.service_secret("NOVA_BUS_PASSWORD") : std::string{};
    const std::string fallback_home = impl_->cfg.login_home;
    const std::uint64_t deadline_s =
        (impl_->cfg.test_helpers.has_value() && impl_->cfg.test_helpers->send_deadline_s > 0)
            ? impl_->cfg.test_helpers->send_deadline_s
            : bus::kNovaBusSendDeadlineS;

    AsyncMcpToolPlan plan;
    plan.timeout_ms = (deadline_s + 3) * 1000;
    plan.work = [this, mail = *taken, bin, cmd = std::move(cmd), fallback_home, sender_redis,
                 bus_pw = std::move(bus_pw), deadline_s, caller](const std::atomic<bool>& cancel_req) mutable {
        broker::BrokerInfraResult r;
        r.capability = "bus.peer.send";
        r.domain = caller.access_domain();
#if defined(_WIN32)
        (void)bin; (void)cmd; (void)fallback_home; (void)sender_redis; (void)deadline_s; (void)cancel_req;
        wipe_string(bus_pw);
        (void)impl_->bridge.finish(mail.key, bus::RelayOutcome::NotStarted, impl_->now_ms(), {}, /*already_told=*/true);
        r.ok = false;
        r.refused = true;
        r.text = "Not sent to " + mail.endpoint + ": the server could not start the send. Send it again shortly.";
        return r;
#else
        const bus::NovaBusSendEnd end = run_nova_bus_send_process(
            bin, cmd.args, cmd.stdin_text, fallback_home, sender_redis, std::move(bus_pw), deadline_s, cancel_req);
        wipe_string(bus_pw);
        const bool caller_hears_reply = !cancel_req.load(std::memory_order_relaxed);
        if (!end.launched && !end.timed_out && !end.signaled) {
            (void)impl_->bridge.finish(mail.key, bus::RelayOutcome::NotStarted, impl_->now_ms(), {},
                                       /*already_told=*/caller_hears_reply);
            r.ok = false;
            r.refused = true;
            r.text = format_not_sent_one_line(mail, "the server could not run nova-secrets and nova-bus");
            return r;
        }
        const bus::RelayVerdict verdict = bus::sort_nova_bus_send(mail, end, deadline_s);
        (void)impl_->bridge.finish(mail.key, verdict.outcome, impl_->now_ms(), verdict.words,
                                   /*already_told=*/caller_hears_reply);
        switch (verdict.outcome) {
            case bus::RelayOutcome::Relayed:
                r.ok = true;
                r.refused = false;
                r.text = "Sent to " + mail.endpoint + " on the message bus as " + mail.from_ai +
                         (verdict.words.empty() ? "" : " (id " + verdict.words + ")") + ".";
                break;
            case bus::RelayOutcome::Unknown:
                r.ok = false;
                r.refused = true;
                r.text = "Not confirmed: nova-bus send did not finish (" + verdict.words +
                         "), so the message may or may not have reached " + mail.endpoint + ". Ask " + mail.endpoint +
                         " before sending it again.";
                break;
            case bus::RelayOutcome::Refused:
            case bus::RelayOutcome::NotStarted:
                r.ok = false;
                r.refused = true;
                r.text = format_not_sent_one_line(mail, verdict.words);
                break;
        }
        return r;
#endif
    };
    return plan;
}

}  // namespace nexus::app::engine
