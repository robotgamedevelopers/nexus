// Which program is each AI's driver: the file `drivers` in nexus-server's directory, read at each prompt, so that
// an edit takes effect without a restart (a driver running keeps the program it was started with; an AI the file no
// longer names has its prompts refused with the fix). Words split on spaces and tabs (no quoting),
// `#` starting a comment line:
//
//   driver <harness> <program> [<argument>...]    the harness's driver, started with these arguments, then --cwd
//                                                  and --resume (docs/driver-protocol.md)
//   signin <provider> <absolute program> [<argument>...]  enrollment helper, started with --account <name>
//   ai <name> <harness> [<directory>]         the AI's harness, and the directory it works in (--cwd): the
//                                                  home directory unless given; a leading ~/ is the home directory
//   primary <harness> <account> <absolute workspace>     the installing harness; the workspace is the rest of the line
//   primary-driver <harness> <absolute program> [<arguments>...]    its own command, independent of named AIs
//   primary-resume <harness session ID>           optional existing session verified by the installer
//   primary-admin                                 the installing AI is admin: no sandbox (docs/setup.md, "Admin or
//                                                  sandboxed"); setup writes it unless --sandboxed. Without it the
//                                                  primary conversation is sandboxed and limited to its workspace
// For primary-driver and signin, a JSON array of strings can replace the program and arguments (paths with spaces).
//
// The server learns tabs by name only (the wire carries no harness), so the file names each AI's harness too.
// Pure: parsing and lookup, no files.

#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "accounts/registry.h"

namespace nexus::sync { struct SessionInfo; }

namespace nexus::server {

// A drivers file written before the friend names became AI says `friend <name> ...` and `{friend}` (and
// `nexus_policy friend-driver`): read as `ai`, `{ai}` and `ai-driver`, so an older file runs unchanged, and each is
// named in DriverTable::oldNames for the server's log (oldNamesNotice), never read silently. The word stays here only.
inline constexpr std::string_view kOldAILine = "friend";
inline constexpr std::string_view kOldAIPlaceholder = "{friend}";
inline constexpr std::string_view kOldAIDriver = "friend-driver";
inline bool isAILine(std::string_view word) { return word == "ai" || word == kOldAILine; }

struct DriverTable {
    struct AI {
        std::string harness;
        std::string cwd;
    };
    struct Primary {
        std::string harness, account, cwd, resume;
        std::string name{};   // primary-name: the name the AI goes by, shown on its tab; never in instance()
        bool admin = false;   // primary-admin: no sandbox (isAdmin); never in instance(), so a change keeps it
        std::string instance() const;
        // What its tab is called (docs/accounts.md, "An AI's name"): its name, else its harness's product.
        std::string shownName() const;
        bool matches(const sync::SessionInfo& info) const;
        // Its session's binding (kPrimaryChat, its harness, account and instance), as Hub::ensurePrimary makes it.
        sync::SessionInfo session() const;
    };
    std::optional<Primary> primary;
    std::map<std::string, std::vector<std::string>> primaryDrivers;
    std::map<std::string, std::vector<std::string>> drivers;  // harness: program and arguments
    std::map<std::string, std::vector<std::string>> signins;  // provider: trusted account enrollment program
    std::map<std::string, AI> ais;
    std::vector<std::string> errors;                           // "line <n>: <why>", one per line not understood
    std::vector<std::string> oldNames;                         // "line <n>: `friend` is `ai` now", one per old name
    std::string home;                                          // the home directory the table was read with
};

// One line for the server's log naming every old name `table` read from `path`, or "" when it read none.
std::string oldNamesNotice(const DriverTable& table, const std::string& path);

// The table in `text`. `home` is the home directory, for an AI with no directory or one starting ~/.
DriverTable parseDriverTable(std::string_view text, const std::string& home);

// An AI's driver: its command and directory, or (problem not empty) why it has none and how to give it one. `path`
// is the file's path, for the fix.
struct ResolvedDriver {
    std::vector<std::string> command;
    std::string cwd;
    std::string problem;
    std::string harness{};  // the key of the line it runs on (resolveDriver's harness; the primary's own for it)
    bool primary = false;   // on a primary-driver line
};

// The drivers-file line a driver starts on, as resolveDriver chose it: its harness, and whether a primary-driver line.
struct LineOf {
    std::string harness;
    bool primary = false;
};

// The --write-dir directories (`--write-dir /x` or `--write-dir=/x`) the drivers file's lines give their AIs to
// write: `own`, the line `line` names (none when there is none), and `others`, every other line's. Chosen by the line's
// key, never by its words: a line's start argv has {ai}, {harness}, --account and the rest substituted or added.
void lineWriteDirs(const DriverTable& table, const LineOf& line, std::vector<std::string>* own,
                   std::vector<std::string>* others);

//
// An AI with no `ai` line runs on `accountHarness` when given (the provider of the account its session runs on, or of
// its default account), with that harness's `driver` line, in the home directory unless its instance says where: an AI
// added in ais.json with an account needs no line of its own in the drivers file (docs/accounts.md, "Adding an AI").
ResolvedDriver resolveDriver(const DriverTable& table, const std::string& name, const std::string& path,
                             const std::string& accountHarness = std::string());
// The harness an AI runs: its `ai` line's, else `accountHarness`; empty when neither gives one.
std::string harnessOf(const DriverTable& table, const std::string& name, const std::string& accountHarness);

// Whether the session `info` runs as admin, with no sandbox: nexus's one answer, which every admin check asks (the
// driver's --no-sandbox and its limit, the seat nexus_bus_status who shows, the mail and Bluesky credentials, an admin's
// start of another AI's driver, check-ais, the wall's admin directories). Never decide admin from ais.json's "admin"
// alone: the primary conversation is in no ais.json.
//   - The primary conversation (kPrimaryChat): the table's primary is `info`'s, the table reads with no error, it has its
//     `primary-admin` line, and its account is one `registry` holds that is not billed at API rate. Any other primary
//     conversation is sandboxed and limited to its workspace, as an AI the files do not hold (accounts::limitedFor).
//   - Any other AI: ais.json's admin (accounts::adminFor: "admin": true, not limited, never on an API-billed account or
//     one the files do not hold; an empty account asks of the AI alone).
// An admin is never limited. Deny-leaning: no registry, an unknown account or a table with an error is sandboxed.
bool isAdmin(const DriverTable& table, const accounts::Registry* registry, const sync::SessionInfo& info);

// The accounts and AIs the table implies, for a server that had none (accounts/registry.h): an account for each
// driver line that passes `--account <name>` (its provider the line's harness); each AI, linked to its harness's
// account as its default when there is one, so that its sessions run on the account they ran on before; and each
// AI's one instance, named and placed on `machine` (this server's host), in the AI's directory; each AI
// not limited ("limit": false), as its sessions ran before the field. Names
// that are not names (accounts::isName) are left out.
accounts::Registry accountsFromDrivers(const DriverTable& table, const std::string& machine);

} // namespace nexus::server
