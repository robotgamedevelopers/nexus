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
//   driver <harness>:<name> <program> [<argument>...]   a named alternative driver of the harness, used only by
//                                                  the AIs an ai-uses line moves to it
//   ai-uses <ai> <harness>[:<name>]                which driver line the AI's next start uses: the named one, or
//                                                  the harness's own (the same as no line: how to go back)
// The choice is per AI and read at each start (docs/driver-protocol.md "Choosing an AI's driver";
// models/DriverChoice.tla). A choice line that does not read refuses its own AI only (choiceProblems), never
// falling back to the harness's own line: the person chose it.
// For primary-driver and signin, a JSON array of strings can replace the program and arguments (paths with spaces).
//
// The server learns tabs by name only (the wire carries no harness), so the file names each AI's harness too.
// Pure: parsing and lookup, no files.

#pragma once

#include <functional>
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
        std::string instance() const;
        bool matches(const sync::SessionInfo& info) const;
    };
    std::optional<Primary> primary;
    std::map<std::string, std::vector<std::string>> primaryDrivers;
    std::map<std::string, std::vector<std::string>> drivers;  // harness: program and arguments
    std::map<std::string, std::vector<std::string>> signins;  // provider: trusted account enrollment program
    std::map<std::string, AI> ais;
    std::vector<std::string> errors;                           // "line <n>: <why>", one per line not understood
    std::vector<std::string> oldNames;                         // "line <n>: `friend` is `ai` now", one per old name
    // The ai-uses lines: each AI's chosen driver line (a key of `drivers`), and the line number it was on. A line
    // that does not read is not in `choices` but in `choiceProblems`, by its AI ("line <n>: <why and the fix>"): it
    // refuses that AI's start and no other's, so it is kept out of `errors` (which a primary conversation refuses).
    std::map<std::string, std::string> choices;
    std::map<std::string, std::size_t> choiceLines;
    std::map<std::string, std::string> choiceProblems;
    // Lines that do not read and concern no AI's start (a named driver line not of the form, which no AI can choose; a
    // bare ai-uses line): "line <n>: <why and the fix>". Said by check-ais and once in the log, never in `errors`.
    std::vector<std::string> lineProblems;
    std::string home;                                          // the home directory the table was read with
};

// The harness a driver line belongs to: the part before its colon (`codex` of `codex:native`, and of `codex`).
std::string harnessOfLine(std::string_view line);

// The driver line `ai` runs on, given the harness it runs: its ai-uses line's choice, else the harness's own line; ""
// when its choice does not read (choiceProblems) or names another harness's line. The line may still be missing from
// `drivers`. Everything that reads an AI's driver line goes through here (resolveDriver; BusGrants::refresh;
// Drivers::accountRoutes; accountsFromDrivers), so that none reads the harness's own line for an AI that chose another.
std::string chosenLine(const DriverTable& table, const std::string& ai, const std::string& harness);

// One line for the server's log naming each line of `table` read from `path` that does not read and concerns no AI's
// start (lineProblems), or "" when there is none.
std::string lineProblemsNotice(const DriverTable& table, const std::string& path);

// One line for the server's log naming every old name `table` read from `path`, or "" when it read none.
std::string oldNamesNotice(const DriverTable& table, const std::string& path);

// The table in `text`. `home` is the home directory, for an AI with no directory or one starting ~/.
DriverTable parseDriverTable(std::string_view text, const std::string& home);

// An AI's driver: its command and directory, or (problem not empty) why it has none and how to give it one, and its
// directory still (the one its ai line names, else the home directory). `path` is the file's path, for the fix.
struct ResolvedDriver {
    std::vector<std::string> command;
    std::string cwd;
    std::string problem;
    std::string line;   // the driver line the command is: the harness's (`codex`) or a named one (`codex:native`)
};

//
// An AI with no `ai` line runs on `accountHarness` when given (the provider of the account its session runs on, or of
// its default account), with that harness's `driver` line, in the home directory unless its instance says where: an AI
// added in ais.json with an account needs no line of its own in the drivers file (docs/accounts.md, "Adding an AI").
ResolvedDriver resolveDriver(const DriverTable& table, const std::string& name, const std::string& path,
                             const std::string& accountHarness = std::string());
// The harness an AI runs: its `ai` line's, else `accountHarness`; empty when neither gives one.
std::string harnessOf(const DriverTable& table, const std::string& name, const std::string& accountHarness);

// One line for each ai-uses line naming an AI `isAI` does not know (in neither ais.json nor an `ai` line), with
// the fix: `nexus-server check-ais` prints them. Such a line changes nothing, but it is never read silently.
std::vector<std::string> unknownChoiceAIs(const DriverTable& table, const std::string& path,
                                          const std::function<bool(const std::string&)>& isAI);

// The accounts and AIs the table implies, for a server that had none (accounts/registry.h): an account for each
// driver line that passes `--account <name>` (its provider the line's harness); each AI, linked as its default to the
// account its chosen driver line passes (chosenLine) when there is one, so that its sessions run on the account they
// ran on before; and each
// AI's one instance, named and placed on `machine` (this server's host), in the AI's directory; each AI
// not limited ("limit": false), as its sessions ran before the field. Names
// that are not names (accounts::isName) are left out.
accounts::Registry accountsFromDrivers(const DriverTable& table, const std::string& machine);

// The Codex driver line whose interpreter and binary a usage lookup runs (`<python> -I -m nexus_rpc.driver ...
// --binary <codex>`, Server::usageCommand): the harness's own line when it runs the RPC driver, else the first named
// codex line, by name, that does; null when none does (a custom driver publishes its own quota events).
const std::vector<std::string>* codexUsageLine(const DriverTable& table);

} // namespace nexus::server
