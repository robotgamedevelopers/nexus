#include "app/engine/seat_endpoints.h"

#include "app/broker/json.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/engine.h"
#include "app/engine/wall_enforcer.h"

#include <algorithm>
#include <atomic>
#include <climits>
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
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace fs = std::filesystem;

namespace {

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

// Raises the soft open-file limit to the hard one and returns the soft limit in force (0 when it cannot be read). An
// unlimited hard limit (macOS under launchd) is never asked for as the soft one: setrlimit may take it while the
// kernel still holds the process to its own per-process maximum, so OPEN_MAX is asked for there.
std::uint64_t raise_open_file_limit() {
    struct rlimit rl{};
    if (::getrlimit(RLIMIT_NOFILE, &rl) != 0) return 0;
#if defined(OPEN_MAX)
    // An unlimited soft limit inherited from the parent is not one the kernel keeps to (it holds the process to its
    // own per-process maximum), and the reserve could not be judged against it: it is clamped to OPEN_MAX.
    if (rl.rlim_cur == RLIM_INFINITY) {
        struct rlimit clamp = rl;
        clamp.rlim_cur = static_cast<rlim_t>(OPEN_MAX);
        if (::setrlimit(RLIMIT_NOFILE, &clamp) == 0) return static_cast<std::uint64_t>(OPEN_MAX);
    }
#endif
    rlim_t target = rl.rlim_max;
#if defined(OPEN_MAX)
    if (target == RLIM_INFINITY) target = static_cast<rlim_t>(OPEN_MAX);
#endif
    if (target != RLIM_INFINITY && rl.rlim_cur < target) {
        struct rlimit want = rl;
        want.rlim_cur = target;
        if (::setrlimit(RLIMIT_NOFILE, &want) != 0) {
#if defined(OPEN_MAX)
            want.rlim_cur = static_cast<rlim_t>(OPEN_MAX);
            if (want.rlim_cur > rl.rlim_cur && want.rlim_cur < target) (void)::setrlimit(RLIMIT_NOFILE, &want);
#endif
        }
        if (::getrlimit(RLIMIT_NOFILE, &rl) != 0) return 0;
    }
    return static_cast<std::uint64_t>(rl.rlim_cur);
}

// Whether a listener paused for want of descriptors is still paused: never for more than kAcceptPauseMs from now,
// whatever the pause recorded, since the loop clock can step back.
bool accept_paused(std::uint64_t until_ms, std::uint64_t now_ms) {
    return now_ms < until_ms && until_ms - now_ms <= SeatEndpointManager::kAcceptPauseMs;
}

bool out_of_descriptors(int err) { return err == EMFILE || err == ENFILE || err == ENOBUFS || err == ENOMEM; }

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

// Decodes UTF-8 as Python decodes it with surrogatepass (json.loads on bytes): a surrogate encoded in three bytes is
// let through; false when the bytes are not UTF-8 (v1's json.loads fails, and the id is then null).
bool utf8_code_points(std::string_view s, std::vector<std::uint32_t>& out) {
    out.clear();
    std::size_t i = 0;
    const auto cont = [&](std::size_t k) { return k < s.size() && (static_cast<unsigned char>(s[k]) & 0xC0u) == 0x80u; };
    while (i < s.size()) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80u) {
            out.push_back(b0);
            ++i;
            continue;
        }
        std::size_t len = 0;
        std::uint32_t cp = 0;
        unsigned char lo = 0x80u, hi = 0xBFu;
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            len = 2;
            cp = b0 & 0x1Fu;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            len = 3;
            cp = b0 & 0x0Fu;
            if (b0 == 0xE0u) lo = 0xA0u;  // no overlong forms; 0xED keeps 0xA0..0xBF (surrogates, as surrogatepass)
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            len = 4;
            cp = b0 & 0x07u;
            if (b0 == 0xF0u) lo = 0x90u;
            if (b0 == 0xF4u) hi = 0x8Fu;
        } else {
            return false;
        }
        if (i + len > s.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        if (b1 < lo || b1 > hi) return false;
        for (std::size_t k = 1; k < len; ++k) {
            if (!cont(i + k)) return false;
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
        }
        out.push_back(cp);
        i += len;
    }
    return true;
}

