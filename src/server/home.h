// nexus-server's home: everything the server keeps is in ~/.nexus/server (--dir gives another), beside the window's
// ~/.nexus/client (client_home.h).
//
//   config            the server's settings (config.h): `machine <name>`, this machine's name in the fleet, and a
//                     `dashboard [id=<id>] <url> <name>` line for each dashboard the windows show (sync/dashboards.h)
//   drivers           which program is each AI's driver (server/driver_table.h)
//   store/            the sessions and the applied counters (src/store)
//   server.sock       the control socket, mode 0600
//   server.log        the log of a server `new` started
//   signin.sock       in-app sign-in's helper socket, mode 0600 (server/signin_runner.h)
//   signin-bin/       the browser-helper programs in-app sign-in puts first on `claude setup-token`'s PATH
//   nexus-config/     the accounts and AIs: accounts.json and ais.json, a git repository of their own
//                     (server/config_repo.h, docs/accounts.md); no credential is ever in it
//   accounts/<name>/  one harness login per directory: the Claude driver's --account (drivers/claude), always
//                     under $HOME/.nexus/server, whatever --dir says; secrets only, which no AI's tool reaches
//                     (docs/secrets.md, "The token wall")
//   harness/claude/<name>/  the Claude driver's own state for that account (its CLAUDE_CONFIG_DIR), kept apart from
//                     the login so that the logins can be walled whole
//   notes/            the wakes and the board, and the board's files (server/note_store.h, docs/notes.md)
//   ais/<name>/memory/  the AI's own memory, the same on every account (aiMemoryDir), when ais.json names none; the
//                     Claude driver makes it at its start and lets that AI, and no other, read and write it
//
// ~/.nexus is made mode 0700 by whichever of the window and the server starts first; the server makes ~/.nexus/server,
// mode 0700, itself. Pure.

#pragma once

#include <cstdint>
#include <functional>
#include <string_view>
#include <optional>
#include <string>
#include <vector>

#include "sync/dashboards.h"

namespace nexus::accounts {
struct Registry;
}

