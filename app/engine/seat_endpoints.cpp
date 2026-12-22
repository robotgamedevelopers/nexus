#include "app/engine/seat_endpoints.h"

#include "app/drivers/wall_spec.h"
#include "app/engine/engine.h"
#include "app/engine/wall_enforcer.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#include <process.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace fs = std::filesystem;

namespace {

constexpr std::uint64_t kSeatConnIdBase = 1ULL << 48;
constexpr std::size_t kSocketLeafHeadroom = 32u;
// Amortization threshold for O(N) offset buffer compaction; avoids per-line / per-chunk memmove.
constexpr std::size_t kBufCompactThresholdBytes = 64u * 1024u;

unsigned long current_pid_ul() noexcept {
#if defined(_WIN32)
    return static_cast<unsigned long>(::_getpid());
#else
    return static_cast<unsigned long>(::getpid());
#endif
}

bool is_safe_single_path_segment(std::string_view s) {
    if (s.empty() || s == "." || s == "..") return false;
    for (unsigned char c : s) {
        if (c == '/' || c == '\\' || c == '\0' || c < 0x20u || c == 0x7Fu) return false;
    }
    return true;
}

#if !defined(_WIN32)
std::atomic<std::uint64_t> g_socket_leaf_seq{0};

void apply_nosigpipe(int fd) noexcept {
    if (fd < 0) return;
#if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    // Raise AF_UNIX stream buffers above XNU's 8 KiB default so multi-hundred-KiB MCP replies transfer without 64x wakeups.
    int buf_bytes = 256 * 1024;
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf_bytes, sizeof(buf_bytes));
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf_bytes, sizeof(buf_bytes));
}

bool set_nonblock_cloexec(int fd) {
    if (fd < 0) return false;
    const int fl = ::fcntl(fd, F_GETFL);
    if (fl < 0 || ::fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0) return false;
    const int fdfl = ::fcntl(fd, F_GETFD);
    if (fdfl < 0 || ::fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) != 0) return false;
    apply_nosigpipe(fd);
    return true;
}

bool verify_same_uid_peer(int fd) {
#if defined(__linux__)
    struct ucred cr{};
    socklen_t len = sizeof(cr);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) != 0) return false;
    return cr.uid == ::geteuid();
#elif defined(__APPLE__) || defined(__FreeBSD__)
    uid_t euid = 0;
    gid_t egid = 0;
    if (::getpeereid(fd, &euid, &egid) != 0) return false;
    return euid == ::geteuid();
#else
    (void)fd;
    return true;
#endif
}

#if defined(__linux__)
bool verify_unix_stream_fd(int fd) {
#if defined(SO_DOMAIN)
    int domain = 0;
    socklen_t dlen = sizeof(domain);
    if (::getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &dlen) != 0 || domain != AF_UNIX) return false;
#else
    struct sockaddr_storage sa{};
    socklen_t salen = sizeof(sa);
    if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&sa), &salen) != 0 || sa.ss_family != AF_UNIX) {
        return false;
    }
#endif
    int stype = 0;
    socklen_t tlen = sizeof(stype);
    if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &stype, &tlen) != 0 || stype != SOCK_STREAM) return false;
    return true;
}
#endif