// An id as v1 answers it: json.loads of the matched token, then json.dumps (ASCII only: every other character escaped
// as lowercase \uXXXX, a character past U+FFFF as its surrogate pair); "null" where json.loads fails.
std::string id_token_as_v1(std::string_view token) {
    if (token.empty()) return "null";
    if (token[0] != '"') {  // 1 to 18 digits, perhaps signed: no leading zero, and -0 is 0
        const bool neg = token[0] == '-';
        const std::string_view digits = token.substr(neg ? 1u : 0u);
        if (digits.size() > 1u && digits[0] == '0') return "null";
        if (digits == "0") return "0";
        return std::string(token);
    }
    std::vector<std::uint32_t> cps;
    if (!utf8_code_points(token, cps) || cps.size() < 2u) return "null";
    std::vector<std::uint32_t> text;
    const auto hex4 = [&](std::size_t at, std::uint32_t& v) {
        if (at + 4u > cps.size() - 1u) return false;
        v = 0;
        for (std::size_t k = 0; k < 4u; ++k) {
            const std::uint32_t c = cps[at + k];
            std::uint32_t d = 0;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10u;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10u;
            else return false;
            v = (v << 4) | d;
        }
        return true;
    };
    for (std::size_t i = 1; i + 1u < cps.size(); ++i) {
        const std::uint32_t c = cps[i];
        if (c < 0x20u) return "null";  // json.loads is strict: no raw control characters in a string
        if (c != '\\') {
            text.push_back(c);
            continue;
        }
        if (i + 2u > cps.size() - 1u) return "null";
        const std::uint32_t e = cps[++i];
        switch (e) {
            case '"': text.push_back('"'); break;
            case '\\': text.push_back('\\'); break;
            case '/': text.push_back('/'); break;
            case 'b': text.push_back(0x08u); break;
            case 'f': text.push_back(0x0Cu); break;
            case 'n': text.push_back(0x0Au); break;
            case 'r': text.push_back(0x0Du); break;
            case 't': text.push_back(0x09u); break;
            case 'u': {
                std::uint32_t v = 0;
                if (!hex4(i + 1u, v)) return "null";
                i += 4u;
                std::uint32_t lo = 0;
                if (v >= 0xD800u && v <= 0xDBFFu && i + 2u < cps.size() - 1u && cps[i + 1u] == '\\' &&
                    cps[i + 2u] == 'u' && hex4(i + 3u, lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                    v = 0x10000u + ((v - 0xD800u) << 10) + (lo - 0xDC00u);
                    i += 6u;
                }
                text.push_back(v);
                break;
            }
            default:
                return "null";
        }
    }
    static const char* const kHex = "0123456789abcdef";
    std::string out = "\"";
    const auto u_escape = [&](std::uint32_t v) {
        out += "\\u";
        for (int sh = 12; sh >= 0; sh -= 4) out.push_back(kHex[(v >> sh) & 0xFu]);
    };
    for (const std::uint32_t c : text) {
        switch (c) {
            case '"': out += "\\\""; continue;
            case '\\': out += "\\\\"; continue;
            case 0x0Au: out += "\\n"; continue;
            case 0x0Du: out += "\\r"; continue;
            case 0x09u: out += "\\t"; continue;
            case 0x08u: out += "\\b"; continue;
            case 0x0Cu: out += "\\f"; continue;
            default: break;
        }
        if (c >= 0x20u && c <= 0x7Eu) {
            out.push_back(static_cast<char>(c));
        } else if (c > 0xFFFFu) {
            const std::uint32_t v = c - 0x10000u;
            u_escape(0xD800u + (v >> 10));
            u_escape(0xDC00u + (v & 0x3FFu));
        } else {
            u_escape(c);
        }
    }
    out += "\"";
    return out;
}

// The JSON-RPC id at the head of a request nexus could not read whole, as v1.0.80's request_id() finds it
// (drivers/rpc/nexus_rpc/project_tools.py): the first "id" followed by a number of 1 to 18 digits or a string of at
// most 128 characters, as JSON text; "null" when there is none or it is not valid JSON (JSON-RPC allows null for a
// request whose id could not be read).
std::string request_id_json(std::string_view head) {
    const auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; };
    const auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
    const std::size_t n = head.size();
    for (std::size_t at = head.find("\"id\""); at != std::string_view::npos; at = head.find("\"id\"", at + 1)) {
        std::size_t p = at + 4;
        while (p < n && is_ws(head[p])) ++p;
        if (p >= n || head[p] != ':') continue;
        ++p;
        while (p < n && is_ws(head[p])) ++p;
        if (p >= n) continue;
        std::string_view token;
        if (head[p] == '-' || is_digit(head[p])) {
            std::size_t q = head[p] == '-' ? p + 1 : p;
            std::size_t digits = 0;
            while (q < n && digits < 18u && is_digit(head[q])) {
                ++q;
                ++digits;
            }
            if (digits == 0) continue;
            token = head.substr(p, q - p);
        } else if (head[p] == '"') {
            std::size_t q = p + 1;
            std::size_t units = 0;
            bool closed = false;
            while (q < n) {
                if (head[q] == '"') {
                    closed = true;
                    break;
                }
                if (units == 128u) break;
                if (head[q] == '\\') {
                    if (q + 1 >= n || head[q + 1] == '\n') break;
                    q += 2;
                } else {
                    ++q;
                }
                ++units;
            }
            if (!closed) continue;
            token = head.substr(p, q + 1 - p);
        } else {
            continue;
        }
        return id_token_as_v1(token);
    }
    return "null";
}

