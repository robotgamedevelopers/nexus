// The accounts and AIs nexus-server holds: the providers' accounts, the AIs, and each AI's links to the
// accounts it may run on (in link order, one of them its default, or none). docs/accounts.md is the files' schema, for
// the person or the AI who edits them; models/Accounts.tla is the model the hub's decisions are checked against.
//
// An account is a login with one provider (the harness its sessions run: "claude", later others). It is set up on its
// own, and its credentials live under ~/.nexus/server/accounts/<name>/, never in the registry. An
// AI links to any number of accounts, of any providers, and an account serves any number of AIs.
//
// Two files, each pretty-printed JSON a person can edit by hand (accounts.json and ais.json), with a "version"
// from the first release. Written by this code in one layout only: two-space indent, one field per line, keys in a
// fixed order, the lists in the order they hold, a trailing newline; so a save never reshuffles what a person wrote.
// Pure: text in, text out, no files.

#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::accounts {

// The version written for AIs and for accounts using the original fields. Version 1 upgrades to this.
// Version 2 added an account's "billing" and an AI's "limit" (docs/accounts.md, Versions): a version 1 file reads
// every account as billed by subscription and every AI as not limited, which is how nexus ran them then.
constexpr int kVersion = 2;
// accounts.json needs version 3 only when storing picker metadata or an on-use login.
constexpr int kAccountOptionsVersion = 3;

// How an account's sessions are paid for: a subscription's included usage, or the provider's API rate. A session on an
// API-billed account is always limited (AI::limit), whatever its AI says (docs/accounts.md, "limit").
enum class Billing { Subscription, Api };

// Count cap for all file versions. The expanded picker metadata and links also have a wire and decode
// budget, checked by sync::accountRosterProblem before a registry is published.
constexpr std::size_t kMaxAIs = 256;

struct Account {
    std::string name;
    std::string provider;
    Billing billing = Billing::Subscription;
    std::string label{};     // optional picker text; the name remains the account id and credential directory
    bool signInOnUse = false;
    std::string email{};     // configured address shown to linked windows; Claude verifies it during enrollment
    std::optional<unsigned> maxConcurrentTurns{}; // shared by all native Codex sessions on this account
    bool requiresVerifiedEmail() const { return provider == "claude" && !email.empty(); }
    bool operator==(const Account&) const = default;
};

// An instance of an AI: that AI running on one machine, from one working directory (rowan on studio in
// /Volumes/nova/ai/rowan, rowan on studio in a rocketnet checkout, rowan on the macbook). An AI's identity and its
// accounts are the AI's, shared by all its instances; a session belongs to one instance. The machine is a fleet
// host name, the one it runs on now: moving it is an ordinary edit.
struct Instance {
    std::string name;       // unique within its AI
    std::string machine;    // a host name, as `studio`
    std::string dir;        // an absolute path on that machine
    bool operator==(const Instance&) const = default;
};

// The sub-agents an AI runs at once when ais.json does not say, and the most ais.json may say.
inline constexpr unsigned kDefaultMaxSubagents = 1024;
inline constexpr unsigned kMostMaxSubagents = 1024;

struct AI {
    std::string name;
    std::vector<std::string> accounts;  // linked, in link order (the order a rotation goes through them)
    std::string preferred;              // the default account: one of `accounts`, or empty for none
    std::vector<Instance> instances{};  // in the file's order; the first is the AI's default instance
    // Limited: the AI's file tools and shell read and write only inside its instance's directory (the driver's sandbox,
    // docs/secrets.md "A limited AI"). True for an AI made now; an AI from before the field (a version 1
    // file, or the drivers file's) is false, as it ran then. Never false while the AI links an API-billed account.
    bool limit = true;
    // Admin: the AI that administers nexus and the fleet runs with no sandbox at all, on every harness (the driver
    // is started with `--no-sandbox`, docs/accounts.md "admin"). False unless the file says true; never true while
    // the AI is limited or links an API-billed account.
    bool admin = false;
    // Retire at idle: a driver of this AI adopted from an older build by a swap is retired at its next idle point, so
    // the next prompt starts one of the server's build (docs/builds.md, "The swap"). True unless the file says
    // "retire_at_idle": false, which keeps such a driver until it ends of itself (`nexus-server stale` lists it).
    bool retireAtIdle = true;
    // Memory: the directory the AI's memory is in, the same on every account it runs on (docs/accounts.md, "Where an
    // AI's memory lives"): an absolute directory that already exists, such as the memory folder an AI kept before
    // nexus. Empty unless the file says: nexus's own place for it, ~/.nexus/server/ais/<name>/memory.
    std::string memory{};
    // Memory on or off for this AI (docs/one-home.md, "No memory"): ais.json's "memory": false turns it off, "memory":
    // true (or a directory) on, whatever the file's top-level "memory" says; absent, the top-level setting holds.
    // Off: no memory directory is made, given or loaded, and the harness's own memory is turned off (--no-memory).
    std::optional<bool> memoryOn{};
    // Cairns: the directory of the AI's own Cairn store (the nova-cairn layout: sessions/, entries/, log.jsonl), as the
    // cairns/ of its own repository in its home (docs/one-home.md). Given, nexus_cairn writes each nexus session there as
    // the session "nexus-<id>"; empty, the notes stay in nexus's per-session store, as before.
    std::string cairns{};
    // Old homes: the places the AI lived before its home under "home_root" (its old checkout, its old workspace), which
    // a limited AI may read, never write, while it moves its own things across (docs/one-home.md). The list only
    // shrinks as the AI says it is done with each (nexus-server home moved). In the file's order.
    std::vector<std::string> oldHomes{};
    // ais.json's "max_subagents" for this AI: how many sub-agents it may run at once, on every harness that has a
    // setting for it (docs/accounts.md, "How many sub-agents an AI runs"). Absent: the file's top-level value, else
    // kDefaultMaxSubagents.
    std::optional<unsigned> maxSubagents{};
    bool operator==(const AI&) const = default;