// Creates (if absent) and opens a single directory component with O_DIRECTORY | O_NOFOLLOW,
// verifying non-symlink, UID == geteuid(), and exact 0700 permissions (re-fstat'ing after fchmod).
bool ensure_private_dir_single_posix(const fs::path& dir_path, std::string& out_err) {
    if (::mkdir(dir_path.c_str(), 0700) != 0 && errno != EEXIST) {
        out_err = "cannot mkdir private MCP directory: " + dir_path.string();
        return false;
    }
    const int dfd = ::open(dir_path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) {
        out_err = "cannot open private MCP directory safely (symlink or missing): " + dir_path.string();
        return false;
    }
    struct stat st{};
    if (::fstat(dfd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
        ::close(dfd);
        out_err = "unsafe ownership on private MCP directory: " + dir_path.string();
        return false;
    }
    if ((st.st_mode & 0777) != 0700) {
        if (::fchmod(dfd, 0700) != 0 || ::fstat(dfd, &st) != 0 || (st.st_mode & 0777) != 0700) {
            ::close(dfd);
            out_err = "cannot enforce 0700 on private MCP directory: " + dir_path.string();
            return false;
        }
    }
    ::close(dfd);
    return true;
}

bool ensure_private_dir_chain_posix(const fs::path& root_dir,
                                    const std::vector<std::string>& segments,
                                    std::string& out_err) {
    std::error_code ec;
    fs::create_directories(root_dir, ec);
    if (ec) {
        out_err = "cannot create state root directory: " + ec.message();
        return false;
    }
    fs::path cur = root_dir;
    for (const std::string& seg : segments) {
        if (!is_safe_single_path_segment(seg)) {
            out_err = "invalid directory segment in private MCP path";
            return false;
        }
        cur /= seg;
        if (!ensure_private_dir_single_posix(cur, out_err)) return false;
    }
    return true;
}

bool write_private_file_posix(const fs::path& path, const std::string& content, std::string& out_err) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        out_err = "cannot write private MCP config file: " + path.string();
        return false;
    }
    struct stat st{};
    if (::fchmod(fd, 0600) != 0 || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0777) != 0600) {
        ::close(fd);
        (void)::unlink(path.c_str());
        out_err = "cannot enforce 0600 on private MCP config file: " + path.string();
        return false;
    }
    std::size_t off = 0;
    while (off < content.size()) {
        const ssize_t w = ::write(fd, content.data() + off, content.size() - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            out_err = "write failed for private MCP config file: " + path.string();
            return false;
        }
        off += static_cast<std::size_t>(w);
    }
    ::close(fd);
    return true;
}
#endif

bool write_private_seat_config_portable(const fs::path& state_root,
                                        const std::string& ai_name,
                                        const std::string& ep_leaf,
                                        const fs::path& file_path,
                                        const std::string& content,
                                        std::string& out_err) {
#if !defined(_WIN32)
    if (!ensure_private_dir_chain_posix(state_root, {"mcp", ai_name, ep_leaf}, out_err)) return false;
    return write_private_file_posix(file_path, content, out_err);
#else
    std::error_code ec;
    fs::create_directories(state_root / "mcp" / ai_name / ep_leaf, ec);
    if (ec) {
        out_err = "cannot create MCP directory: " + ec.message();
        return false;
    }
    std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        out_err = "cannot open MCP config file: " + file_path.string();
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
    if (!out) {
        out_err = "cannot write MCP config file: " + file_path.string();
        return false;
    }
    return true;
#endif
}

}  // namespace

SeatEndpointManager::SeatEndpointManager(UnifiedServerEngine& engine,
                                         std::string state_dir,
                                         const PlatformWallEnforcer* wall_enforcer,
                                         bool synthetic_transport_only,
                                         bool force_synthetic_dial_fd)
    : engine_(engine),
      state_dir_(std::move(state_dir)),
      wall_enforcer_(wall_enforcer),
      synthetic_only_(synthetic_transport_only),
      force_synthetic_dial_fd_(force_synthetic_dial_fd),
      deferred_inbox_(std::make_shared<DeferredQueue>()) {
    (void)wall_enforcer_;
    (void)deferred_inbox_;
}

SeatEndpointManager::~SeatEndpointManager() { shutdown(); }

std::size_t SeatEndpointManager::active_client_count(const std::string& session_id, bool is_child) const {
    const auto it = endpoints_.find(EndpointKey{session_id, is_child});
    return it == endpoints_.end() ? 0u : it->second.clients.size();
}

std::size_t SeatEndpointManager::pending_client_tx_bytes(const std::string& session_id,
                                                         bool is_child,
                                                         std::size_t client_index) const {
    const auto it = endpoints_.find(EndpointKey{session_id, is_child});
    if (it == endpoints_.end() || client_index >= it->second.clients.size()) return 0u;
    const auto& cl = it->second.clients[client_index];
    return cl.tx_buf.size() > cl.tx_off ? (cl.tx_buf.size() - cl.tx_off) : 0u;
}