std::string rpc_error_line(const std::string& id_json, int code, const std::string& message) {
    broker::JsonValue err = broker::JsonValue::make_object();
    err.set("code", broker::JsonValue::make_int(code));
    err.set("message", broker::JsonValue::make_string(message));
    return R"({"jsonrpc":"2.0","id":)" + id_json + R"(,"error":)" + broker::dump_json(err) + "}\n";
}

// The refusal of a request passed over unread: past the line limit (v1's words and code), or at the endpoint's budget.
std::string refused_request_line(std::string_view head, bool over_budget, std::size_t line_limit,
                                 std::size_t budget) {
    if (over_budget) {
        return rpc_error_line(
            request_id_json(head), -32603,
            "The request was not run: nexus already holds the " + std::to_string(budget) +
                " bytes of requests and answers it keeps for this session's connections; send it again once "
                "earlier answers have been read.");
    }
    return rpc_error_line(request_id_json(head), -32600,
                          "The request is longer than the " + std::to_string(line_limit) +
                              " bytes nexus reads in one line, so it was not run; send a smaller one (write a large "
                              "file in parts, or from a file in your work directory).");
}

// The answer to an empty line, in v1's words: json.loads(b"\n") fails with "Expecting value: line 2 column 1 (char 1)"
// (char 2 for "\r\n"), and refuse() answers -32700 with it.
std::string empty_line_reply(std::size_t char_at) {
    return rpc_error_line("null", -32700,
                          "The request is not JSON (Expecting value: line 2 column 1 (char " + std::to_string(char_at) +
                              ")), so it was not run.");
}

// The error that stands in for an answer nexus cannot hold for its connection.
std::string answer_too_large_line(std::string_view answer, std::size_t conn_limit, std::size_t budget) {
    return rpc_error_line(request_id_json(answer.substr(0, 256u)), -32603,
                          "The answer is " + std::to_string(answer.size()) +
                              " bytes, more than nexus can hold for this connection now (at most " +
                              std::to_string(conn_limit) + " bytes of answers not yet read, and " +
                              std::to_string(budget) +
                              " for all of this session's connections), so it was not sent; ask for less at a time "
                              "(read a large result in parts, or have it written to a file in your work directory).");
}