    const Instance* instance(std::string_view instanceName) const;
};

struct Registry {
    std::vector<Account> accounts;      // in the file's order
    std::vector<AI> ais;        // in the file's order
    // ais.json's "limit_keeps_out": more directories a limited AI is kept out of, on top of the ones the
    // driver always keeps out (the home directory and the places people keep files: docs/accounts.md "limit"), as a
    // second data volume. It only adds: nothing here makes a limited AI read more. In the file's order.
    std::vector<std::string> keepsOut{};
    // ais.json's "home_root": the directory every AI's home is in, <home_root>/<name> (docs/one-home.md). Empty unless
    // the file says: the server's HOME with "/nexus" (aiHomeRoot, src/server/home.h). One value, so moving every home
    // to another disk is this edit and a copy (docs/one-home.md, "Moving the homes").
    std::string homeRoot{};
    // ais.json's top-level "memory": false: memory off for every AI that does not say "memory": true or name a
    // directory (docs/one-home.md, "No memory"). True unless the file says false: a new install's AIs each get an
    // empty memory directory of their own, which they may use or not.
    bool memoryDefault = true;
    // ais.json's top-level "max_subagents": the sub-agents an AI runs at once when it does not say. Absent:
    // kDefaultMaxSubagents.
    std::optional<unsigned> maxSubagentsDefault{};
    bool operator==(const Registry&) const = default;

    const Account* account(std::string_view name) const;
    const AI* aiNamed(std::string_view name) const;
    AI* aiNamed(std::string_view name);
    // Whether the AI's memory is on: its own "memory" setting, else the file's.
    bool memoryOn(std::string_view aiName) const;
    // How many sub-agents the AI runs at once: its own "max_subagents", else the file's, else kDefaultMaxSubagents.
    unsigned maxSubagents(std::string_view aiName) const;
    // Whether the AI links to the account.
    bool linked(std::string_view aiName, std::string_view account) const;
};

// An account's or an AI's name: 1 to 64 letters, digits, '-', '_' or '.', not starting with '.' or '-' (the Claude
// driver's rule for an account, drivers/claude/src/account.ts). A provider's: 1 to 32 lowercase letters, digits or '-'.
bool isName(std::string_view name);
// The name an AI added with none gets (docs/accounts.md, "An AI's name"): the product a person knows its harness by
// (product_names.h productName: Claude, ChatGPT, Gemini, Grok, Muse; "AI" for another), and when an AI of that name is
// there, "<Product>-2", "-3" ... the first one free. Always a name isName takes. A name is there when an AI's name is
// it in any case (an AI "claude" and a new "Claude" would share ~/NexusWorkspaces/claude on a Mac's disk, which ignores
// case), and the product itself is there when the primary conversation runs that harness (primaryHarness): its tab
// is called it, and setup's workspace for it is ~/NexusWorkspaces/<harness>.
std::string defaultAIName(const Registry& registry, std::string_view harness, std::string_view primaryHarness = {});
bool isProvider(std::string_view provider);
// Optional display labels and email addresses are single lines of up to 254 bytes.
bool isAccountText(std::string_view value);
// A machine's name: 1 to 253 letters, digits, '-' or '.', not starting with '-' or '.' (a host name, never an address with a
// user or a port). A directory: an absolute path, of printable characters, at most 4096 bytes.
bool isMachine(std::string_view machine);
bool isDir(std::string_view dir);

