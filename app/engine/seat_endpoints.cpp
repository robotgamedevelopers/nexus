#include "app/engine/seat_endpoints.h"

#include "app/broker/json.h"
#include "app/drivers/startup_text.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/engine.h"
#include "app/engine/wall_enforcer.h"

#include <cstdio>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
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
#include <time.h>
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

// A socket's close then resets it at once, whatever linger its opener chose. Never waits.
void take_linger_off(int fd) noexcept {
    struct linger none{1, 0};
    (void)::setsockopt(fd, SOL_SOCKET, SO_LINGER, &none, sizeof(none));
}

// A non-blocking read that takes any descriptors sent with the bytes into `fds`, close-on-exec, for the caller to hand on.
// Read without room for them, the kernel would drop them itself, in this thread, with their linger (and macOS would
// leave them open here, unnamed). `cut`: more came than there is room for, which neither system lets one message carry.
ssize_t recv_with_fds(int fd, char* buf, std::size_t cap, std::vector<int>& fds, bool* cut) {
    constexpr std::size_t kMaxPassed = 512u;  // Linux carries at most 253 in a message, macOS 512
    union {
        struct cmsghdr align;
        char bytes[CMSG_SPACE(sizeof(int) * kMaxPassed)];
    } ctrl;
    struct iovec io{buf, cap};
    struct msghdr msg{};
    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl.bytes;
    msg.msg_controllen = sizeof(ctrl.bytes);
    int flags = MSG_DONTWAIT;
#if defined(MSG_CMSG_CLOEXEC)
    flags |= MSG_CMSG_CLOEXEC;
#endif
    const ssize_t n = ::recvmsg(fd, &msg, flags);
    if (n < 0) return n;
    if (cut != nullptr) *cut = (msg.msg_flags & MSG_CTRUNC) != 0;
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c != nullptr; c = CMSG_NXTHDR(&msg, c)) {
#if defined(__linux__)
        // A seat may ask for its writer's pidfd on the socket it passed (SO_PASSPIDFD, Linux 6.5): one comes with each
        // read, and is ours to close. Closing a pidfd never waits.
        constexpr int kScmPidfd = 0x04;
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == kScmPidfd && c->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int pidfd = -1;
            std::memcpy(&pidfd, CMSG_DATA(c), sizeof(int));
            if (pidfd >= 0) ::close(pidfd);
            continue;
        }
#endif
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS || c->cmsg_len < CMSG_LEN(sizeof(int))) continue;
        const std::size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        const auto* raw = reinterpret_cast<const unsigned char*>(CMSG_DATA(c));
        for (std::size_t k = 0; k < count; ++k) {
            int passed = -1;
            std::memcpy(&passed, raw + k * sizeof(int), sizeof(int));
            if (passed < 0) continue;
            // It is open until its lane has closed it, and a harness started meanwhile must not get a copy.
            (void)::fcntl(passed, F_SETFD, FD_CLOEXEC);
            fds.push_back(passed);
        }
    }
    return n;
}