// Drops consumed bytes from the front of a buffer (amortized) and gives back the memory of one that emptied, so a
// connection that once held a large answer does not keep its capacity: the budget counts bytes actually held.
void compact_buffer(std::string& buf, std::size_t& off) {
    if (off >= buf.size()) {
        if (buf.capacity() > kBufCompactThresholdBytes) {
            std::string().swap(buf);
        } else {
            buf.clear();
        }
        off = 0;
        return;
    }
    if (off >= kBufCompactThresholdBytes) {
        buf.erase(0, off);
        off = 0;
        if (buf.capacity() > 2u * buf.size() + kBufCompactThresholdBytes) buf.shrink_to_fit();
    }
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
#if !defined(_WIN32)
    if (!synthetic_only_) fd_soft_limit_ = raise_open_file_limit();
#endif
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

std::size_t SeatEndpointManager::endpoint_held_bytes(const std::string& session_id, bool is_child) const {
    const auto it = endpoints_.find(EndpointKey{session_id, is_child});
    if (it == endpoints_.end()) return 0u;
    std::size_t held = 0;
    for (const auto& cl : it->second.clients) {
        held += (cl.rx_buf.size() - cl.rx_off) + (cl.tx_buf.size() - cl.tx_off) + cl.skip_head.size();
    }
    return held;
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
    rec.virtual_conn_id = SeatEndpointManager::kSeatConnIdBase + (++next_conn_seq_);
    rec.virtual_tag = engine_.open_async_connection(rec.virtual_conn_id, is_child);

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
            // The backlog is derived from the one count limit (a harness and its children may all connect at once);
            // the kernel clamps it to its own maximum.
            if (::listen(lfd, static_cast<int>(kMaxClientsPerEndpoint)) != 0) {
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

bool SeatEndpointManager::wait_for_io(int timeout_ms, const std::vector<int>& loop_fds) {
    if (closed_ || synthetic_only_ || endpoints_.empty() || timeout_ms <= 0) return false;
#if !defined(_WIN32)
    {
        std::lock_guard<std::mutex> lock(deferred_inbox_->mu);
        if (!deferred_inbox_->items.empty()) return true;
    }
    std::vector<struct pollfd> pfds;
    const std::uint64_t poll_now_ms = engine_.engine_now_ms();
    for (const auto& [key, ep] : endpoints_) {
        (void)key;
        if (ep.listen_fd >= 0 && !accept_paused(ep.accept_paused_until_ms, poll_now_ms)) {
            pfds.push_back(pollfd{ep.listen_fd, POLLIN, 0});
        }
        if (ep.server_dial_fd >= 0) {
            pfds.push_back(pollfd{ep.server_dial_fd, POLLIN, 0});
        }
        const bool over_budget = ep.held_bytes >= endpoint_budget_bytes_;
        for (const auto& cl : ep.clients) {
            if (cl.fd < 0) continue;
            const std::size_t tx_pending = cl.tx_buf.size() > cl.tx_off ? (cl.tx_buf.size() - cl.tx_off) : 0u;
            const bool backpressured = tx_pending >= kTxBackpressureStopReadBytes;
            const bool held_at_budget = over_budget && tx_pending > kAtBudgetDispatchStopBytes;
            if (!cl.peer_err && !backpressured && !held_at_budget && cl.partial_from > cl.rx_off) {
                return true;  // complete lines buffered, ready to dispatch
            }
            const bool mid_line = cl.skipping || cl.rx_buf.size() > cl.partial_from;
            const bool want_read = !cl.peer_eof && !cl.peer_err && !backpressured &&
                                   (!over_budget || (mid_line && !held_at_budget));
            short ev = want_read ? POLLIN : 0;
            if (tx_pending > 0 && !cl.peer_err) ev |= POLLOUT;
            if (ev != 0) pfds.push_back(pollfd{cl.fd, ev, 0});
        }
    }
    for (const int fd : loop_fds) {
        if (fd >= 0) pfds.push_back(pollfd{fd, POLLIN, 0});
    }
    if (pfds.empty()) return false;
    const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout_ms);
    return rc > 0;
#else
    (void)loop_fds;
    return false;
#endif
}

std::size_t SeatEndpointManager::pump_nonblocking() {
    if (closed_ || endpoints_.empty()) return 0;
    std::size_t progressed = 0;

#if !defined(_WIN32)
    // Loop time since the last pass, counted toward a stalled reader: a long gap (a suspended process, a sleeping
    // laptop) is the loop's, not the peer's, so it counts at most kMaxCountedPumpGapMs.
    const std::uint64_t now_ms = engine_.engine_now_ms();
    std::uint64_t gap_ms = 0;
    if (pumped_once_ && now_ms > last_pump_ms_) {
        gap_ms = std::min<std::uint64_t>(now_ms - last_pump_ms_, kMaxCountedPumpGapMs);
    }
    last_pump_ms_ = now_ms;
    pumped_once_ = true;

    auto pending_tx = [](const ClientStream& cl) noexcept -> std::size_t {
        return cl.tx_buf.size() > cl.tx_off ? (cl.tx_buf.size() - cl.tx_off) : 0u;
    };
    auto pending_rx = [](const ClientStream& cl) noexcept -> std::size_t {
        return cl.rx_buf.size() > cl.rx_off ? (cl.rx_buf.size() - cl.rx_off) : 0u;
    };
    auto held = [&](const ClientStream& cl) noexcept -> std::size_t {
        return pending_rx(cl) + pending_tx(cl) + cl.skip_head.size();
    };
    auto compact_tx = [](ClientStream& cl) { compact_buffer(cl.tx_buf, cl.tx_off); };
    auto compact_rx = [](ClientStream& cl) {
        const std::size_t old_off = cl.rx_off;
        compact_buffer(cl.rx_buf, cl.rx_off);
        if (cl.rx_off == 0) {
            cl.partial_from = cl.partial_from >= old_off ? cl.partial_from - old_off : 0u;
            if (cl.partial_from > cl.rx_buf.size()) cl.partial_from = cl.rx_buf.size();
        }
    };
    // An error line nexus owes the peer (a refusal, or the stand-in for an answer too large) is always queued: it is
    // a few hundred bytes, one per request read, and reading stops while the peer is behind.
    auto queue_owed = [&](ClientStream& cl, const std::string& line) {
        compact_tx(cl);
        cl.tx_buf.append(line);
    };
    // Queues one answer, or that request's error when the answer does not fit the connection's kMaxClientTxBufBytes
    // or the endpoint's budget; `held_now` is the endpoint's held bytes at this moment, cl's own included.
    auto queue_answer = [&](ClientStream& cl, std::size_t held_now, std::string_view payload) {
        if (payload.empty()) return;
        const std::size_t add_nl = payload.back() != '\n' ? 1u : 0u;
        const std::size_t need = payload.size() + add_nl;
        const std::size_t conn_room = kMaxClientTxBufBytes - std::min(pending_tx(cl), kMaxClientTxBufBytes);
        const std::size_t ep_room = endpoint_budget_bytes_ - std::min(held_now, endpoint_budget_bytes_);
        if (need <= kAlwaysQueuedAnswerBytes || (need <= conn_room && need <= ep_room)) {
            compact_tx(cl);
            cl.tx_buf.append(payload.data(), payload.size());
            if (add_nl != 0u) cl.tx_buf.push_back('\n');
            return;
        }
        queue_owed(cl, answer_too_large_line(payload, kMaxClientTxBufBytes, endpoint_budget_bytes_));
    };
    // Starts passing over the unfinished line (past the line limit, or at the endpoint's budget): its head is kept
    // for the id and the rest of it is given back at once.
    auto begin_skip = [&](ClientStream& cl, bool over_budget) {
        const std::size_t len = cl.rx_buf.size() - cl.partial_from;
        cl.skip_head.assign(cl.rx_buf, cl.partial_from, std::min(len, kOversizeLineHeadBytes));
        cl.rx_buf.resize(cl.partial_from);
        if (cl.rx_buf.capacity() > 2u * cl.rx_buf.size() + kBufCompactThresholdBytes) cl.rx_buf.shrink_to_fit();
        cl.skipping = true;
        cl.skip_over_budget = over_budget;
    };
    auto finish_skip = [&](ClientStream& cl) {
        queue_owed(cl, refused_request_line(cl.skip_head, cl.skip_over_budget, kMaxSeatRpcLineBytes,
                                            endpoint_budget_bytes_));
        cl.skipping = false;
        cl.skip_over_budget = false;
        std::string().swap(cl.skip_head);
    };
    // Takes bytes read from the peer: complete lines are buffered for dispatch; while passing over a line, bytes up
    // to its newline are dropped and the line refused there; an unfinished line past the line limit starts a skip.
    auto ingest = [&](ClientStream& cl, const char* p, std::size_t n) {
        while (n > 0) {
            if (cl.skipping) {
                const void* nl = std::memchr(p, '\n', n);
                const std::size_t upto = nl == nullptr ? n : static_cast<std::size_t>(static_cast<const char*>(nl) - p);
                if (cl.skip_head.size() < kOversizeLineHeadBytes) {  // a head begun short is topped up, for the id
                    cl.skip_head.append(p, std::min(upto, kOversizeLineHeadBytes - cl.skip_head.size()));
                }
                if (nl == nullptr) return;
                const std::size_t used = upto + 1u;
                finish_skip(cl);
                p += used;
                n -= used;
                continue;
            }
            const std::size_t old_size = cl.rx_buf.size();
            cl.rx_buf.append(p, n);
            for (std::size_t i = cl.rx_buf.size(); i > old_size; --i) {  // the last newline among the new bytes
                if (cl.rx_buf[i - 1u] == '\n') {
                    cl.partial_from = i;
                    break;
                }
            }
            if (cl.rx_buf.size() - cl.partial_from > kMaxSeatRpcLineBytes) begin_skip(cl, /*over_budget=*/false);
            return;
        }
    };

    const int send_flags = MSG_DONTWAIT
#if defined(MSG_NOSIGNAL)
                           | MSG_NOSIGNAL
#endif
        ;

    // Returns the bytes the peer took.
    auto flush_tx = [&](ClientStream& cl) -> std::size_t {
        std::size_t sent = 0;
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
            sent += static_cast<std::size_t>(nw);
            ++progressed;
        }
        compact_tx(cl);
        return sent;
    };

    // 0. Count what every endpoint holds (its budget's measure) before anything is added.
    for (auto& [key, ep] : endpoints_) {
        (void)key;
        ep.held_bytes = 0;
        for (const auto& cl : ep.clients) ep.held_bytes += held(cl);
    }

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
                        const std::size_t before = held(cl);
                        queue_answer(cl, ep.held_bytes, payload);
                        ep.held_bytes += held(cl) - before;
                        ++progressed;
                    }
                }
            }
        }
    }

    for (auto& ep_entry : endpoints_) {
        EndpointRecord& ep = ep_entry.second;  // a reference, not a structured binding: the lambdas below capture it
        // 2a. Non-blocking accept on the Unix socket listener (shedding connections past kMaxClientsPerEndpoint).
        // A connection that would take one of the reserved descriptors is closed at once.
        auto past_reserve = [&](int fd) {
            return fd_soft_limit_ != 0 && static_cast<std::uint64_t>(fd) + fd_reserve_ >= fd_soft_limit_;
        };
        if (ep.listen_fd >= 0 && !accept_paused(ep.accept_paused_until_ms, now_ms)) {
            for (int budget = 0; budget < 16; ++budget) {
#if defined(__linux__)
                const int afd = ::accept4(ep.listen_fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
                const int afd = ::accept(ep.listen_fd, nullptr, nullptr);
#endif
                if (afd < 0) {
                    // Out of descriptors: the connection stays queued and the listener readable, so it is not
                    // polled for a while rather than spun on.
                    if (out_of_descriptors(errno)) ep.accept_paused_until_ms = now_ms + kAcceptPauseMs;
                    break;
                }
#if defined(__linux__)
                apply_nosigpipe(afd);
                if (ep.clients.size() >= kMaxClientsPerEndpoint || past_reserve(afd) || !verify_same_uid_peer(afd)) {
                    ::close(afd);
                    ++progressed;
                    continue;
                }
#else
                if (ep.clients.size() >= kMaxClientsPerEndpoint || past_reserve(afd) || !verify_same_uid_peer(afd) ||
                    !set_nonblock_cloexec(afd)) {
                    ::close(afd);
                    ++progressed;
                    continue;
                }
#endif
                ClientStream cl;
                cl.fd = afd;
                cl.conn_id = SeatEndpointManager::kSeatConnIdBase + (++next_conn_seq_);
                // is_child is which endpoint socket accepted this connection, not the payload.
                cl.tag = engine_.open_async_connection(cl.conn_id, ep.is_child);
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
                    (msg.msg_flags & MSG_CTRUNC) != 0 || past_reserve(fds[0]) || !verify_unix_stream_fd(fds[0]) ||
                    !set_nonblock_cloexec(fds[0])) {
                    for (int bad : fds) ::close(bad);
                    ++progressed;
                    continue;
                }
                ClientStream cl;
                cl.fd = fds[0];
                cl.conn_id = SeatEndpointManager::kSeatConnIdBase + (++next_conn_seq_);
                // is_child is which endpoint socket accepted this connection, not the payload.
                cl.tag = engine_.open_async_connection(cl.conn_id, ep.is_child);
                ep.clients.push_back(std::move(cl));
                ++progressed;
            }
        }
#endif

        // 3. Non-blocking drain, bounded read, O(N) offset line dispatch, and write on each accepted client stream.
        for (std::size_t ci = 0; ci < ep.clients.size();) {
            ClientStream& cl = ep.clients[ci];
            // While this connection is served, ep.held_bytes counts the others; ep_held() is the endpoint's total.
            ep.held_bytes -= std::min(ep.held_bytes, held(cl));
            auto ep_held = [&]() -> std::size_t { return ep.held_bytes + held(cl); };

            // Drain any pending tx_buf bytes first so a peer that drained its socket lifts backpressure immediately.
            std::size_t taken = flush_tx(cl);

            compact_rx(cl);
            char rbuf[16384];
            for (int rbudget = 0; rbudget < 16 && !cl.peer_eof && !cl.peer_err; ++rbudget) {
                if (pending_tx(cl) >= kTxBackpressureStopReadBytes) break;  // the peer is behind: read it later
                const bool mid_line = cl.skipping || cl.rx_buf.size() > cl.partial_from;
                if (!mid_line && cl.partial_from > cl.rx_off && pending_rx(cl) >= kMaxSeatRpcLineBytes) {
                    // Complete lines are already buffered awaiting per-pump slicing; hold further reads in kernel.
                    break;
                }
                // Backpressure at the budget: a new request waits in the kernel. An unfinished one cannot wait (its
                // writer is blocked on it), so it is read on, and passed over and refused if more of it comes.
                // ...unless its connection is behind: each refusal is an error line owed, so it waits for its peer
                // to read, or for the stalled-reader close.
                if (ep_held() >= endpoint_budget_bytes_ &&
                    (!mid_line || pending_tx(cl) > kAtBudgetDispatchStopBytes)) {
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
                    // As v1 (next_line): a last line with no newline is still a request, and one passed over is refused.
                    if (cl.skipping) {
                        finish_skip(cl);
                    } else if (cl.rx_buf.size() > cl.partial_from) {
                        cl.rx_buf.push_back('\n');
                        cl.partial_from = cl.rx_buf.size();
                    }
                    break;
                }
                if (!cl.skipping && cl.rx_buf.size() > cl.partial_from && ep_held() >= endpoint_budget_bytes_) {
                    begin_skip(cl, /*over_budget=*/true);
                }
                ingest(cl, rbuf, static_cast<std::size_t>(nr));
                ++progressed;
            }

            std::size_t scan_off = cl.rx_off;
            std::size_t dispatched_lines = 0;
            while (!cl.peer_err && dispatched_lines < kMaxLinesPerClientPump &&
                   pending_tx(cl) < kTxBackpressureStopReadBytes && scan_off < cl.partial_from &&
                   !(ep_held() >= endpoint_budget_bytes_ && pending_tx(cl) > kAtBudgetDispatchStopBytes)) {
                const std::size_t nl = cl.rx_buf.find('\n', scan_off);
                if (nl == std::string::npos || nl >= cl.partial_from) break;
                std::size_t line_end = nl;
                if (line_end > scan_off && cl.rx_buf[line_end - 1] == '\r') {
                    --line_end;
                }
                const std::size_t line_len = line_end - scan_off;
                if (line_len == 0) {
                    // As v1: json.loads of a bare newline (or "\r\n") fails, and it is answered -32700, id null.
                    const std::size_t at = nl - scan_off + 1u;
                    scan_off = nl + 1;
                    ++dispatched_lines;
                    ++progressed;
                    queue_owed(cl, empty_line_reply(at));
                    continue;
                }
                const std::string_view line(cl.rx_buf.data() + scan_off, line_len);
                const std::size_t measured = nl - scan_off;  // as v1 counts it: a \r before the newline included
                scan_off = nl + 1;
                ++dispatched_lines;
                ++progressed;
                if (measured > kMaxSeatRpcLineBytes) {
                    // A line finished in the same read that took it past the limit: refused as one passed over.
                    queue_owed(cl, refused_request_line(line.substr(0, kOversizeLineHeadBytes), false,
                                                        kMaxSeatRpcLineBytes, endpoint_budget_bytes_));
                    continue;
                }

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
                queue_answer(cl, ep_held(), immediate);
            }
            cl.rx_off = scan_off;
            compact_rx(cl);

            taken += flush_tx(cl);

            // A peer that takes none of its waiting answers for kStalledReaderMs of loop time has stopped reading.
            if (pending_tx(cl) > 0u && taken == 0u && !cl.peer_err) {
                cl.stall_ms += gap_ms;
                if (cl.stall_ms >= kStalledReaderMs) cl.peer_err = true;
            } else {
                cl.stall_ms = 0;
            }

            const bool no_buffered_lines = cl.partial_from <= cl.rx_off;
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
                ep.held_bytes += held(cl);
                ++ci;
            }
        }
    }
#endif
    return progressed;
}

}  // namespace nexus::app::engine
