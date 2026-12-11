// Each AI as its own Unix user (docs/ai-users.md; models/AIUser.tla).
//
// nexus-server runs as the person and keeps every login and the broker. An AI whose ais.json entry names a
// "unix_user" has its driver, and the harness under it, started as that user: the one wall between AIs on one machine
// that does not depend on any AI behaving. The server starts
//
//     /usr/bin/sudo -n -C 5 -u <user> -- <runtime>/bin/nexus server ai-launch <user>
//
// an argv of one fixed shape, the only one the sudo rule (sudoersText) lets the person run as that user. Nothing of
// the driver's command, environment or login is in that argv or passes through sudo's environment: the server writes
// the launch (Spec) on descriptor 4, a socket pair whose other end it keeps, and the launcher (`ai-launch`, running
// as the user) checks it (specRefusals), seeds the account's login into the user's own harness home, starts the
// driver with the allow-listed environment, follows it, and sends a login the harness renewed back over the same
// descriptor. Standard input and output are the driver's, as for any driver.
//
// The programs the driver runs are under the person's home, which the AI user cannot enter (it is 0700): the server
// publishes each one it needs (a unit: a venv, a driver package, a harness binary's directory) into the runtime root
// (runtimeRoot), owned by the person, readable by the group nexus-ai, and rewrites the driver's argv to those copies
// (rewriteArgv). No login, key or account file is ever published: those places are refused by name.
//
// Pure: no OS, no clock. The launcher and the publishing are ai_launch.cpp.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "accounts/registry.h"