std::string SeatEndpointManager::choose_socket_dir(const std::string& ai_name, std::string& out_error) const {
#if !defined(_WIN32)
    std::error_code ec;
    fs::path abs_state = fs::absolute(fs::path(state_dir_), ec);
    if (ec) abs_state = fs::path(state_dir_);
    abs_state = abs_state.lexically_normal();

    const fs::path seat_mcp = (abs_state / "mcp" / ai_name).lexically_normal();
    if (seat_mcp.string().size() + kSocketLeafHeadroom < sizeof(sockaddr_un{}.sun_path)) {
        if (ensure_private_dir_chain_posix(abs_state, {"mcp", ai_name}, out_error)) {
            const fs::path real = fs::weakly_canonical(seat_mcp, ec);
            const std::string resolved = (!ec && !real.empty()) ? real.string() : seat_mcp.string();
            if (resolved.size() + kSocketLeafHeadroom < sizeof(sockaddr_un{}.sun_path)) {
                return resolved;
            }
        }
        out_error.clear();
    }

    const char* root = "/var/tmp";
    struct stat rst{};
    if (::stat(root, &rst) != 0 || !S_ISDIR(rst.st_mode)) {
        root = "/tmp";
    }
    const fs::path short_dir = fs::path(root) / ("nxm-" + std::to_string(static_cast<unsigned long>(::geteuid())));
    if (!ensure_private_dir_single_posix(short_dir, out_error)) return {};
    const fs::path real = fs::weakly_canonical(short_dir, ec);
    const std::string resolved = (!ec && !real.empty()) ? real.string() : short_dir.string();
    if (resolved.size() + kSocketLeafHeadroom >= sizeof(sockaddr_un{}.sun_path)) {
        out_error = "MCP Unix socket directory exceeds sun_path limit: " + resolved;
        return {};
    }
    return resolved;
#else
    (void)out_error;
    return (fs::path(state_dir_) / "mcp" / ai_name).string();
#endif
}

drivers::Status SeatEndpointManager::acquire(const drivers::SessionConfig& cfg,
                                             bool admin,
                                             bool is_child,
                                             drivers::DriverSessionManager::SeatMcpBinding& out) {
    out = {};
    if (closed_) return drivers::Status::refused("seat endpoint manager is closed");
    if (cfg.session_id.empty() || cfg.ai_name.empty()) {
        return drivers::Status::refused("seat endpoint requires non-empty ai_name and session_id");
    }
    if (!is_safe_single_path_segment(cfg.ai_name)) {
        return drivers::Status::refused("seat endpoint refused: invalid ai_name path segment");
    }
    // Unrostered standalone test fixtures (no accounts.json/ais.json, empty owner) have no valid MCP CallerContext.
    if (!engine_.has_configured_roster()) {
        return drivers::Status::ok();
    }

    release(cfg.session_id, is_child);

    std::string credential;
    const auto cred_st = engine_.issue_seat_credential(cfg.ai_name, cfg.session_id, is_child, credential);
    if (!cred_st.ok()) {
        return drivers::Status::refused(cred_st.what);
    }

    const std::uint64_t ep_id = ++next_endpoint_id_;
    const std::string ep_leaf = "ep-" + std::to_string(current_pid_ul()) + "-" + std::to_string(ep_id);
    std::error_code ec;
    fs::path abs_state = fs::absolute(fs::path(state_dir_), ec);
    if (ec) abs_state = fs::path(state_dir_);
    abs_state = abs_state.lexically_normal();

    const fs::path ep_dir = (abs_state / "mcp" / cfg.ai_name / ep_leaf).lexically_normal();
    const fs::path claude_cfg = ep_dir / "claude-mcp.json";

    EndpointRecord rec;
    rec.endpoint_id = ep_id;
    rec.ai_name = cfg.ai_name;
    rec.session_id = cfg.session_id;
    rec.is_child = is_child;
    rec.credential = credential;
    rec.config_dir = ep_dir.string();
    rec.claude_config_path = claude_cfg.string();
    rec.virtual_conn_id = kSeatConnIdBase + (++next_conn_seq_);
    rec.virtual_tag = engine_.open_async_connection(rec.virtual_conn_id);

    auto fail_and_cleanup = [&](const std::string& why) -> drivers::Status {
        close_endpoint_record(rec);
        return drivers::Status::failed(why);
    };

    std::optional<int> child_dial_fd;
    std::string bridge_bin;

    if (synthetic_only_) {
        if (force_synthetic_dial_fd_ && !admin) {
            child_dial_fd = is_child ? 43 : 42;
            bridge_bin = "nexus-sandbox";
        } else {
            rec.socket_path = (ep_dir / "mcp.sock").string();
        }
    } else {
#if !defined(_WIN32)
#if defined(__linux__)
        const bool use_linux_dial = !admin && wall_enforcer_ != nullptr;
        if (wall_enforcer_ != nullptr) {
            std::string why;
            bridge_bin = wall_enforcer_->resolve_wall_exec_bin(&why);
            if (use_linux_dial && bridge_bin.empty()) {
                return fail_and_cleanup("Linux walled seat endpoint requires trusted nexus-wall-exec: " + why);
            }
        }
        if (use_linux_dial) {
            int sp[2] = {-1, -1};
            if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sp) != 0) {
                return fail_and_cleanup("socketpair for Linux seat dial_fd failed");
            }
            apply_nosigpipe(sp[0]);
            const int high_fd = ::fcntl(sp[1], F_DUPFD_CLOEXEC, 32);
            ::close(sp[1]);
            if (high_fd < 3) {
                ::close(sp[0]);
                return fail_and_cleanup("dup high child dial_fd failed");
            }
            // Restore blocking mode on the child-inherited dial descriptor while keeping sp[0] O_NONBLOCK.
            const int cfl = ::fcntl(high_fd, F_GETFL);
            if (cfl >= 0) (void)::fcntl(high_fd, F_SETFL, cfl & ~O_NONBLOCK);
            rec.server_dial_fd = sp[0];
            child_dial_fd = high_fd;
        } else
