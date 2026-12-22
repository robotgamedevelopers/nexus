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
// end. The walled process gets that one descriptor: no vault access, no other secret of the account.
#pragma once

#include "app/drivers/sessions.h"
#include "nexus/vault/vault.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace nexus::app::engine {

// The file v1 kept an account's Claude token in (account.ts kTokenFile).
inline constexpr std::string_view kClaudeTokenFile = "oauth-token";

// The vault name an account's Claude token is kept under: the migration's name for accounts/<account>/oauth-token.
std::string claude_token_secret_name(std::string_view account);

// Where the token is, in the order the seats are asked: the session's AI's own seat, then the server's, then every
// other seat by name (the migration puts an account's secrets in the seat of the first AI that uses the account, else
// the server's; an account several AIs share is read from wherever it was put). A seat that does not hold the name is
// passed over, and so is another AI's seat the vault marked unusable at load; any other vault failure stops the search
// with that failure, so the AI's own seat or the server's, broken, never reads as "no token".
// found is false, with a success, when no seat holds it. Reads and decrypts seat files: never in a loop over many.
vault::Status find_claude_token(vault::VaultStore& vault, std::string_view ai_name, std::string_view account,
                                vault::SecretBytes& token_out, bool& found);

// The token as v1 checks its file's text (account.ts readAccount): what is left with whitespace taken off both ends
// must be one token on one line, with no whitespace in it. The answer is that token's place in `stored`, a view of it
// (never a copy); an empty view when the text is not one token.
std::string_view claude_token_of(const vault::SecretBytes& stored);

// A new pipe holding `token` and a newline, its write end closed, its read end close-on-exec in read_fd_out. The write
// end never blocks: a token larger than the pipe's buffer (16 KiB on macOS, 64 KiB on Linux; a Claude token is about
// a hundred bytes) is refused rather than waited on. POSIX only; refused on Windows, where app/ is not built yet.
drivers::Status claude_token_pipe(std::string_view token, int& read_fd_out);

// The DriverSessionManager's ClaudeTokenSource over `vault`, which must outlive the manager's use of it (the engine
// shuts the manager down, which clears the source, before it drops the vault). A session with no account, or whose
// account no seat holds a token for, starts with no descriptor (fd -1). (v1's driver refused that start with
// no-credential, account.ts readAccount; in v2 the CLI's own "not logged in" at the first turn is what holds the
// session for a sign-in, row 2.5.) A token that is not one token on one line, or a vault that fails, refuses the start.
drivers::DriverSessionManager::ClaudeTokenSource make_claude_token_source(vault::VaultStore& vault);

} // namespace nexus::app::engine
