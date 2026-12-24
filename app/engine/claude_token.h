// Claude's sign-in, handed as v1.0.80 hands it: the account's token reaches Claude's process on a descriptor, never in
// its environment, its arguments or a log (drivers/claude/src/wall.ts spawnWithToken, the token wall's layer 1, and
// account.ts readAccount). v1 read the token from the account's oauth-token file, accounts/<name>/oauth-token, a
// directory no tool reaches. v2 keeps it in the vault, where the migration imports that file
// (migration::canonical_vault_secret_name(account, "oauth-token")): the account's home under the state directory is
// the harness's own HOME, which the walled AI reads, so the token is never put there.
//
// The engine sets make_claude_token_source on its DriverSessionManager at open. At each Claude start it reads the
// account's token from the vault into wiped memory (vault::SecretBytes), checks it as v1 checks the file's text, writes
// it and its newline into a new pipe, wipes its copy and closes the pipe's write end, and hands start_driver the read
// end. The walled process gets that one descriptor: no vault access, no other secret of the account. With no token
// the start is refused, no-credential, as v1 refused it: Claude never starts to look for a login of its own (a
// credentials file in the home the AI reads, a keychain, an API key).
#pragma once

#include "app/drivers/sessions.h"
#include "app/engine/claude_renewer.h"
#include "nexus/vault/vault.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// The file v1 kept an account's Claude token in (account.ts kTokenFile).
inline constexpr std::string_view kClaudeTokenFile = "oauth-token";

// The vault name an account's Claude token is kept under: the migration's name for accounts/<account>/oauth-token.
std::string claude_token_secret_name(std::string_view account);

// What the roster says that the token search needs, for one account: the AIs it assigns the account to (any account
// in an AI's list, or the one it runs on), and every account name it has.
struct ClaudeAccountRoster {
    std::vector<std::string> holders;
    std::vector<std::string> accounts;
    // The account's configured email, or empty. With one the account's login is the verified sign-in the server renews
    // (claude_renewer.h, v1's requiresVerifiedEmail) and never its oauth-token; without one, the oauth-token alone.
    std::string email;
};
using ClaudeAccountRosterLookup = std::function<ClaudeAccountRoster(std::string_view account)>;

// The roster's other accounts whose token name is this account's (the vault name folds '.', '-', '_' and case, so
// work.1 and work-1 share one): a start on either is refused while both are named, as the migration refuses them.
std::vector<std::string> colliding_accounts(std::string_view account, const std::vector<std::string>& accounts);

// Where the token is, in the order the seats are asked: the session's AI's own seat, the server's, then the seats of
// the other AIs the roster assigns this account to (the migration puts an account's secrets in the seat of the first
// AI that lists it, else the server's). No other seat is asked: a token another AI's seat holds under this name is
// never handed to an AI the roster does not give that account. A seat that is not there or does not hold the name is
// passed over. So is one that cannot be read (its key is missing, its file is damaged): one AI's broken seat does not
// keep the others from an account they share. When no seat asked gives the token, the first such failure is the
// answer, so a broken seat never reads as "no token"; found is false, with a success, only when every seat asked was
// read and none holds it. Reads and decrypts seat files.
vault::Status find_claude_token(vault::VaultStore& vault, std::string_view ai_name, std::string_view account,
                                const std::vector<std::string>& holders, vault::SecretBytes& token_out, bool& found);

// The token as v1 checks its file's text (account.ts readAccount): what is left with whitespace taken off both ends
// must be one token on one line, with no whitespace in it. The answer is that token's place in `stored`, a view of it
// (never a copy); an empty view when the text is not one token.
std::string_view claude_token_of(const vault::SecretBytes& stored);

// A new pipe holding `token` and a newline, its write end closed, its read end close-on-exec and numbered 3 or above
// (never stdin, stdout or stderr, which the spawner sets up in the child over whatever is there) in read_fd_out. The
// write end never blocks: a token larger than the pipe's buffer (16 KiB on macOS, 64 KiB on Linux; a Claude token is
// about a hundred bytes) is refused rather than waited on. Linux makes the pipe close-on-exec as it makes it (pipe2);
// macOS has no pipe2, so there both ends are marked at once after pipe(), before anything is written: a fork by another
// thread of this process in that window could inherit them. POSIX only; refused on Windows, where app/ is not built.
drivers::Status claude_token_pipe(std::string_view token, int& read_fd_out);

// The trimmed token, for the shared redactor, when it differs from the value stored (the stored value is fed to the
// redactor from the vault; a padded one would leave the token itself unlisted). The name is the vault entry's.
using ClaudeTokenRedactor = std::function<void(std::string_view name, std::string_view token)>;

// An account's verified sign-in as a start finds it.
struct VerifiedStart {
    enum class Is : std::uint8_t {
        token,    // the stored access token has more than a minute left
        renewing, // it has ended and the renewer is to renew it: a start waits
        none,     // the vault holds no such sign-in
        lost,     // only the person can sign in: the provider ended it, or its renewal was not confirmed in two tries
        other,    // it is another email's
        failed,   // the vault or the record could not be read (why)
    } is = Is::none;
    ClaudeSignIn signed_in;
    std::string why;
};
VerifiedStart verified_start(vault::VaultStore& vault, std::string_view account, const ClaudeAccountRoster& roster,
                             double now_ms);

// What the token source tells the renewals of (claude_renewals.h). Any may be empty.
struct VerifiedHooks {
    std::function<double()> now_ms;                       // the wall clock
    std::function<void(const std::string& account)> ended;  // a start found the stored token ended
    std::function<void(const std::string& account)> given;  // a start was handed the stored token
};

// The DriverSessionManager's ClaudeTokenSource over `vault`, which must outlive the manager's use of it (the engine
// shuts the manager down, which clears the source, before it drops the vault). Refused, no-credential, with v1's cause
// and fix (account.ts readAccount, makeToken): a session with no account, an account whose name collides with another
// the roster names, and an account no seat asked holds a token for. Refused too: a stored value that is not one token
// on one line, or a vault failure. A refusal names the vault entry, never its value.
drivers::DriverSessionManager::ClaudeTokenSource make_claude_token_source(vault::VaultStore& vault,
                                                                           ClaudeAccountRosterLookup roster,
                                                                           ClaudeTokenRedactor redact,
                                                                           VerifiedHooks verified = {});

} // namespace nexus::app::engine