#endif
        {
            std::string sdir_err;
            const std::string sock_dir = choose_socket_dir(cfg.ai_name, sdir_err);
            if (sock_dir.empty()) {
                return fail_and_cleanup(sdir_err.empty() ? "cannot allocate MCP socket dir" : sdir_err);
            }
            const unsigned long pid = current_pid_ul();
            const std::uint64_t seq = g_socket_leaf_seq.fetch_add(1, std::memory_order_relaxed) + 1ULL;
            rec.socket_path = sock_dir + "/e" + std::to_string(pid) + "-" + std::to_string(seq) + ".sock";

            struct stat existing{};
            if (::lstat(rec.socket_path.c_str(), &existing) == 0 && S_ISSOCK(existing.st_mode)) {
                (void)::unlink(rec.socket_path.c_str());
            }

            struct sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            if (rec.socket_path.size() >= sizeof(addr.sun_path)) {
                return fail_and_cleanup("seat MCP socket path exceeds sun_path: " + rec.socket_path);
            }
            std::memcpy(addr.sun_path, rec.socket_path.c_str(), rec.socket_path.size() + 1);

#if defined(__linux__)
            const int lfd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            if (lfd < 0) {
                return fail_and_cleanup("socket(AF_UNIX) failed for seat endpoint");
            }
            apply_nosigpipe(lfd);
#else
            const int lfd = ::socket(AF_UNIX, SOCK_STREAM, 0);
            if (lfd < 0) {
                return fail_and_cleanup("socket(AF_UNIX) failed for seat endpoint");
            }
            if (!set_nonblock_cloexec(lfd)) {
                ::close(lfd);
                return fail_and_cleanup("fcntl nonblock failed on seat listening socket");
            }
#endif
            (void)::fchmod(lfd, 0600);
            if (::bind(lfd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) != 0) {
                ::close(lfd);
                return fail_and_cleanup("bind failed on seat MCP socket: " + rec.socket_path);
            }
            (void)::chmod(rec.socket_path.c_str(), 0600);
            if (::listen(lfd, 64) != 0) {
                ::close(lfd);
                (void)::unlink(rec.socket_path.c_str());
                return fail_and_cleanup("listen failed on seat MCP socket: " + rec.socket_path);
            }
            rec.listen_fd = lfd;
        }
#else
        rec.socket_path = (ep_dir / "mcp.sock").string();
#endif
    }

    const std::string claude_json =
        drivers::render_claude_mcp_config_json(rec.socket_path, child_dial_fd, bridge_bin);
    std::string f_err;
    if (!write_private_seat_config_portable(abs_state, cfg.ai_name, ep_leaf, claude_cfg, claude_json, f_err)) {
#if !defined(_WIN32)
        if (!synthetic_only_ && child_dial_fd.has_value() && *child_dial_fd >= 3) {
            ::close(*child_dial_fd);
        }
#endif
        return fail_and_cleanup(f_err);
    }

    const auto cmd = drivers::build_mcp_stdio_command(rec.socket_path, child_dial_fd, bridge_bin);
    out.credential = rec.credential;
    out.mcp_command.command = cmd.command;
    out.mcp_command.args = cmd.args;
    out.mcp_socket = rec.socket_path;
    out.dial_fd = child_dial_fd;
    if (!synthetic_only_ && child_dial_fd.has_value()) {
        out.owned_child_fd = child_dial_fd;
    }
    out.mcp_bridge_bin = bridge_bin;
    out.claude_mcp_config_path = rec.claude_config_path;
    out.mcp_config_dir = rec.config_dir;

    endpoints_[EndpointKey{cfg.session_id, is_child}] = std::move(rec);
    return drivers::Status::ok();
}

