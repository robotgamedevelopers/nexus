// How long an account's stored login lasts, and what nexus-server does about its end (docs/accounts.md, "How long a
// login lasts"). The owner's rule (2026-11-14): a person pastes a key or signs in once, ever; nexus never loses it and
// never asks again, except for a login the provider revoked or that expired with no way to renew it, and then the
// dialog says which.
//
// Per provider: a login that can be renewed without a person is renewed by the server before its end, with no prompt
// (the verified Claude login, by the server's renewer: RenewAsked below, docs/secrets.md "Renewing a Claude login";
// the vendor CLIs renew their own inside each account's harness home). One that cannot is the
// one honest exception: the server knows when it ends, says so in plain words well before (30, 7 and 1 days ahead, in
// every session on the account and in server.log), and on the day asks for a new one in the window, saying why.
//
// A claude account's login is the token `claude setup-token` makes (the file oauth-token): one year, by Anthropic's
// documentation, with no refresh token and no way to renew it but a person running `claude setup-token` again. Its end
// is counted from when its file was written (the file's modification time): a token made before it was pasted ends
// that much sooner, which the 30 days' notice covers.
//
// inspectLogin and hasEnrollment inspect local files. Time is an argument to the lifetime checks.

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "sync/hub.h"

namespace nexus::server {

constexpr std::uint64_t kDayMs = 24ULL * 60 * 60 * 1000;

// What a provider's stored login is and how long it lasts. lifetimeMs 0: no known end (an API key lasts until it is
// revoked). renewable: the server can renew it without a person.
struct LoginTerm {
    std::uint64_t lifetimeMs = 0;
    bool renewable = false;
    std::string name;           // the login, in words: "Claude login"
    std::string makeNew;        // how a person makes a new one, in words for the dialog
};
LoginTerm loginTerm(const std::string& provider);

// A login file as it lies: missing; usable (a regular file of this user's, mode 0600 or narrower, holding one token);
// not of a token's shape (a paste can fix it); or unusable as it lies (a link, another user's, open to others,
// unreadable: a paste cannot fix that, the file must be). Never the value.
struct LoginSeen {
    enum class File { Missing, Usable, Malformed, Unusable } file = File::Missing;
    std::uint64_t storedAtMs = 0;   // the file's modification time, when usable
    std::string problem;            // for Malformed and Unusable, with the fix
};
// POSIX: nexus-server runs on macOS and Linux, and inside WSL2 on Windows, whose native build is only the window.
#ifndef _WIN32
// Open the requested account directory only with its exact entry spelling. Caller closes the descriptor.
int openAccountDirectory(const std::string& dir, std::string& problem);
// Read the token from its exact account directory. Wipe the value after its shape is checked.
LoginSeen inspectLogin(const std::string& path);
// The email of the account directory's verified Claude login (verified-claude.json, a whole grant): the identity Claude
// reported for the login just completed. Empty when there is none. Never the grant itself.
std::string verifiedClaudeEmail(const std::string& accountDir);
bool hasVerifiedClaude(const std::string& accountDir, const std::string& expectedEmail);
// The email of this machine's own Claude Code login, as Claude Code records it beside its credentials: the
// `oauthAccount.emailAddress` of its global config, `$CLAUDE_CONFIG_DIR/.claude.json` when that variable is set, else
// `$HOME/.claude.json` (`home`, `configDir`: the server's environment). The same file on macOS, Linux and Linux inside
// WSL2. Only the address is read, never a credential; empty when there is no such file, no login, or the file is not
// as Claude Code writes it (a link, another user's, past 32 MiB). For the window's account rows (Hub::ownClaudeEmail).
std::string claudeOwnEmail(const std::string& home, const std::string& configDir);
#endif
// The address in the bytes of Claude Code's global config (claudeOwnEmail): its `oauthAccount.emailAddress` when that
// is one line of 1 to 254 printable bytes, no space, with an '@' not at either end; else empty. Pure.
std::string claudeOwnEmailIn(std::string_view config);
#ifndef _WIN32
// Checks the named harness account's enrollment receipt under HOME. The receipt holds only the provider name.
std::string forgetEnrollment(const std::string& home, const std::string& provider, const std::string& account);
bool hasEnrollment(const std::string& home, const std::string& provider, const std::string& account);
#endif

// The day `ms` falls on, UTC, as YYYY-MM-DD.
std::string dateOf(std::uint64_t ms);

// Whether a paste can fix `account`'s lost login (its driver reported no credential), and the words: ask in the window
// for the first login, for one that ended, for one not of a token's shape, or for one the provider refused (revoked,
// or no longer valid); for a file unusable as it lies, ask nothing and tell the sessions the fix.
sync::Hub::LoginAsk loginAsk(const std::string& account, const std::string& provider, const LoginSeen& seen,
                             std::uint64_t now);

// Whether `account`'s login is signed in at the server's start: usable, and not past its end.
bool loginLive(const std::string& provider, const LoginSeen& seen, std::uint64_t now);

// Watches the ends of the stored logins. Each notice goes once per login (a login stored again starts over), in order:
// 30 days before its end, 7, 1, and on the day itself (expired). A restart forgets what was told, so the notice due
// then is told once more.
class LoginWatch {
public:
    struct Login {
        std::string account;
        std::string provider;
        std::uint64_t storedAtMs = 0;
    };
    struct Notice {
        std::string account;
        bool expired = false;       // true: the end has come (ask for a new one, with `text` as the dialog's reason)
        std::string text;
    };
    std::vector<Notice> check(const std::vector<Login>& logins, std::uint64_t now);

private:
    struct Told {
        std::uint64_t storedAtMs = 0;
        int stage = 0;              // 0 nothing yet, 1 the 30 days' notice, 2 the 7 days', 3 the day's before, 4 ended
    };
    std::map<std::string, Told> told_;
};

// The renewals asked now, for verified Claude accounts whose driver's token was refused (docs/secrets.md "A refused
// token is checked before a sign-in is asked"; models/Renewal.tla Lock with forced). A refused token is no lost login:
// the server renews it (--now), and the drivers held for it start again on the stored token. Every refusal is answered:
// by a run asked for it, or by the run already running when it came; a run that ends with no answer (deferred: the
// endpoint unreachable, the account busy; or a refusal nexus cannot get past alone) leaves it owed, asked again at the
// renewer's pace. Only when kMax answers came within kWindowMs of each other is a further refusal the login's end.
// Time is an argument.
class RenewAsked {
public:
    static constexpr std::uint64_t kWindowMs = 10ULL * 60 * 1000;
    static constexpr int kMax = 2;

