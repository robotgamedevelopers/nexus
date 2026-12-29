// Claude's sign-in on a descriptor (claude_token.h).
#include "app/engine/claude_token.h"

#include "app/migration/v1_json.h"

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

// v1's cause and fix for an account with no token (account.ts readAccount, "is not logged in", and makeToken), the
// file's path given as the vault entry it is imported as.
drivers::Status no_credential(const drivers::SessionConfig& cfg) {
    const std::string name = claude_token_secret_name(cfg.account);
    const std::string config_dir = cfg.account_home.empty() ? std::string("<the account's home>/.claude")
                                                            : cfg.account_home + "/.claude";
    return drivers::Status::refused(
        "no-credential: the account " + cfg.account + " is not logged in: the vault holds no " + name +
        " for it. Fix: run `CLAUDE_CONFIG_DIR=" + config_dir + " claude setup-token` with the subscription account, "
        "then store the token it prints, alone on one line, as " + name + " in the vault seat of an AI the roster "
        "gives " + cfg.account + " to, or in the server's seat");
}

// The same for an account with an email (account.ts readAccount, verified).
drivers::Status sign_in_needed(const drivers::SessionConfig& cfg, const std::string& cause) {
    return drivers::Status::refused("no-credential: the account " + cfg.account + cause + ". Fix: sign in to " +
                                    cfg.account + " in nexus with its configured email");
}

} // namespace

VerifiedStart verified_start(vault::VaultStore& vault, std::string_view account, const ClaudeAccountRoster& roster,
                             double now_ms) {
    VerifiedStart out;
    const std::string name = verified_claude_secret_name(account);
    for (const std::string& seat : claude_sign_in_seats(roster.holders)) {
        if (vault.find_seat(seat) == nullptr) continue;
        vault::PqIdentity identity;
        vault::SecretBytes record;
        vault::Status us = vault.load_local_identity(seat, identity);
        if (us.ok()) us = vault.unwrap_secret({}, seat, name, identity, record);
        if (us.code == vault::ErrorCode::secret_not_found) continue;
        if (!us.ok()) {
            out.is = VerifiedStart::Is::failed;
            out.why = std::string(vault::error_name(us.code)) + ": " + us.message;
            return out;
        }
        if (!read_claude_sign_in(record, out.signed_in, out.why)) {
            out.is = VerifiedStart::Is::failed;
        } else if (!same_email(out.signed_in.email, roster.email)) {
            out.is = VerifiedStart::Is::other;
        } else {
            switch (claude_access(out.signed_in, now_ms)) {
                case ClaudeAccess::token: out.is = VerifiedStart::Is::token; break;
                case ClaudeAccess::wait: out.is = VerifiedStart::Is::renewing; break;
                case ClaudeAccess::sign_in: out.is = VerifiedStart::Is::lost; break;
            }
        }
        return out;
    }
    return out;
}

std::string claude_token_secret_name(std::string_view account) {
    return migration::canonical_vault_secret_name(account, kClaudeTokenFile);
}

std::vector<std::string> colliding_accounts(std::string_view account, const std::vector<std::string>& accounts) {
    std::vector<std::string> out;
    const std::string mine = claude_token_secret_name(account);
    for (const std::string& other : accounts) {
        if (other == account || std::find(out.begin(), out.end(), other) != out.end()) continue;
        if (claude_token_secret_name(other) == mine) out.push_back(other);
    }
    return out;
}

vault::Status find_claude_token(vault::VaultStore& vault, std::string_view ai_name, std::string_view account,
                                const std::vector<std::string>& holders, vault::SecretBytes& token_out, bool& found) {
    token_out.clear();
    found = false;
    const std::string name = claude_token_secret_name(account);
    std::vector<std::string> order;
    // The server's first: a sign-in here is stored there, and an older one left in an AI's seat must not hide it.
    order.emplace_back("server");
    if (!ai_name.empty() && ai_name != "server") order.emplace_back(ai_name);
    for (const std::string& holder : holders) {
        if (std::find(order.begin(), order.end(), holder) == order.end()) order.push_back(holder);
    }
    // The first seat that could not be read. It is the answer only when no other seat asked holds the token.
    vault::Status unread = vault::Status::success();
    for (const std::string& seat : order) {
        if (vault.find_seat(seat) == nullptr && !vault.is_seat_unusable(seat)) continue;  // no such seat yet
        vault::PqIdentity identity;
        vault::Status st = vault.load_local_identity(seat, identity);
        if (st.ok()) st = vault.unwrap_secret({}, seat, name, identity, token_out);
        if (st.ok()) {
            found = true;
            return st;
        }
        token_out.clear();
        if (st.code != vault::ErrorCode::secret_not_found && unread.ok()) {
            unread = std::move(st);
            // Not every failure of the vault names the seat (a damaged key's does not).
            if (unread.message.find("'" + seat + "'") == std::string::npos) {
                unread.message = "seat '" + seat + "': " + unread.message;
            }
        }
    }
    return unread;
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
    // No pipe2 here: both ends are marked at once, before anything is written (claude_token.h).
    if (!set_flag(fds[0], F_GETFD, F_SETFD, FD_CLOEXEC) || !set_flag(fds[1], F_GETFD, F_SETFD, FD_CLOEXEC)) {
        const int err = errno;
        ::close(fds[0]);
        ::close(fds[1]);
        return drivers::Status::failed("Claude's sign-in pipe: close-on-exec failed, errno " + std::to_string(err));
    }
#endif
    // The read end is never 0, 1 or 2: with stdin or stdout closed the pipe could take one, and the spawner puts the
    // child's own stdin and stdout there, over it.
    if (fds[0] < 3) {
        const int raised = ::fcntl(fds[0], F_DUPFD_CLOEXEC, 3);
        const int err = errno;
        ::close(fds[0]);
        if (raised < 0) {
            ::close(fds[1]);
            return drivers::Status::failed("Claude's sign-in pipe: could not move it above stderr, errno " +
                                           std::to_string(err));
        }
        fds[0] = raised;
    }
    const bool written = set_flag(fds[1], F_GETFL, F_SETFL, O_NONBLOCK) &&
                         write_all(fds[1], token.data(), token.size()) && write_all(fds[1], "\n", 1);
    const int err = errno;
    ::close(fds[1]);
    if (!written) {
        ::close(fds[0]);
        return drivers::Status::failed("Claude's sign-in pipe: the token could not be written whole, errno " +
                                       std::to_string(err));
    }
    read_fd_out = fds[0];
    return drivers::Status::ok();
#endif
}