void SeatEndpointManager::close_endpoint_record(EndpointRecord& ep) {
    if (!ep.credential.empty()) {
        engine_.revoke_seat_credential(ep.credential);
        ep.credential.clear();
    }
    if (ep.virtual_conn_id != 0) {
        engine_.on_async_connection_closed(ep.virtual_conn_id);
        ep.virtual_conn_id = 0;
    }
#if !defined(_WIN32)
    for (auto& cl : ep.clients) {
        if (cl.conn_id != 0) {
            engine_.on_async_connection_closed(cl.conn_id);
            cl.conn_id = 0;
        }
        if (cl.fd >= 0) {
            ::close(cl.fd);
            cl.fd = -1;
        }
    }
    ep.clients.clear();
    if (ep.listen_fd >= 0) {
        ::close(ep.listen_fd);
        ep.listen_fd = -1;
    }
    if (ep.server_dial_fd >= 0) {
        ::close(ep.server_dial_fd);
        ep.server_dial_fd = -1;
    }
    if (!synthetic_only_ && !ep.socket_path.empty()) {
        struct stat lst{};
        if (::lstat(ep.socket_path.c_str(), &lst) == 0 && S_ISSOCK(lst.st_mode)) {
            (void)::unlink(ep.socket_path.c_str());
        }
    }
    if (!ep.claude_config_path.empty()) {
        struct stat lst{};
        if (::lstat(ep.claude_config_path.c_str(), &lst) == 0 && S_ISREG(lst.st_mode)) {
            (void)::unlink(ep.claude_config_path.c_str());
        }
        ep.claude_config_path.clear();
    }
    if (!ep.config_dir.empty()) {
        struct stat lst{};
        if (::lstat(ep.config_dir.c_str(), &lst) == 0 && S_ISDIR(lst.st_mode)) {
            (void)::rmdir(ep.config_dir.c_str());
        }
        ep.config_dir.clear();
    }
#else
    if (!ep.claude_config_path.empty()) {
        std::error_code ec;
        fs::remove(fs::path(ep.claude_config_path), ec);
        ep.claude_config_path.clear();
    }
    if (!ep.config_dir.empty()) {
        std::error_code ec;
        fs::remove(fs::path(ep.config_dir), ec);
        ep.config_dir.clear();
    }
#endif
}

void SeatEndpointManager::release(const std::string& session_id, bool is_child) {
    const auto it = endpoints_.find(EndpointKey{session_id, is_child});
    if (it == endpoints_.end()) return;
    close_endpoint_record(it->second);
    endpoints_.erase(it);
}

void SeatEndpointManager::shutdown() {
    if (closed_) return;
    closed_ = true;
    for (auto& kv : endpoints_) {
        close_endpoint_record(kv.second);
    }
    endpoints_.clear();
}

std::string SeatEndpointManager::send_virtual_request(const std::string& session_id,
                                                      bool is_child,
                                                      std::string_view request_json,
                                                      broker::McpServer::Reply on_reply) {
    const auto it = endpoints_.find(EndpointKey{session_id, is_child});
    if (it == endpoints_.end()) {
        return R"({"jsonrpc":"2.0","id":null,"error":{"code":-32001,"message":"REFUSED: unknown or closed seat endpoint"}})";
    }
    const auto& ep = it->second;
    return engine_.handle_driver_rpc_async(ep.credential, request_json, ep.virtual_tag, std::move(on_reply),
                                           /*mcp_only=*/true);
}