namespace nexus::server {

// The keys the server's config takes: machine, the name this machine has in the fleet, which an AI's instance
// here names (accounts/registry.h; by default the short form of its host name); and claude, the absolute path of the
// `claude` program in-app sign-in runs; and bus-launcher, the absolute path of a local authenticated bus wrapper;
// and bus-names, bare or prefixed, the names this server's AIs go by on the message bus (kPrefixedBusNamesDefault);
// and retire-at-idle, the harnesses whose drivers, adopted from an older build by a swap, are retired at their next
// idle point (server/drivers.h kRetireAtIdleHarnesses by default; `none` for no harness), each one whose driver
// reports every kind of live work its harness runs between turns. And asked-every, how many days apart the three
// questions are asked of every AI again (docs/house.md; 0, the default, for never: the owner turns it on).
// And mock-provider, on or off (the default): whether the server serves the Mock provider, the scripted AI for testing
// nexus itself (docs/mock.md, "The Mock provider"; sync::Hub::serveMock). `nexus server setup --harness mock` writes it
// on; a person's server never has it, and shows no Mock however its files came to name one.
inline const std::vector<std::string> kServerConfigKeys{"machine", "claude", "bus-launcher", "bus-names",
                                                         "retire-at-idle", "asked-every", "mock-provider"};

// The bus-names default: bare (each AI on the message bus by its own name, as before), until nova-tools after v2.0.93
// and nova-sprint after v2.0.64 are on the fleet; then a later change makes it prefixed, nexus/<name> (owner,
// 2026-11-30; sync/bus_peer.h outsideBusName, docs/accounts.md "AIs outside Nexus").
inline constexpr bool kPrefixedBusNamesDefault = false;

// The list keys: dashboard, `dashboard [id=<id>] <url> <name>` on as many lines as there are dashboards, in the order of the
// windows' tabs (sync/dashboards.h). None is the default: the windows then show no dashboard tab.
inline const std::vector<std::string> kServerConfigListKeys{"dashboard"};

// The server's settings, as its config gives them (empty: not given).
struct ServerSettings {
    std::string machine;
    std::string claude;
    std::string busLauncher;
    bool prefixedBusNames = kPrefixedBusNamesDefault;
    std::optional<std::vector<std::string>> retireAtIdle;   // not given: the default harnesses
    std::vector<sync::Dashboard> dashboards;
    std::uint64_t askedEvery = 0;                           // asked-every, in days; 0: never (docs/house.md)
    bool mockProvider = false;                              // mock-provider on: the Mock provider is served
};

// The machine this server runs on, by the name an AI's instance gives it: `configured` (the config's machine) when
// set, else the short form of `hostName` (gethostname's, cut at its first '.'; empty when gethostname failed); empty
// when neither gives one, and then no instance is taken to be on this machine.
std::string serverMachine(const std::string& configured, const std::string& hostName);

// Whether an AI's instance on `machine` runs on this server's machine: the same name, in any case, as `self`
// (serverMachine(): the config's machine, else the short host name) or as `hostName`, the full host name
// (gethostname's, as `studio.local`). An empty name matches nothing.
bool sameMachine(const std::string& machine, const std::string& self, const std::string& hostName = std::string());

// Where the harness logins are, under HOME whatever --dir says: the one path the server's sign-in check and the Claude
// driver both read (drivers/claude/src/account.ts accountsDir, held to this line by its unit test).
inline const char* const kAccountsUnderHome = ".nexus/server/accounts";

// `home` (HOME, without a trailing '/') with kAccountsUnderHome: the directory of the account logins, one per name.
std::string accountsDir(const std::string& home);

// The variable the Claude driver finds the sandbox's bwrap and socat by on Linux (drivers/claude/src/tools.ts).
inline const char* const kSandboxBinVariable = "NEXUS_SANDBOX_BIN";

// Where nexus keeps each AI's own state under HOME, whatever --dir says: ais/<name>/, and in it memory/, the AI's
// memory when ais.json names none (drivers/claude/src/memory.ts kAIsUnderHome, held to this line by its unit test).
inline const char* const kAIsUnderHome = ".nexus/server/ais";

// The AI `name`'s memory directory (docs/accounts.md, "Where an AI's memory lives"): ais.json's "memory" for it when
// `registry` gives one, else `home` with kAIsUnderHome/<name>/memory. One directory per AI, the same on every account
// it runs on and in every directory it works in. Empty when there is neither (no absolute home, or not a name).
std::string aiMemoryDir(const std::string& home, const accounts::Registry* registry, const std::string& name);

// Whether `harness`'s driver takes the AI's memory directory as `--memory-dir <dir>`: Claude's (drivers/claude), which
// hands it to Claude as its auto-memory, and the RPC drivers' (drivers/rpc: Codex, Grok, Antigravity, Muse), whose
// shell writes it (drivers/rpc/nexus_rpc/memory.py). Those four harnesses still keep their own memory their own way,
// per account (docs/accounts.md, "Where an AI's memory lives").
bool takesMemoryDir(const std::string& harness);

// Whether `harness`'s driver takes "--no-memory" (memory off: the harness's own memory turned off too, where it has a
// switch): every driver that takesMemoryDir, Claude's and the RPC drivers' (drivers/rpc, docs/accounts.md "Memory off").
bool takesNoMemory(const std::string& harness);

// Whether `harness`'s driver takes "--read-dir <dir>" (an old home granted read only, docs/one-home.md): every driver
// that takesMemoryDir, Claude's wall and the RPC drivers' (Codex's sandbox profile, the project shell's wall).
bool takesReadDirs(const std::string& harness);

// `command` (a driver's) with `--memory-dir <dir>` added when `harness` takes it and `dir` is not empty; a value the
// command already gives is replaced, so the AI's own memory is the one a driver starts with.
void addMemoryDir(std::vector<std::string>* command, const std::string& harness, const std::string& dir);

// The AI name's memory as its driver is told it (docs/one-home.md, "No memory"): with memory on (Registry::memoryOn,
// on with no registry), addMemoryDir with aiMemoryDir; off, "--no-memory" in place of any --memory-dir, so that no
// directory is made, given or loaded. Only for a harness that takesMemoryDir; "--no-memory" only for one that
// takesNoMemory, whose own memory it turns off.
void addMemory(std::vector<std::string>* command, const std::string& harness, const std::string& home,
               const accounts::Registry* registry, const std::string& name);

// Whether `harness`'s driver takes "--max-subagents <n>", the sub-agents its AI runs at once (ais.json
// "max_subagents", docs/accounts.md "How many sub-agents an AI runs"): every driver that takesMemoryDir. Each hands it
// to its harness by the harness's own setting, where it has one (docs/driver-protocol.md).
bool takesMaxSubagents(const std::string& harness);

// `command` (a driver's) with "--max-subagents <n>" for the AI `name` (Registry::maxSubagents; with no registry,
// accounts::kDefaultMaxSubagents) when `harness` takes it; a value the command already gives is replaced.
void addMaxSubagents(std::vector<std::string>* command, const std::string& harness, const accounts::Registry* registry,
                     const std::string& name);

// One home (docs/one-home.md): every AI lives in <home_root>/<name>, its own repository checked out there, its memory
// and its cairns inside it, and its nexus work directory that home. home_root is ais.json's "home_root", else the
// server's HOME with kHomeRootUnderHome. Kept apart from ~/.nexus, the server's own state, by name: "nexus" is not
// ".nexus", and aiHomeRoot is refused when it is or is inside ~/.nexus (homeRootRefusal).
inline const char* const kHomeRootUnderHome = "nexus";

// The directory every AI's home is in: the registry's home_root when it gives one, else HOME/nexus. Empty when there is
// neither (no absolute home).
std::string aiHomeRoot(const std::string& home, const accounts::Registry* registry);

// The AI name's home, <aiHomeRoot>/<name>; empty when there is no root or the name is not a name.
std::string aiHomeDir(const std::string& home, const accounts::Registry* registry, const std::string& name);

// Why root cannot be the home root with HOME home, or empty: the root, HOME itself or above it, or ~/.nexus or
// anything in it (the server's own state, which no AI's home may be in).
std::string homeRootRefusal(const std::string& root, const std::string& home);

// The file in an AI's home where the AI itself says it has finished moving out of an old home: one absolute directory
// per line, each one of its "old_homes". Read at each driver start; a directory named there is no longer granted.
inline const char* const kOldHomesDone = ".old-homes-done";

// The old homes the AI is still granted to read: its "old_homes" in the file's order, less each line of
// doneText (the text of kOldHomesDone in its home; lines compared whole, surrounding blanks trimmed, a line not
// an old home of its ignored). Only ever fewer than the file's list.
std::vector<std::string> oldHomesGranted(const std::vector<std::string>& oldHomes, std::string_view doneText);

// The AI name's Cairn store when ais.json names one ("cairns"), else empty: nexus's own per-session store.
std::string aiCairnsDir(const accounts::Registry* registry, const std::string& name);

// The session name a nexus session's notes take in the AI's own Cairn store: "nexus-<id>" (sessions/nexus-<id>.md).
std::string cairnSessionName(std::uint64_t id);

// The one program (launch_mode.h) inside its macOS application, below the folder that holds it: a build's
// Nexus.app/Contents/MacOS/Nexus (docs/builds.md "The layout").
inline const char* const kAppProgramTail = "/Nexus.app/Contents/MacOS/Nexus";

// Where the server's helpers (nexus-roadmap, nexus-secrets, nexus-claude-auth, the sandbox folder and the rest) are for
// the program at the resolved absolute path `self`: the folder bin/ beside Nexus.app when `self` is the application's
// executable (a placed build's Nexus.app/Contents/MacOS/Nexus has its helpers in bin/; a build tree has a link bin -> .
// beside its Nexus.app, so the same rule finds them there; the application's path is matched in any case, as
// macOS's disk matches it), and otherwise the folder `self` is in (Linux's bin/nexus,
// and the build tree's nexus). Empty when `self` is not an absolute path to a file.
std::string helperDirOf(const std::string& self);

// The start of a command line that runs `program` (this program's own resolved path) in server mode, the verb to
// follow: the program, then the server word (launch_mode.h). Every server process the server starts (serve,
// service-child, bus-deliver) is started by it, so it runs as the server whatever the program is named.
std::vector<std::string> serverCommand(const std::string& program);

// Where the sandbox's bwrap and socat are for the nexus-server at the absolute path `self`: the folder `sandbox` the
// build made among its helpers (helperDirOf; cmake/sandbox.cmake). Only ever from the server's own path, never from
// the environment (the driver loads an AppArmor profile for what is there, through sudo). Empty when `self` is not an
// absolute path to a file: the server then unsets the variable rather than keep one it was started with.
std::string sandboxBinOf(const std::string& self);

// `home` (HOME) with .nexus/server added in `dir`, the ~/.nexus above it in `top`, and HOME itself, without a trailing
// '/', in `resolved`: the one place the server resolves its home. False, with why, when `home` is null or empty.
bool serverHome(const char* home, std::string* resolved, std::string* top, std::string* dir, std::string* why);

// The one line the server's log carries, once, at its start, when no push guard is installed at `place` (HOME/.nexus/
// server/push-guard; docs/security.md, "The push guard"): empty when `exists` says there is one. The launcher
// (policy/nexus_policy.py push_guard) starts every AI with a guard when there is one, and says nothing when there is not:
// it runs once per AI start, and this runs once per server.
std::string pushGuardNotice(const std::string& place, const std::function<bool(const std::string& path)>& exists);

// The layout from before ~/.nexus/server existed: a store, drivers, config, server.log or server.sock at the top of
// `top` (~/.nexus), or the `.migrating` an older build left in `dir` (~/.nexus/server) when its one-time move into
// `dir` was cut. Releases up to 0.2.17 moved it; this one does not, and a server that finds any of it refuses to start
// rather than start empty beside it. Returns that refusal, in one line naming each path found and what to do, or empty
// when none is there or `top` is empty. `exists` says whether a path is there (a link counts, not followed); the
// second form asks the disk.
std::string oldLayoutRefusal(const std::string& top, const std::string& dir,
                             const std::function<bool(const std::string& path)>& exists);
std::string oldLayoutRefusal(const std::string& top, const std::string& dir);

// Reads the server's config, `text` (the file at `path`), into `out`. False, with every error in `why` (each naming the
// file and the line), when a line is malformed or a machine is not a host name; `warnings` gets the rest, one line each.
bool readServerConfig(const std::string& text, const std::string& path, ServerSettings* out,
    std::vector<std::string>* warnings, std::string* why);

} // namespace nexus::server