namespace nexus::server::aiuser {

// The group every AI user and the person are in (the fleet's play and setup's admin step make it).
inline constexpr const char* kGroup = "nexus-ai";
inline constexpr const char* kSudo = "/usr/bin/sudo";
inline constexpr const char* kLaunchVerb = "ai-launch";
// The descriptors the launcher is given: the build's hold (as every driver), and the launch channel.
inline constexpr int kHoldFd = 3;
inline constexpr int kChannelFd = 4;
// The most a spec or a login file may be.
inline constexpr std::size_t kMaxSpec = 4u << 20;
inline constexpr std::size_t kMaxLogin = 1u << 20;

// Where the published runtime lives for the person `person`: /Users/Shared/nexus-<person> on macOS (on the same
// volume as the person's home, so a publish is a clone), /var/lib/nexus-<person> elsewhere (made by setup's admin
// step). Empty for a person name that is not a Unix user name.
std::string runtimeRoot(const std::string& person, bool macos);
std::string runtimeProgram(const std::string& root);    // <root>/bin/nexus
// The .app bundle `program` runs inside (".../X.app" for ".../X.app/Contents/MacOS/X"), or empty for a lone program.
std::string bundleOf(const std::string& program);
// The runtime root a published program runs from: the bundle's directory for a bundle's program, else the directory
// above its bin/ (<root>/bin/nexus).
std::string runtimeRootOf(const std::string& program);

// The argv the server starts an AI user's driver with.
std::vector<std::string> launchArgv(const std::string& root, const std::string& user);

// The environment names a launch may carry (the wall, the tool-answer limit, the locale and the terminal); every
// other variable of the server's is dropped. HOME, USER, LOGNAME, SHELL, PATH and TMPDIR are the launcher's own.
const std::vector<std::string>& allowedEnvNames();
bool allowedEnvName(const std::string& name);
// The NAME=VALUE entries of env whose name is allowed; each dropped name goes to dropped.
std::vector<std::string> allowedEnv(const std::vector<std::string>& env, std::vector<std::string>* dropped = nullptr);

// The files of an account's harness home (~/.nexus/server/harness/<provider>/<account>/) that hold its login, as the
// vendor CLI keeps it, relative to that home: what a launch seeds and takes back. Empty for a provider whose harness
// cannot run as another user yet (claude: its login is the server's own, with the server's renewer).
std::vector<std::string> loginFiles(const std::string& provider);
// The receipt nexus's sign-in leaves beside them (account_runtime.py RECEIPT): seeded, never taken back.
inline constexpr const char* kReceipt = ".nexus-enrolled";
// Why the provider's harness cannot run as an AI user, or empty when it can.
std::string providerRefusal(const std::string& provider);

// What rewriteArgv asks of the disk: a seam for the tests.
struct Look {
    std::function<bool(const std::string&)> isDirectory;
    std::function<bool(const std::string&)> exists;
    std::function<std::string(const std::string&)> resolved;   // its real path, or the path when it cannot say
};

// The flags whose value is the AI's data, never a program: never published (the AI user owns those folders).
bool dataFlag(const std::string& flag);
// The unit a program path under home is published as: for a directory, itself; for a file, its nearest ancestor below
// home holding pyvenv.cfg or package.json, else the parent of the bin/ it is in, else its directory.
std::string unitOf(const std::string& path, const std::string& home, const Look& look);
// Why the unit may not be published (a place that holds logins, keys or the person's config), or empty.
std::string unitRefusal(const std::string& unit, const std::string& home);
std::string mirrorOf(const std::string& root, const std::string& path);   // <root>/mirror<path>
// Whether unit is a program's directory inside the server's own program places (builds, current, harness-binaries,
// policy-runtime): the only part of ~/.nexus/server ever published.
bool serverProgramDir(const std::string& unit, const std::string& home);

struct Rewrite {
    std::vector<std::string> argv;
    std::vector<std::string> units;       // in order, each once
    std::vector<std::string> refusals;
};
// The driver's argv for the AI user: every absolute path under home (not a data flag's value) resolved and replaced by
// its copy under root; units are what to publish. A data flag's value under home is refused: the AI user cannot reach
// it (the switch moves the AI's folders out of the person's home first).
Rewrite rewriteArgv(const std::vector<std::string>& argv, const std::string& home, const std::string& root,
                    const Look& look);

// One login file a launch carries: its path in the account's harness home, and its bytes.
struct LoginFile {
    std::string rel;
    std::string content;
    bool operator==(const LoginFile&) const = default;
};
// The launch the server writes on the channel.
struct Spec {
    std::string user;
    std::vector<std::string> argv;
    std::vector<std::string> env;     // NAME=VALUE
    std::string cwd;
    std::string provider;
    std::string account;
    std::vector<LoginFile> logins;
    bool operator==(const Spec&) const = default;
};
std::string encodeSpec(const Spec& spec);
bool decodeSpec(const std::string& text, Spec* spec, std::string* why);
// Why the launcher refuses the spec as user `user` with runtime root `root` (it never runs anything then), or empty.
std::vector<std::string> specRefusals(const Spec& spec, const std::string& user, const std::string& root);

// The lines back on the channel: the launcher's "back <rel> <content>" (a login the harness renewed), the server's
// "ok <rel> <stamp>" or "no <rel> <why>". Each field hex.
std::string backLine(const std::string& rel, const std::string& content);
std::string okLine(const std::string& rel, const std::string& stamp);
std::string noLine(const std::string& rel, const std::string& why);
struct Line {
    std::string kind, rel, value;
};
bool parseLine(const std::string& line, Line* out);

// Whether the last launch to leave an account takes its login file away: only when the server holds what the file
// holds (the server acknowledged it), else it stays for the next launch's Seed (models/AIUser.tla Leave).
bool takeAway(const std::string& fileStamp, const std::string& ackedStamp);

// A login's identity, for "did it change" (not a secret's hash for any security use): 64-bit FNV-1a, hex.
std::string stamp(const std::string& content);

// What a launch does with an account's login file, on its first holder (no other launch of the user holds the
// account): the server's copy (store, its stamp) against what lies in the harness home from an earlier launch
// (left, absent: no file) and the stamp that launch seeded (seeded, absent: none). Take: the server's copy is written
// over it. Keep: the file left is a renewal of what was seeded, the server's copy unchanged since (the server never
// got it back: a launch cut before it could send it): it is kept and sent back, never overwritten (a renewed token
// replaced by its older self would be spent twice). models/AIUser.tla Seed.
enum class Seed { Take, Keep };
Seed seedDecision(const std::string& storeStamp, const std::string* left, const std::string* seededStamp);

// ---- The switch-over (nexus-server ai-user) ----

// What the running server says about the AI now.
struct Busy {
    bool signInWaiting = false;          // a sign-in flow runs (any account: its login would land as the person)
    std::vector<std::string> working;    // the AI's sessions with a turn open, a driver starting or work waiting
};
// What the plan asks of the machine: a seam for the tests.
// The switch-over's folder walk (server/ai_tree.h), as the plans name it.
// The program verb (`nexus-server ai-tree`), answered before anything looks for a home: root runs it.
inline constexpr const char* kTreeVerb = "ai-tree";

enum class TreeOp {
    Give,     // the person's full-control ACL (inherited) the only allow entry, then the owner the user's, then nothing
              // for others; an object's ACL before it is printed (`acl` lines: the snapshot back restores)
    Take,     // the owner the person's again (mode & 0750), the ACL the snapshot's (stdin) or none; the user's links
              // inside removed, each printed as the command that makes it again
    Read,     // the user's read ACL (inherited): an old home it may read
    Unread,   // the user's ACL taken off
};

// The command the switch runs for one folder: `sudo -n <program> ai-tree <op> <args...> <dir>`.
//   give <user> <person> <dir> | take <user> <person> <group> <dir> | read <user> <person> <dir> |
//   unread <user> <person> <dir>
std::vector<std::string> treeArgv(const std::string& program, TreeOp op, const std::string& user,
                                  const std::string& person, const std::string& group, const std::string& dir);
const char* treeOpName(TreeOp op);

struct SwitchLook {
    std::function<bool(const std::string&)> userExists;
    std::function<bool(const std::string&, const std::string&)> inGroup;   // user, group
    std::function<bool(const std::string&)> isDirectory;
    std::function<bool(const std::string&)> exists;
    // Whether every directory above dir lets user pass (search), by its mode bits and the user's groups.
    std::function<bool(const std::string&, const std::string&)> reachable;
    // The first regular file under dir (not following links, not leaving its file system) with more than one link,
    // or empty. May be empty (no check).
    std::function<std::string(const std::string&)> hardLinked{};
    // The program the folder walk runs as (sudo -n <program> server ai-tree ...): this build's own.
    std::string program = "nexus-server";
};
struct SwitchPlan {
    std::string ai, user, person;
    bool back = false;
    std::vector<std::string> folders;    // made the user's (or, back, the person's again)
    std::vector<std::string> reads;      // old homes: read by the user, never written
    std::string copyMemoryFrom, copyMemoryTo;
    std::vector<std::vector<std::string>> commands;   // the commands of the stages, in order (sudo where it must be)
    // What the command does, in order (models/AIUser.tla). A switch: Hold (the running server holds the AI: its idle
    // drivers retired, their whole trees ended, none started until Release; refused while it is at work), the folder
    // walks (Run: the person's ACL before the owner, object by object, by descriptor: server/ai_tree.h), Apply
    // (ais.json), Release. Back: Hold, EndUser (every process of the user ended, until none is left), the walks back,
    // Apply, Release. Nothing of the AI runs while its folders are walked, and the walk follows no link either way.
    struct Stage {
        enum class Kind { Hold, EndUser, Run, Apply, Release } kind = Kind::Run;
        std::vector<std::string> argv{};
    };
    std::vector<Stage> stages;
    accounts::Registry after;
    std::vector<std::string> steps;      // every step in words, as plan prints them
    std::vector<std::string> refusals;
};
// The switch of ai to run as user on machine (this server's), for the person who runs the server (home: theirs).
// memoryTo: where to copy the AI's memory when it lives under the person's home (empty: refused, with the fix).
// Refused: an AI not in the registry or admin, a user that is not a Unix user name, is the person, is another AI's,
// is not on this machine or not in nexus-ai; a provider of the AI's accounts that cannot run as another user; a
// sign-in waiting or the AI at work (Busy); an AI folder under the person's home; a folder the user cannot reach.
SwitchPlan planSwitch(const accounts::Registry& before, const std::string& ai, const std::string& user,
                      const std::string& person, const std::string& home, const std::string& machine,
                      const std::string& memoryTo, const Busy& busy, const SwitchLook& look, bool macos);
// Back to the person: "unix_user" out of ais.json, then the AI's folders the person's again, the ACLs taken off (or put
// back as they were before the switch). finishUser: finish a back that stopped half way (the AI runs as the person
// already; its folders are taken back from finishUser).
SwitchPlan planBack(const accounts::Registry& before, const std::string& ai, const std::string& person,
                    const std::string& personGroup, const std::string& home, const std::string& machine,
                    const Busy& busy, const SwitchLook& look, bool macos, const std::string& finishUser = {});

// The AI's folders on this machine: its instance directories here, its memory directory (when on), its cairns.
std::vector<std::string> aiFolders(const accounts::Registry& registry, const std::string& ai, const std::string& home,
                                   const std::string& machine);

// The sudoers fragment that lets person start, as each of users, nexus's launcher and nothing else (installed as
// /etc/sudoers.d/nexus-ai, root-owned, 0440).
std::string sudoersText(const std::string& person, const std::string& root, const std::vector<std::string>& users);

bool under(const std::string& path, const std::string& dir);   // path is dir or inside it

} // namespace nexus::server::aiuser