bool SeatEndpointManager::wait_for_io(int timeout_ms) {
    if (closed_ || synthetic_only_ || endpoints_.empty() || timeout_ms <= 0) return false;
#if !defined(_WIN32)
    {
        std::lock_guard<std::mutex> lock(deferred_inbox_->mu);
        if (!deferred_inbox_->items.empty()) return true;
    }
    std::vector<struct pollfd> pfds;
    for (const auto& [key, ep] : endpoints_) {
        (void)key;
        if (ep.listen_fd >= 0) {
            pfds.push_back(pollfd{ep.listen_fd, POLLIN, 0});
        }
        if (ep.server_dial_fd >= 0) {
            pfds.push_back(pollfd{ep.server_dial_fd, POLLIN, 0});
        }
        for (const auto& cl : ep.clients) {
            if (cl.fd < 0) continue;
            const std::size_t tx_pending = cl.tx_buf.size() > cl.tx_off ? (cl.tx_buf.size() - cl.tx_off) : 0u;
            const bool backpressured = tx_pending >= kTxBackpressureStopReadBytes;
            if (!cl.peer_err && !backpressured && cl.rx_off < cl.rx_buf.size() &&
                cl.rx_buf.find('\n', cl.rx_off) != std::string::npos) {
                return true;
            }
            short ev = (!cl.peer_eof && !cl.peer_err && !backpressured) ? POLLIN : 0;
            if (tx_pending > 0 && !cl.peer_err) ev |= POLLOUT;
            if (ev != 0) pfds.push_back(pollfd{cl.fd, ev, 0});
        }
    }
    if (pfds.empty()) return false;
    const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout_ms);
    return rc > 0;
#else
    return false;
#endif
}