drivers::DriverSessionManager::ClaudeTokenSource make_claude_token_source(vault::VaultStore& vault,
                                                                           ClaudeAccountRosterLookup roster,
                                                                           ClaudeTokenRedactor redact,
                                                                           VerifiedHooks verified) {
    return [&vault, roster = std::move(roster), redact = std::move(redact),
            verified = std::move(verified)](const drivers::SessionConfig& cfg, int& fd_out) -> drivers::Status {
        fd_out = -1;
        if (cfg.account.empty()) {
            return drivers::Status::refused("no-credential: the Claude session " + cfg.session_id + " of " +
                                            cfg.ai_name + " has no account, so it has no login. Fix: give " +
                                            cfg.ai_name + " a Claude account in nexus-config/ais.json");
        }
        const ClaudeAccountRoster known = roster ? roster(cfg.account) : ClaudeAccountRoster{};
        const std::vector<std::string> collide = colliding_accounts(cfg.account, known.accounts);
        if (!collide.empty()) {
            std::string names;
            for (const std::string& other : collide) names += (names.empty() ? "" : ", ") + other;
            return drivers::Status::refused(
                "no-credential: the account " + cfg.account + " shares its vault name " +
                claude_token_secret_name(cfg.account) + " with " + names + ", so its login cannot be told apart. "
                "Fix: rename one of them in nexus-config/accounts.json and ais.json so their names differ by more "
                "than case, '.', '-' or '_'");
        }
        if (!known.email.empty()) {
            // Never the oauth-token of an account with an email, whatever the vault holds beside (v1 readAccount).
            const VerifiedStart start =
                verified_start(vault, cfg.account, known, verified.now_ms ? verified.now_ms() : 0.0);
            switch (start.is) {
                case VerifiedStart::Is::token: {
                    const std::string name = verified_claude_secret_name(cfg.account);
                    if (redact) {
                        redact(name, start.signed_in.access_token.view_utf8());
                        redact(name, start.signed_in.refresh_token.view_utf8());
                    }
                    if (verified.given) verified.given(cfg.account);
                    return claude_token_pipe(start.signed_in.access_token.view_utf8(), fd_out);
                }
                case VerifiedStart::Is::renewing:
                    if (verified.ended) verified.ended(cfg.account);
                    return drivers::Status::refused("the login of the account " + cfg.account + " is being renewed");
                case VerifiedStart::Is::none: return sign_in_needed(cfg, " is not logged in");
                case VerifiedStart::Is::lost:
                    return sign_in_needed(cfg, start.signed_in.phase == RenewalPhase::revoked
                                                   ? "'s login was ended by Anthropic"
                                                   : "'s login could not be renewed for certain");
                case VerifiedStart::Is::other: return sign_in_needed(cfg, "'s stored login is of another email");
                case VerifiedStart::Is::failed: break;
            }
            return drivers::Status::refused("Claude account " + cfg.account + ": its sign-in could not be read from "
                                            "the vault (" + start.why + ")");
        }
        vault::SecretBytes stored;
        bool found = false;
        if (vault::Status fs = find_claude_token(vault, cfg.ai_name, cfg.account, known.holders, stored, found);
            !fs.ok()) {
            // The vault's own words name seats and secret names, never a value.
            return drivers::Status::refused("Claude account " + cfg.account + ": its sign-in could not be read from "
                                            "the vault (" + std::string(vault::error_name(fs.code)) + ": " +
                                            fs.message + ")");
        }
        if (!found) return no_credential(cfg);
        const std::string_view token = claude_token_of(stored);
        if (token.empty()) {
            return drivers::Status::refused("no-credential: the account " + cfg.account + "'s token, the vault's " +
                                            claude_token_secret_name(cfg.account) +
                                            ", does not hold one token on one line. Fix: store it again, alone on "
                                            "one line");
        }
        if (redact && token.size() != stored.size()) redact(claude_token_secret_name(cfg.account), token);
        return claude_token_pipe(token, fd_out);
        // `stored` is wiped as it goes out of scope (SecretBytes): the pipe holds the only other copy, until Claude
        // reads it.
    };
}

} // namespace nexus::app::engine