// On the AI's lane only. Closes a seat's own socket. What was queued in it is taken out first, on the engine loop
// (take_queued): not here, where another AI's harness could be started between a descriptor's coming and its close-on-exec
// mark.
void close_own_fd(int fd) noexcept {
    (void)::shutdown(fd, SHUT_RDWR);
    ::close(fd);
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

// The time this thread has worked: what other programs take of a full machine is not in it.
std::chrono::nanoseconds thread_time() noexcept {
    struct timespec t{};
    (void)::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return std::chrono::seconds(t.tv_sec) + std::chrono::nanoseconds(t.tv_nsec);
}

// Takes the descriptors still queued in a Unix socket that is about to be closed, in the connections waiting at a listener,
// and in the sockets among them, to any depth, into `out`, each with its linger taken off: closing `fd`, or the end of this
// process, then waits for none of them (macOS has a process wait for its sockets' linger before it is gone). On the engine
// loop, as every read of a descriptor is. Never waits, and stops at `most`, when this thread has worked for `left`, and when only
// the descriptors this process keeps back are free (`room`, asked before each is taken): what is left then goes with the
// socket, as its opener left it.
void take_queued(int fd, std::size_t most, std::chrono::nanoseconds& left, const std::function<bool()>& room,
                 std::vector<int>& out) {
    const auto from = thread_time();
    const auto spent = [&] {
        return out.size() >= most || thread_time() - from >= left || !room();
    };
    std::vector<int> open{fd};
    std::vector<char> buf(65536u);
    while (!open.empty() && !spent()) {
        const int at = open.back();
        open.pop_back();
        struct sockaddr_storage name{};
        socklen_t len = sizeof(name);
        if (::getsockname(at, reinterpret_cast<struct sockaddr*>(&name), &len) != 0 || name.ss_family != AF_UNIX) continue;
        if (!set_nonblock_cloexec(at)) continue;
        std::size_t had = out.size();
        while (!spent()) {
            const int waiting = ::accept(at, nullptr, nullptr);
            if (waiting < 0) break;
            (void)::fcntl(waiting, F_SETFD, FD_CLOEXEC);
            out.push_back(waiting);
        }
        int type = SOCK_STREAM;
        socklen_t type_len = sizeof(type);
        (void)::getsockopt(at, SOL_SOCKET, SO_TYPE, &type, &type_len);
        std::size_t empty = 0;
        while (!spent()) {
            const std::size_t before = out.size();
            const ssize_t n = recv_with_fds(at, buf.data(), buf.size(), out, nullptr);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) break;
            if (n > 0 || out.size() > before) continue;
            // Nothing: the end of a stream; elsewhere an empty message, with more behind it. At the end of a SOCK_SEQPACKET
            // too it is all that ever comes: more in a row than its buffer holds is that end.
            if (type == SOCK_STREAM || (type == SOCK_SEQPACKET && ++empty > 4096u)) break;
        }
        for (; had < out.size(); ++had) {
            take_linger_off(out[had]);
            open.push_back(out[had]);
        }
    }
    left -= std::min(left, thread_time() - from);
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

// The answer to a line that is not UTF-8, as v1 answers it (project_tools.py:1026-1028: json.loads decodes the line
// first, and its error is one more line that is not JSON); empty for a line that is. What a seat sends reaches other
// AIs' answers and the store, so nothing past here meets a broken byte.
std::string bad_utf8_reply(std::string_view line) {
    for (std::size_t i = 0; i < line.size();) {
        const auto lead = static_cast<unsigned char>(line[i]);
        const std::size_t len = lead < 0x80 ? 1 : lead < 0xC2 ? 0 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : lead < 0xF5 ? 4 : 0;
        std::size_t n = 1;
        for (; n < len && i + n < line.size(); ++n) {
            const auto c = static_cast<unsigned char>(line[i + n]);
            // The second byte's range leaves out overlong forms, surrogates and what is past U+10FFFF.
            const unsigned low = n > 1 ? 0x80 : lead == 0xE0 ? 0xA0 : lead == 0xF0 ? 0x90 : 0x80;
            const unsigned high = n > 1 ? 0xBF : lead == 0xED ? 0x9F : lead == 0xF4 ? 0x8F : 0xBF;
            if (c < low || c > high) break;
        }
        if (len != 0 && n == len) {
            i += len;
            continue;
        }
        char byte[8];
        std::snprintf(byte, sizeof byte, "0x%02x", lead);
        const char* why = len == 0 ? "invalid start byte" : i + n >= line.size() ? "unexpected end of data"
                                                                                 : "invalid continuation byte";
        return rpc_error_line(request_id_json(line.substr(0, SeatEndpointManager::kOversizeLineHeadBytes)), -32700,
                              std::string("The request is not JSON ('utf-8' codec can't decode byte ") + byte +
                                  " in position " + std::to_string(i) + ": " + why + "), so it was not run.");
    }
    return {};
}

// The error that stands in for an answer nexus cannot hold for its connection.
std::string answer_too_large_line(std::string_view answer, std::size_t conn_limit) {
    return rpc_error_line(request_id_json(answer.substr(0, 256u)), -32603,
                          "The answer is " + std::to_string(answer.size()) +
                              " bytes, and nexus already holds " + std::to_string(conn_limit) +
                              " bytes or more of earlier answers this connection has not read, so it was not sent; read "
                              "those, then ask again, or ask for less at a time "
                              "(read a large result in parts, or have it written to a file in your work directory).");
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
    return it == endpoints_.end() ? 0u : it->second.streams.size();
}

std::size_t SeatEndpointManager::pending_client_tx_bytes(const std::string& session_id,
                                                         bool is_child,
                                                         std::size_t client_index) const {
    const auto it = endpoints_.find(EndpointKey{session_id, is_child});
    if (it == endpoints_.end() || client_index >= it->second.streams.size()) return 0u;
    return it->second.streams.at(client_index).pending_tx();
}

std::size_t SeatEndpointManager::endpoint_held_bytes(const std::string& session_id, bool is_child) const {
    const auto it = endpoints_.find(EndpointKey{session_id, is_child});
    return it == endpoints_.end() ? 0u : it->second.streams.held();
}

void SeatEndpointManager::set_endpoint_memory_budget_for_test(std::size_t bytes) noexcept {
    endpoint_budget_bytes_ = bytes;
    for (auto& kv : endpoints_) kv.second.streams.set_budget(bytes);
}

SeatStreamLimits SeatEndpointManager::stream_limits() const noexcept {
    SeatStreamLimits l;
    l.line_limit = kMaxSeatRpcLineBytes;
    l.head_bytes = kOversizeLineHeadBytes;
    l.stop_read_tx = kTxBackpressureStopReadBytes;
    l.conn_tx_cap = kMaxClientTxBufBytes;
    l.budget = endpoint_budget_bytes_;
    l.read_chunk = 16384u;
    l.compact_at = kBufCompactThresholdBytes;
    l.stall_ms = kStalledReaderMs;
    l.max_gap_ms = kMaxCountedPumpGapMs;
    l.reads_per_pump = 16u;
    l.lines_per_pump = kMaxLinesPerClientPump;
    l.always_queued_answer = kAlwaysQueuedAnswerBytes;
    l.at_budget_dispatch_stop = kAtBudgetDispatchStopBytes;
    l.eof_wait_ms = kEndOfStreamWaitMs;
    return l;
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
#if !defined(_WIN32)
    auto& lane = closers_[cfg.ai_name];  // outlives the endpoint: what an ended one left waits with the AI's next
    if (!lane) lane = std::make_shared<SeatCloser>();
    lane->start();  // closes whose thread the system refused earlier are tried again
    // Four endpoints' worth: one full endpoint released a moment ago is still closing, and is no reason to refuse.
    if (lane->own() >= 4u * kMaxClientsPerEndpoint) {
        engine_.revoke_seat_credential(credential);
        return drivers::Status::refused(cfg.ai_name + "'s last connections are still being closed: a socket it passed keeps the "
                                        "close waiting. Start it again once they are.");
    }
    rec.closer = lane;
#endif
    rec.session_id = cfg.session_id;
    rec.is_child = is_child;
    rec.credential = credential;
    rec.config_dir = ep_dir.string();
    rec.claude_config_path = claude_cfg.string();
    rec.virtual_conn_id = kSeatConnIdBase + (++next_conn_seq_);
    rec.virtual_tag = engine_.open_async_connection(rec.virtual_conn_id, is_child);
    (void)engine_.bind_async_connection_session(rec.virtual_tag, rec.ai_name, rec.session_id);
    rec.streams = SeatStreams(stream_limits());

    auto fail_and_cleanup = [&](const std::string& why) -> drivers::Status {
        close_endpoint_record(rec);
        return drivers::Status::failed(why);
    };

    std::optional<int> child_dial_fd;
    std::string bridge_bin;

    if (synthetic_only_) {
        if (force_synthetic_dial_fd_ && (!admin || drivers::uses_project_shell(cfg.harness))) {
            child_dial_fd = is_child ? 43 : 42;
            bridge_bin = "nexus-sandbox";
        } else {
            rec.socket_path = (ep_dir / "mcp.sock").string();
        }
    } else {
#if !defined(_WIN32)
#if defined(__linux__)
        const bool use_linux_dial =
            (!admin || drivers::uses_project_shell(cfg.harness)) && wall_enforcer_ != nullptr;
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
#if !defined(_WIN32)
    take_left_ = std::chrono::milliseconds(kMaxTakeAtCloseMs);
#endif
    if (!ep.credential.empty()) {
        engine_.revoke_seat_credential(ep.credential);
        ep.credential.clear();
    }
    if (ep.virtual_conn_id != 0) {
        engine_.on_async_connection_closed(ep.virtual_conn_id);
        ep.virtual_conn_id = 0;
    }
#if !defined(_WIN32)
    while (!ep.streams.empty()) {
        SeatStream gone = ep.streams.remove(ep.streams.size() - 1u);
        close_stream(ep, gone);
    }
    if (ep.listen_fd >= 0) {
        hand_own(ep, ep.listen_fd);  // with the connections still waiting in it
        ep.listen_fd = -1;
    }
    if (ep.server_dial_fd >= 0) {
        hand_own(ep, ep.server_dial_fd);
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
    if (pumping_) {
        // Its credential dies now; the record stays where the running pass holds it until the pass ends.
        engine_.revoke_seat_credential(it->second.credential);
        it->second.credential.clear();
        it->second.released = true;
        set_aside_.push_back(endpoints_.extract(it));
        return;
    }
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

// The endpoint's sockets, its engine and its later answers, as SeatStreams' host.
class SeatEndpointManager::SocketHost final : public SeatStreamHost {
public:
    SocketHost(SeatEndpointManager& m, EndpointRecord& ep) : m_(m), ep_(ep) {}

    long recv(const SeatStream& s, char* buf, std::size_t cap) override {
#if !defined(_WIN32)
        for (;;) {
            bool cut = false;
            // One it passed is still being closed: nothing more is taken from this AI till it is.
            // Nor while the server has no descriptor for what may come with it, or this AI has many still to be closed.
            // A client that has gone is still seen: closing its connection is what gives descriptors back. What it left
            // unread is waited for while only its own closes hold it up, and dropped when there is no descriptor to spare.
            if (!m_.may_read(ep_)) return at_end(s) || (!m_.has_room() && gone(s)) ? 0 : kWouldBlock;
            std::vector<int> passed;
            const ssize_t n = recv_with_fds(s.fd, buf, cap, passed, &cut);
            m_.hand_passed(ep_, passed);
            if (n >= 0 && cut) return kError;  // no harness sends descriptors with its requests
            if (n >= 0) return static_cast<long>(n);
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return kWouldBlock;
            return kError;
        }
#else
        (void)s;
        (void)buf;
        (void)cap;
        return kError;
#endif
    }

    bool at_end(const SeatStream& s) override {
#if !defined(_WIN32)
        char c = 0;
        for (;;) {
            const ssize_t n = ::recv(s.fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
            if (n < 0 && errno == EINTR) continue;
            return n == 0;
        }
#else
        (void)s;
        return false;
#endif
    }

    // A send of nothing fails once the peer has closed the connection, and only then: one that has only shut its
    // writing side can still be sent to.
    bool gone(const SeatStream& s) override { return send(s, "", 0) == kError; }

    // In small pieces: Linux gives back a Unix socket's room only when a whole send has been read, so with large ones
    // a peer that reads slowly would look like one that has stopped.
    static constexpr std::size_t kSendPiece = 4096u;
    long send(const SeatStream& s, const char* buf, std::size_t len) override {
#if !defined(_WIN32)
        const int flags = MSG_DONTWAIT
#if defined(MSG_NOSIGNAL)
                          | MSG_NOSIGNAL
#endif
            ;
        for (;;) {
            const ssize_t n = ::send(s.fd, buf, std::min(len, kSendPiece), flags);
            if (n >= 0) return static_cast<long>(n);
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return kError;
        }
#else
        (void)s;
        (void)buf;
        (void)len;
        return kError;
#endif
    }

    std::string dispatch(const SeatStream& s, std::string_view line, bool& answer_later) override {
        // The call is open while the engine holds its reply callback after it returns: until it answers through it
        // (the answer goes to the inbox), or drops it (an empty item closes the call). An answer given before it
        // returns is not an open call.
        if (ep_.released) return {};
        if (std::string bad = bad_utf8_reply(line); !bad.empty()) return bad;
        struct Pending {
            Pending(std::shared_ptr<DeferredQueue> q, std::uint64_t c, std::size_t n) : inbox(std::move(q)), cid(c), bytes(n) {}
            ~Pending() { finish({}); }
            Pending(const Pending&) = delete;
            Pending& operator=(const Pending&) = delete;
            void finish(std::string payload) {
                if (done.exchange(true)) return;
                const bool closes = counted.load();
                if (payload.empty() && !closes) return;
                std::lock_guard<std::mutex> lock(inbox->mu);
                inbox->items.push_back(DeferredItem{cid, std::move(payload), closes, bytes});
            }
            std::shared_ptr<DeferredQueue> inbox;
            std::uint64_t cid = 0;
            std::size_t bytes = 0;
            std::atomic<bool> done{false};
            std::atomic<bool> counted{false};
        };
        auto pending = std::make_shared<Pending>(m_.deferred_inbox_, s.id, line.size());
        std::string immediate = m_.engine_.handle_driver_rpc_async(
            ep_.credential, line, AsyncConnectionTag{s.id, s.generation},
            [pending](std::string deferred) { pending->finish(std::move(deferred)); },
            /*mcp_only=*/true);
        // Still held, and not yet answered: an open call. (Replies come on this loop thread, so none can slip in.)
        if (pending.use_count() > 1 && !pending->done.load()) {
            pending->counted.store(true);
            answer_later = true;
        }
        return immediate;
    }

    std::string empty_line(std::size_t char_at) override { return empty_line_reply(char_at); }

    std::string refusal_line(std::string_view head, bool over_budget) override {
        return refused_request_line(head, over_budget, kMaxSeatRpcLineBytes, ep_.streams.limits().budget);
    }

    std::string too_large_line(std::string_view answer) override {
        return answer_too_large_line(answer, kMaxClientTxBufBytes);
    }

private:
    SeatEndpointManager& m_;
    EndpointRecord& ep_;
};

std::size_t SeatEndpointManager::passed_closing(const std::string& session_id, bool is_child) const {
    const auto it = endpoints_.find(EndpointKey{session_id, is_child});
#if !defined(_WIN32)
    return it == endpoints_.end() ? 0u : it->second.closer->passed();
#else
    (void)it;
    return 0u;
#endif
}

bool SeatEndpointManager::has_room() const {
#if !defined(_WIN32)
    if (fd_soft_limit_ == 0) return true;
    const int lowest = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (lowest < 0) return false;
    ::close(lowest);
    return !past_reserve(lowest);
#else
    return true;
#endif
}

void SeatEndpointManager::hand_own(EndpointRecord& ep, int fd) {
#if !defined(_WIN32)
    std::vector<int> queued;
    take_queued(fd, may_take(ep), take_left_, [this] { return has_room(); }, queued);
    for (const int k : queued) ep.closer->hand(SeatCloser::Kind::own, [k] { ::close(k); });
    ep.closer->hand(SeatCloser::Kind::own, [fd] { close_own_fd(fd); });
#else
    (void)ep;
    (void)fd;
#endif
}

void SeatEndpointManager::hand_passed(EndpointRecord& ep, const std::vector<int>& fds) {
#if !defined(_WIN32)
    for (const int fd : fds) {
        take_linger_off(fd);
        std::vector<int> queued;
        take_queued(fd, may_take(ep), take_left_, [this] { return has_room(); }, queued);
        for (const int k : queued) ep.closer->hand(SeatCloser::Kind::own, [k] { ::close(k); });
        ep.closer->hand(SeatCloser::Kind::passed, [fd] { ::close(fd); });
    }
#else
    (void)ep;
    (void)fds;
#endif
}

void SeatEndpointManager::close_stream(EndpointRecord& ep, SeatStream& s) {
    if (s.id != 0) {
        engine_.on_async_connection_closed(s.id);
    }
#if !defined(_WIN32)
    if (s.fd >= 0) {
        hand_own(ep, s.fd);
        s.fd = -1;
    }
#endif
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
        const bool accepts = may_accept(ep);
        if (accepts && ep.listen_fd >= 0 && !accept_paused(ep.accept_paused_until_ms, poll_now_ms)) {
            pfds.push_back(pollfd{ep.listen_fd, POLLIN, 0});
        }
        if (accepts && ep.server_dial_fd >= 0) {
            pfds.push_back(pollfd{ep.server_dial_fd, POLLIN, 0});
        }
        const bool reads = may_read(ep);
        for (std::size_t i = 0; i < ep.streams.size(); ++i) {
            const SeatStream& s = ep.streams.at(i);
            if (s.fd < 0) continue;
            if (ep.streams.can_dispatch(i)) return true;  // complete lines buffered, ready to run
            short ev = reads && ep.streams.wants_read(i) ? POLLIN : 0;
            if (s.pending_tx() > 0 && s.err == SeatStream::Closed::no) ev |= POLLOUT;
            if (ev != 0) pfds.push_back(pollfd{s.fd, ev, 0});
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
    if (closed_ || pumping_ || endpoints_.empty()) return 0;
    pumping_ = true;
    struct PassEnd {
        SeatEndpointManager& m;
        ~PassEnd() {
            m.pumping_ = false;
            for (auto& node : m.set_aside_) m.close_endpoint_record(node.mapped());
            m.set_aside_.clear();
        }
    } pass_end{*this};
    return pump_pass();
}

std::size_t SeatEndpointManager::pump_pass() {
    std::size_t progressed = 0;

#if !defined(_WIN32)
    // Loop time since the last pass, counted toward a stalled reader (SeatStreams::tick counts at most
    // kMaxCountedPumpGapMs of it: a long gap is a suspended process or a sleeping laptop, not the peer).
    const std::uint64_t now_ms = engine_.engine_now_ms();
    std::uint64_t gap_ms = 0;
    if (pumped_once_ && now_ms > last_pump_ms_) gap_ms = now_ms - last_pump_ms_;
    last_pump_ms_ = now_ms;
    pumped_once_ = true;

    // 1. Route the answers that came later to their connections.
    {
        std::deque<DeferredItem> ready;
        {
            std::lock_guard<std::mutex> lock(deferred_inbox_->mu);
            ready.swap(deferred_inbox_->items);
        }
        for (auto& item : ready) {
            for (auto& kv : endpoints_) {
                if (kv.second.streams.find(item.conn_id) == nullptr) continue;
                SocketHost host(*this, kv.second);
                kv.second.streams.answer(host, item.conn_id, item.payload, item.closes_call, item.request_bytes);
                ++progressed;
                break;
            }
        }
    }

    SeatPassBudget budget;
    budget.left = kMaxRequestsPerPass * SeatPassBudget::kRequest;
    budget.out_of_time = [this, now_ms]() {
        const std::uint64_t at = engine_.engine_now_ms();
        return at > now_ms && at - now_ms >= kMaxPassMs;
    };
    // By key, from where the last pass ran out: a request may release or add an endpoint.
    std::vector<EndpointKey> keys;
    keys.reserve(endpoints_.size());
    for (auto it = endpoints_.lower_bound(pass_from_); it != endpoints_.end(); ++it) keys.push_back(it->first);
    for (auto it = endpoints_.begin(); it != endpoints_.end() && it->first < pass_from_; ++it) keys.push_back(it->first);
    for (std::size_t at = 0; at < keys.size(); ++at) {
        const auto ep_at = endpoints_.find(keys[at]);
        if (ep_at == endpoints_.end()) continue;
        EndpointRecord& ep = ep_at->second;
        const bool had_budget = !budget.spent();
        auto adopt = [&](int fd) {
            const std::uint64_t conn_id = kSeatConnIdBase + (++next_conn_seq_);
            // is_child is which endpoint socket accepted this connection, not the payload.
            const AsyncConnectionTag tag = engine_.open_async_connection(conn_id, ep.is_child);
            // And whose tab it is: what a walled run for this call reads, so an AI with several tabs open gets this one's
            // roots (an unbound connection of such an AI is refused).
            (void)engine_.bind_async_connection_session(tag, ep.ai_name, ep.session_id);
            ep.streams.add(conn_id, fd, tag.generation);
            ++progressed;
        };
        // A connection that would take one of the reserved descriptors is closed at once.
        ep.closer->start();
        take_left_ = std::chrono::milliseconds(kMaxPassMs);
        // 2a. Non-blocking accept on the Unix socket listener (shedding connections past kMaxClientsPerEndpoint).
        if (ep.listen_fd >= 0 && may_accept(ep) && !accept_paused(ep.accept_paused_until_ms, now_ms)) {
            for (int budget = 0; budget < 16 && may_accept(ep); ++budget) {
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
                if (ep.streams.size() >= kMaxClientsPerEndpoint || past_reserve(afd, fd_accept_more_) || !verify_same_uid_peer(afd)) {
                    hand_own(ep, afd);
                    ++progressed;
                    continue;
                }
#else
                if (ep.streams.size() >= kMaxClientsPerEndpoint || past_reserve(afd, fd_accept_more_) || !verify_same_uid_peer(afd) ||
                    !set_nonblock_cloexec(afd)) {
                    hand_own(ep, afd);
                    ++progressed;
                    continue;
                }
#endif
                adopt(afd);
            }
        }

        // 2b. Non-blocking SCM_RIGHTS accept on Linux dial_fd socketpair.
#if defined(__linux__)
        if (ep.server_dial_fd >= 0) {
            for (int budget = 0; budget < 16 && may_accept(ep); ++budget) {
                char byte = 0;
                std::vector<int> fds;
                bool cut = false;
                const ssize_t nr = recv_with_fds(ep.server_dial_fd, &byte, 1, fds, &cut);
                if (nr < 0 && errno == EINTR) continue;
                if (nr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
                if (nr <= 0) {
                    // Nobody can dial any more (as v1's dial.py): left open, its end of stream would wake every poll.
                    hand_own(ep, ep.server_dial_fd);
                    ep.server_dial_fd = -1;
                    break;
                }
                if (ep.streams.size() >= kMaxClientsPerEndpoint || fds.size() != 1 ||
                    cut || past_reserve(fds[0], fd_accept_more_) || !verify_unix_stream_fd(fds[0]) ||
                    !set_nonblock_cloexec(fds[0])) {
                    hand_passed(ep, fds);
                    ++progressed;
                    continue;
                }
                adopt(fds[0]);
            }
        }
#endif

        // 3. Every connection: flushed, read, its ready requests run, flushed, ticked; closed when done.
        SocketHost host(*this, ep);
        std::vector<SeatStream> closed;
        progressed += ep.streams.pump(host, gap_ms, budget, closed);
        for (auto& gone : closed) close_stream(ep, gone);
        // The harness's own, its sub-agents' or its batch's: v1 counts them all as one (tool_link.py opened, closed).
        if (!closed.empty() && !ep.released && active_client_count(ep.session_id, false) == 0 && active_client_count(ep.session_id, true) == 0) {
            const bool stalled = closed.back().err == SeatStream::Closed::stalled;
            engine_.drivers().tools_connection_ended(
                ep.session_id, stalled ? "the harness stopped reading its answers" : "the harness closed its end of it", stalled);
        }
        if (had_budget && budget.spent()) pass_from_ = keys[(at + 1u) % keys.size()];
    }
#endif
    return progressed;
}

}  // namespace nexus::app::engine