std::size_t SeatEndpointManager::pump_nonblocking() {
    if (closed_ || endpoints_.empty()) return 0;
    std::size_t progressed = 0;

#if !defined(_WIN32)
    auto pending_tx = [](const ClientStream& cl) noexcept -> std::size_t {
        return cl.tx_buf.size() > cl.tx_off ? (cl.tx_buf.size() - cl.tx_off) : 0u;
    };
    auto pending_rx = [](const ClientStream& cl) noexcept -> std::size_t {
        return cl.rx_buf.size() > cl.rx_off ? (cl.rx_buf.size() - cl.rx_off) : 0u;
    };
    auto append_tx = [&](ClientStream& cl, std::string_view payload) -> bool {
        if (cl.tx_off >= cl.tx_buf.size()) {
            cl.tx_buf.clear();
            cl.tx_off = 0;
        } else if (cl.tx_off >= kBufCompactThresholdBytes) {
            cl.tx_buf.erase(0, cl.tx_off);
            cl.tx_off = 0;
        }
        const std::size_t add_nl = (payload.empty() || payload.back() != '\n') ? 1u : 0u;
        if (pending_tx(cl) + payload.size() + add_nl > kMaxClientTxBufBytes) {
            cl.peer_err = true;
            return false;
        }
        cl.tx_buf.append(payload.data(), payload.size());
        if (add_nl != 0u) cl.tx_buf.push_back('\n');
        return true;
    };

    // 1. Route any completed deferred replies into their target ClientStream::tx_buf.
    {
        std::deque<std::pair<std::uint64_t, std::string>> ready;
        {
            std::lock_guard<std::mutex> lock(deferred_inbox_->mu);
            ready.swap(deferred_inbox_->items);
        }
        for (auto& [cid, payload] : ready) {
            for (auto& [key, ep] : endpoints_) {
                (void)key;
                for (auto& cl : ep.clients) {
                    if (cl.conn_id == cid && cl.fd >= 0 && !cl.peer_err) {
                        (void)append_tx(cl, payload);
                        ++progressed;
                    }
                }
            }
        }
    }

    const int send_flags = MSG_DONTWAIT
#if defined(MSG_NOSIGNAL)
                           | MSG_NOSIGNAL
#endif
        ;
    const std::uint64_t now_ms = engine_.engine_now_ms();

    auto flush_tx = [&](ClientStream& cl) {
        while (!cl.peer_err && cl.tx_off < cl.tx_buf.size()) {
            const ssize_t nw = ::send(cl.fd,
                                      cl.tx_buf.data() + cl.tx_off,
                                      cl.tx_buf.size() - cl.tx_off,
                                      send_flags);
            if (nw < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                cl.peer_err = true;
                break;
            }
            if (nw == 0) break;
            cl.tx_off += static_cast<std::size_t>(nw);
            ++progressed;
        }
        if (cl.tx_off >= cl.tx_buf.size()) {
            cl.tx_buf.clear();
            cl.tx_off = 0;
        } else if (cl.tx_off >= kBufCompactThresholdBytes) {
            cl.tx_buf.erase(0, cl.tx_off);
            cl.tx_off = 0;
        }
    };

    for (auto& [key, ep] : endpoints_) {
        (void)key;
        // 2a. Non-blocking accept on Unix socket listener (shedding excess connections above kMaxClientsPerEndpoint).
        if (ep.listen_fd >= 0) {
            for (int budget = 0; budget < 16; ++budget) {
#if defined(__linux__)
                const int afd = ::accept4(ep.listen_fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (afd < 0) break;
                apply_nosigpipe(afd);
                if (ep.clients.size() >= kMaxClientsPerEndpoint || !verify_same_uid_peer(afd)) {
                    ::close(afd);
                    ++progressed;
                    continue;
                }
#else
                const int afd = ::accept(ep.listen_fd, nullptr, nullptr);
                if (afd < 0) break;
                if (ep.clients.size() >= kMaxClientsPerEndpoint || !verify_same_uid_peer(afd) ||
                    !set_nonblock_cloexec(afd)) {
                    ::close(afd);
                    ++progressed;
                    continue;
                }
#endif
                ClientStream cl;
                cl.fd = afd;
                cl.conn_id = kSeatConnIdBase + (++next_conn_seq_);
                cl.tag = engine_.open_async_connection(cl.conn_id);
                ep.clients.push_back(std::move(cl));
                ++progressed;
            }
        }

        // 2b. Non-blocking SCM_RIGHTS accept on Linux dial_fd socketpair.
#if defined(__linux__)
        if (ep.server_dial_fd >= 0) {
            for (int budget = 0; budget < 16; ++budget) {
                char byte = 0;
                struct iovec io{&byte, 1};
                union {
                    struct cmsghdr align;
                    char bytes[CMSG_SPACE(sizeof(int) * 4)];
                } ctrl{};
                struct msghdr msg{};
                msg.msg_iov = &io;
                msg.msg_iovlen = 1;
                msg.msg_control = ctrl.bytes;
                msg.msg_controllen = sizeof(ctrl.bytes);
                const ssize_t nr = ::recvmsg(ep.server_dial_fd, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
                if (nr <= 0) break;

                std::vector<int> fds;
                for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c != nullptr; c = CMSG_NXTHDR(&msg, c)) {
                    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS &&
                        c->cmsg_len >= CMSG_LEN(sizeof(int))) {
                        const std::size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                        const auto* raw = reinterpret_cast<const unsigned char*>(CMSG_DATA(c));
                        for (std::size_t k = 0; k < count; ++k) {
                            int passed = -1;
                            std::memcpy(&passed, raw + k * sizeof(int), sizeof(int));
                            if (passed >= 0) fds.push_back(passed);
                        }
                    }
                }
                if (ep.clients.size() >= kMaxClientsPerEndpoint || fds.size() != 1 ||
                    (msg.msg_flags & MSG_CTRUNC) != 0 || !verify_unix_stream_fd(fds[0]) ||
                    !set_nonblock_cloexec(fds[0])) {
                    for (int bad : fds) ::close(bad);
                    ++progressed;
                    continue;
                }
                ClientStream cl;
                cl.fd = fds[0];
                cl.conn_id = kSeatConnIdBase + (++next_conn_seq_);
                cl.tag = engine_.open_async_connection(cl.conn_id);
                ep.clients.push_back(std::move(cl));
                ++progressed;
            }
        }
#endif

        // 3. Non-blocking drain, bounded read, O(N) offset line dispatch, and write on each accepted client stream.
        for (std::size_t ci = 0; ci < ep.clients.size();) {
            ClientStream& cl = ep.clients[ci];

            // Drain any pending tx_buf bytes first so a peer that drained its socket lifts backpressure immediately.
            flush_tx(cl);

            bool got_rx_bytes = false;
            if (!cl.peer_eof && !cl.peer_err && pending_tx(cl) < kTxBackpressureStopReadBytes) {
                if (cl.rx_off >= cl.rx_buf.size()) {
                    cl.rx_buf.clear();
                    cl.rx_off = 0;
                } else if (cl.rx_off >= kBufCompactThresholdBytes) {
                    cl.rx_buf.erase(0, cl.rx_off);
                    cl.rx_off = 0;
                }

                char rbuf[16384];
                for (int rbudget = 0; rbudget < 16 && !cl.peer_eof && !cl.peer_err; ++rbudget) {
                    const std::size_t cur_rx = pending_rx(cl);
                    if (cur_rx >= kMaxSeatRpcLineBytes &&
                        cl.rx_buf.find('\n', cl.rx_off) != std::string::npos) {
                        // Complete lines are already buffered awaiting per-pump slicing; hold further reads in kernel.
                        break;
                    }
                    const ssize_t nr = ::recv(cl.fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
                    if (nr < 0) {
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        cl.peer_err = true;
                        break;
                    }
                    if (nr == 0) {
                        cl.peer_eof = true;
                        break;
                    }
                    cl.rx_buf.append(rbuf, static_cast<std::size_t>(nr));
                    got_rx_bytes = true;
                    ++progressed;

                    if (pending_rx(cl) > kMaxSeatRpcLineBytes &&
                        cl.rx_buf.find('\n', cl.rx_off) == std::string::npos) {
                        cl.peer_err = true;
                        break;
                    }
                }
            }

            std::size_t scan_off = cl.rx_off;
            std::size_t dispatched_lines = 0;
            bool consumed_newline = false;
            while (!cl.peer_err && dispatched_lines < kMaxLinesPerClientPump &&
                   pending_tx(cl) < kTxBackpressureStopReadBytes) {
                const std::size_t nl = cl.rx_buf.find('\n', scan_off);
                if (nl == std::string::npos) break;
                consumed_newline = true;
                std::size_t line_end = nl;
                if (line_end > scan_off && cl.rx_buf[line_end - 1] == '\r') {
                    --line_end;
                }
                const std::size_t line_len = line_end - scan_off;
                if (line_len > kMaxSeatRpcLineBytes) {
                    cl.peer_err = true;
                    break;
                }
                if (line_len == 0) {
                    scan_off = nl + 1;
                    ++progressed;
                    continue;
                }
                const std::string_view line(cl.rx_buf.data() + scan_off, line_len);
                scan_off = nl + 1;
                ++dispatched_lines;

                const std::uint64_t target_cid = cl.conn_id;
                auto inbox = deferred_inbox_;
                std::string immediate = engine_.handle_driver_rpc_async(
                    ep.credential, line, cl.tag,
                    [inbox, target_cid](std::string deferred) {
                        if (deferred.empty() || !inbox) return;
                        std::lock_guard<std::mutex> lock(inbox->mu);
                        inbox->items.emplace_back(target_cid, std::move(deferred));
                    },
                    /*mcp_only=*/true);
                if (!immediate.empty()) {
                    (void)append_tx(cl, immediate);
                }
                ++progressed;
            }
            cl.rx_off = scan_off;
            if (cl.rx_off >= cl.rx_buf.size()) {
                cl.rx_buf.clear();
                cl.rx_off = 0;
                cl.has_partial_line = false;
                cl.partial_line_since_ms = 0;
            } else {
                if (cl.rx_off >= kBufCompactThresholdBytes) {
                    cl.rx_buf.erase(0, cl.rx_off);
                    cl.rx_off = 0;
                }
                if (cl.rx_buf.find('\n', cl.rx_off) == std::string::npos) {
                    if (pending_rx(cl) > kMaxSeatRpcLineBytes) {
                        cl.peer_err = true;
                    } else if (got_rx_bytes || consumed_newline || !cl.has_partial_line) {
                        cl.has_partial_line = true;
                        cl.partial_line_since_ms = now_ms;
                    } else if (now_ms > cl.partial_line_since_ms &&
                               (now_ms - cl.partial_line_since_ms) > kPartialLineIdleTimeoutMs) {
                        cl.peer_err = true;
                    }
                } else {
                    cl.has_partial_line = false;
                    cl.partial_line_since_ms = 0;
                }
            }

            flush_tx(cl);

            const bool no_buffered_lines =
                cl.rx_off >= cl.rx_buf.size() || cl.rx_buf.find('\n', cl.rx_off) == std::string::npos;
            if (cl.peer_err || (cl.peer_eof && pending_tx(cl) == 0u && no_buffered_lines)) {
                if (cl.conn_id != 0) {
                    engine_.on_async_connection_closed(cl.conn_id);
                    cl.conn_id = 0;
                }
                if (cl.fd >= 0) {
                    ::close(cl.fd);
                    cl.fd = -1;
                }
                ep.clients.erase(ep.clients.begin() + static_cast<std::ptrdiff_t>(ci));
                ++progressed;
            } else {
                ++ci;
            }
        }
    }
#endif
    return progressed;
}

}  // namespace nexus::app::engine