    // A driver's token on `account` was refused; `running`: a run for it is running now. True: a renewal answers it.
    // False: the login's end, and the person signs in.
    bool refused(const std::string& account, bool running, std::uint64_t now);
    // Whether a run with --now is wanted for `account`; urgent: at once, else at the renewer's pace (owed).
    bool asked(const std::string& account) const { return asked_.contains(account) || owed_.contains(account); }
    bool urgent(const std::string& account) const { return asked_.contains(account); }
    // Whether a refusal waits for the run for `account` running now. Asked before ended(), which answers it.
    bool waits(const std::string& account) const { return waiting_.contains(account); }
    // The run for `account` starts (or none can: no login stored): the ask is taken. True: it was asked.
    bool take(const std::string& account);
    // A run for `account` ended with `outcome` (renewed, not-due, deferred, interrupted, revoked, or a refusal);
    // `forced`: it was asked (--now). True: start the drivers held on the account again, on the stored token (it was
    // renewed, or a refusal waited for this run and the stored token is live).
    bool ended(const std::string& account, bool forced, const std::string& outcome, std::uint64_t now);

private:
    struct Streak {
        std::uint64_t last = 0;
        int count = 0;
    };
    std::set<std::string> asked_;      // a run now
    std::set<std::string> owed_;       // a run with --now at the renewer's pace: the last asked ended with no answer
    std::set<std::string> waiting_;    // a refusal waits for the run running now
    std::map<std::string, Streak> answered_;
};

// The outcome a renewal run's answer stands for. An interrupted or revoked answer is about the login the run read:
// when the stored login changed while it ran (a sign-in saved over it, waiting for the account's lock), it is of no
// login now, and stands for not-due. `before` and `after`: the stored login's digest at the run's start and end.
std::string renewOutcome(const std::string& outcome, const std::string& before, const std::string& after);

} // namespace nexus::server
