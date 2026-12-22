// Claude's sign-in on a descriptor (claude_token.h).
#include "app/engine/claude_token.h"

#include "app/migration/handover.h"

#include <algorithm>
#include <cerrno>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

bool is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

#if !defined(_WIN32)
// Writes all of `bytes` to a non-blocking descriptor, or says why not. EINTR is tried again; a full pipe is not
// waited on.
bool write_all(int fd, const char* bytes, std::size_t size) {
    while (size > 0) {
        const ssize_t n = ::write(fd, bytes, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        bytes += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

bool set_flag(int fd, int get, int set, int flag) {
    const int flags = ::fcntl(fd, get);
    return flags >= 0 && ::fcntl(fd, set, flags | flag) == 0;
}
#endif

} // namespace

std::string claude_token_secret_name(std::string_view account) {
    return migration::canonical_vault_secret_name(account, kClaudeTokenFile);
}

vault::Status find_claude_token(vault::VaultStore& vault, std::string_view ai_name, std::string_view account,
                                vault::SecretBytes& token_out, bool& found) {
    token_out.clear();
    found = false;
    const std::string name = claude_token_secret_name(account);
    std::vector<std::string> order;
    if (!ai_name.empty()) order.emplace_back(ai_name);
    if (ai_name != "server") order.emplace_back("server");
    std::vector<std::string> others;
    for (const auto& rec : vault.list_seats()) {
        // Another AI's seat the vault could not open at load (the engine said so then) is passed over here; the
        // session's own seat and the server's are not, so their failure is this start's.
        if (vault.is_seat_unusable(rec.seat)) continue;
        if (std::find(order.begin(), order.end(), rec.seat) == order.end()) others.push_back(rec.seat);
    }
    std::sort(others.begin(), others.end());
    order.insert(order.end(), others.begin(), others.end());
    for (const std::string& seat : order) {
        if (vault.find_seat(seat) == nullptr) continue;  // the AI, or the server, has no seat yet: nothing there
        vault::PqIdentity identity;
        if (vault::Status ls = vault.load_local_identity(seat, identity); !ls.ok()) return ls;
        vault::Status us = vault.unwrap_secret({}, seat, name, identity, token_out);
        if (us.code == vault::ErrorCode::secret_not_found) continue;
        if (!us.ok()) {
            token_out.clear();
            return us;
        }
        found = true;
        return vault::Status::success();
    }
    return vault::Status::success();
}

std::string_view claude_token_of(const vault::SecretBytes& stored) {
    const std::string_view text = stored.view_utf8();
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && is_space(static_cast<unsigned char>(text[begin]))) ++begin;
    while (end > begin && is_space(static_cast<unsigned char>(text[end - 1]))) --end;
    if (begin == end) return {};
    for (std::size_t i = begin; i < end; ++i) {
        if (is_space(static_cast<unsigned char>(text[i]))) return {};
    }
    return text.substr(begin, end - begin);
}

drivers::Status claude_token_pipe(std::string_view token, int& read_fd_out) {
    read_fd_out = -1;
#if defined(_WIN32)
    (void)token;
    return drivers::Status::refused("Claude's sign-in descriptor is not built for Windows yet");
#else
    if (token.empty()) return drivers::Status::refused("no Claude token to hand");
    int fds[2] = {-1, -1};
#if defined(__linux__)
    if (::pipe2(fds, O_CLOEXEC) != 0) {
        return drivers::Status::failed("Claude's sign-in pipe: pipe2 failed, errno " + std::to_string(errno));
    }
#else
    if (::pipe(fds) != 0) {
        return drivers::Status::failed("Claude's sign-in pipe: pipe failed, errno " + std::to_string(errno));
    }
    if (!set_flag(fds[0], F_GETFD, F_SETFD, FD_CLOEXEC) || !set_flag(fds[1], F_GETFD, F_SETFD, FD_CLOEXEC)) {
        const int err = errno;
        ::close(fds[0]);
        ::close(fds[1]);
        return drivers::Status::failed("Claude's sign-in pipe: close-on-exec failed, errno " + std::to_string(err));
    }
#endif
    const bool written = set_flag(fds[1], F_GETFL, F_SETFL, O_NONBLOCK) &&
                         write_all(fds[1], token.data(), token.size()) && write_all(fds[1], "\n", 1);
    const int err = errno;
    ::close(fds[1]);
    if (!written) {
        ::close(fds[0]);
        return drivers::Status::failed("Claude's sign-in pipe: the token could not be written whole (" +
                                       std::to_string(token.size()) + " bytes), errno " + std::to_string(err));
    }
    read_fd_out = fds[0];
    return drivers::Status::ok();
#endif
}

drivers::DriverSessionManager::ClaudeTokenSource make_claude_token_source(vault::VaultStore& vault) {
    return [&vault](const drivers::SessionConfig& cfg, int& fd_out) -> drivers::Status {
        fd_out = -1;
        if (cfg.account.empty()) return drivers::Status::ok();
        vault::SecretBytes stored;
        bool found = false;
        if (vault::Status fs = find_claude_token(vault, cfg.ai_name, cfg.account, stored, found); !fs.ok()) {
            // The vault's own words name seats and secret names, never a value.
            return drivers::Status::refused("Claude account " + cfg.account + ": its sign-in could not be read from "
                                            "the vault (" + std::string(vault::error_name(fs.code)) + ": " +
                                            fs.message + ")");
        }
        if (!found) return drivers::Status::ok();
        const std::string_view token = claude_token_of(stored);
        if (token.empty()) {
            return drivers::Status::refused("Claude account " + cfg.account + ": the vault's " +
                                            claude_token_secret_name(cfg.account) +
                                            " does not hold one token on one line");
        }
        return claude_token_pipe(token, fd_out);
        // `stored` is wiped as it goes out of scope (SecretBytes): the pipe holds the only other copy, until Claude
        // reads it.
    };
}

} // namespace nexus::app::engine