// Why the registry is not consistent, each problem with what to change and in which file; empty when it is: names and
// providers well formed, no name twice, every link to an account set up and each once, every default linked, every instance named once
// within its AI, on a machine, in an absolute directory, no AI with "limit": false linked to an account
// billed at API rate, and each "limit_keeps_out" directory absolute, not the root, and there once.
std::vector<std::string> problems(const Registry& registry);

// The files' text, in the one layout this code writes.
std::string accountsText(const Registry& registry);
std::string aisText(const Registry& registry);

// What reading a file found.
struct Read {
    bool ok = false;
    std::vector<std::string> errors;   // each "<path>:<line>: <what is wrong>; <what to change>"
    int version = 0;                   // the version the file said
    bool upgraded = false;             // older than kVersion (or its list under the old key), read as kVersion
};

// Reads the accounts file's `text` (`path` for the errors) into registry->accounts, or the AIs file's into
// registry->AIs (and its "limit_keeps_out" into registry->keepsOut). An empty or missing file (text empty) reads
// as none. Refused, with every error found: text that
// is not JSON (with the line where reading stopped), an unsupported version or one that is not a whole number, a field
// unknown or of the wrong kind, a name or provider malformed, more than kMaxAIs AIs (in any version).
// Consistency across the two files is problems()'s.
// In a version 1 AIs file, an AI without "limit" reads unlimited (it ran so) only when `committed` is null (the
// committed files themselves are being read) or names it; an AI `committed` does not hold, such as one added by
// hand while the file is still version 1, reads limited.
Read readAccounts(std::string_view text, const std::string& path, Registry* registry);
Read readAIs(std::string_view text, const std::string& path, Registry* registry,
                 const Registry* committed = nullptr);

// The accounts the server picks, from those signed in (`up`):
// the AI's next signed-in linked account after `current`, in link order and cycling round, never `current`;
// empty when there is none (a rotation, at a usage limit).
std::string nextUp(const Registry& registry, const std::set<std::string>& up, std::string_view aiName,
                   std::string_view current);
// Where a session of the AI goes when its account is no longer linked to it: the AI's default when signed in,
// else its first signed-in linked account, else none (empty).
std::string landing(const Registry& registry, const std::set<std::string>& up, std::string_view aiName);

// Whether a session of `aiName` on `account` (empty: none) runs limited, decided when its driver starts: when the
// AI is limited, or the account is billed at API rate, or the registry is not there or does not hold the AI
// (deny-leaning: an AI nexus cannot read a "limit" for is limited). models/Accounts.tla `Eff` and `Start`
// (ApiAlwaysLimited, NeverWeakerThanAI; tests/accounts/accounts_walk.cpp binds it).
bool limitedFor(const Registry* registry, std::string_view aiName, std::string_view account);
// Whether a session of `aiName` on `account` runs with no sandbox: only when the registry holds the AI with "admin":
// true, the AI is not limited, and the account (if any) is one accounts.json holds, billed by subscription.
// Deny-leaning: anything it cannot read is not admin.
bool adminFor(const Registry* registry, std::string_view aiName, std::string_view account);

// The Mock provider (product_names.h kMockHarness) is for testing nexus itself, never for a person: a server serves it
// only when its config says `mock-provider on` (docs/mock.md, "The Mock provider"). withoutMock takes out of
// `registry` every account of the Mock provider, unlinks it from every AI (and clears it as a default), and takes out
// every AI that linked accounts and is left with none, so that no tab of it is shown. Returns what it took out, one
// line each (empty when the registry held no Mock), for the log and the config repository's commit.
std::vector<std::string> withoutMock(Registry* registry);
// An AI's name as one seat: ASCII A-Z folded to a-z (never the locale's), and trailing dots and spaces dropped,
// which Windows (NTFS, and Win32 paths) drops too, so "Rowan", "rowan" and "rowan." are one home on a
// case-insensitive or Windows volume, one key name and one OS user.
std::string foldName(std::string_view name);
// The AIs that fold (foldName) onto another AI's name, one line each, naming both. In each group the admin is kept,
// else the first listed; the others are refused. Not a problem of the files (problems() does not list them): one
// bad line never stops the rest of the roster.
std::vector<std::string> caseClashes(const Registry& registry);
// Takes the AIs caseClashes refuses out of `registry` (into `refused`, if given) and says each, as caseClashes.
std::vector<std::string> withoutCaseClashes(Registry* registry, std::vector<AI>* refused = nullptr);
// Why: the words of the commit that takes the Mock provider out, and of each line that says what was taken out.
inline constexpr std::string_view kMockTakenOut =
    "the Mock provider is for testing nexus itself, and this server's config does not say mock-provider on (docs/mock.md)";

// The words of a billing in the files ("subscription", "api").
std::string_view billingName(Billing billing);

// What changed from `before` to `after`, one line each, for the apply's report (empty when nothing did).
std::vector<std::string> changes(const Registry& before, const Registry& after);

} // namespace nexus::accounts
