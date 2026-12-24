// One interpreter per host. All calls are made on its owning thread.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "policy/application.h"
#include "policy/wall_floor.h"

struct NexusPolicyHost;

namespace nexus::policy {

// True when installed, false with no error when a local apply won the race.
bool publishServerBundle(const std::string& home, const std::string& expected, std::string& why);

class Host {
public:
    explicit Host(const char* side);
    ~Host();
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // The window starts its bundle reader before opening and adopts a ready program at a frame or desktop policy tick.
    void watch(const std::string& path);
    uint64_t refresh();
    // Adopt the bundle at path now, with the person's customization layer beside it (ui-layer.json), as the watcher
    // would at its next read (for a caller with no watcher: tests, no thread and no time). The new generation, or 0 and
    // why when it does not compile (the program in use stays).
    uint64_t adopt(const std::string& path, std::string& why);
    // The same with the layer's text given in place of the file beside the bundle: a change checked before it is
    // written (ui_layer.h).
    uint64_t adoptLayer(const std::string& path, const std::string& layer, std::string& why);
    // Go back to the program in use before the last one adopted, when the window finds the new one's answer invalid:
    // a bad edit is refused whole and the last good program stays. False when there is none to go back to.
    bool reject();
    // The window's verdict on the program in use: taken, or refused and why. Written beside its bundle as
    // policy.verdict.json, with the bundle's stamp, so `nexus-policy apply client` tells whoever made the edit (the owner,
    // 2026-12-04: "yes. if you can't update it, you fall back and try again."). Call it before reject(). Empty, or why
    // the file could not be written; nothing when the program is the packaged rules.
    std::string verdict(bool applied, const std::string& why);

    // Returns a JSON value, or an empty string and an actionable error on failure.
    std::string decide(const std::string& bundlePath, const char* event, const std::string& context, std::string& why);
    // How many decisions this host has been asked for: the seam a test counts Starlark evaluations through.
    uint64_t decisions() const { return decisions_; }

private:
    NexusPolicyHost* host_;
    std::string initError_;
    uint64_t decisions_ = 0;
};

// A plan is validated in full before the caller executes its first command.
bool messagePlan(Host& host, const std::string& path, bool client, const char* intent,
    const MessageState& state, MessagePlan& out, std::string& why);

// Human-facing application replies are formatted by the fork, never by the transport.
std::string noticeText(Host& host, const std::string& path, const std::string& kind,
    const std::map<std::string, std::string>& fields);

// How long a turn runs before its end wants the person (sync/attention.h): the server policy's
// decide("long_turn_seconds"), config.json attention.long_turn_seconds. 0 turns it off; a policy that fails or answers
// anything but a whole number from 0 to one day reads kDefaultLongTurnSeconds.
constexpr int kDefaultLongTurnSeconds = 120;
int longTurnSeconds(Host& host, const std::string& path);

// How long what is known of an account's credits is used again without asking (sync/credit_checks.h): the server
// policy's decide("credits_reuse_seconds"), config.json credits.reuse_seconds. Scrubbing back to an account within it
// shows its state at once. It never makes a lookup more often than once per five minutes (that is the rule, not a
// setting); 0 uses nothing again. A policy that fails or answers anything but a whole number from 0 to one day reads
// kDefaultCreditsReuseSeconds.
constexpr int kDefaultCreditsReuseSeconds = 300;
int creditsReuseSeconds(Host& host, const std::string& path);
// The server's timers and limits (policy/limits.h): the server policy's decide("server_limits"), the object of
// config.json "server_limits" with the keys it names, as JSON text. Empty with `why` set when the policy fails;
// parseServerLimits says whether the keys and values are good.
std::string serverLimitsJson(Host& host, const std::string& path, std::string& why);

// How the server keeps each harness up to date (server/harness_update.h): the server policy's
// decide("harness_updates"), config.json harness_updates. `everySeconds`, a whole number from 0 (no check on a timer)
// to a year, between checks of each harness; `pins`, harness to the version it stays on, never updated. A policy that
// fails reads the defaults (a day, no pins) and says why; a value out of range or of the wrong kind reads its default.
struct HarnessUpdates {
    std::uint64_t everySeconds = 86400;
    std::map<std::string, std::string> pins;
};
HarnessUpdates harnessUpdates(Host& host, const std::string& path, std::string& why);

// /merge (docs/merge.md, sync/merge.h): the server policy's decide("merge"), config.json "merge". `ranking`, per
// harness, its model patterns and effort levels, each lowest to highest (sync::merge::Ranking); a harness it does not
// name has none, and a merge on it is refused. `inputBytes`, the most bytes of merged transcript the one summary pass
// is given (cut from the oldest end), a whole number from 4096 to 900000 (under the driver protocol's line limit). A
// policy that fails reads no rankings and the default budget, and says why.
struct MergeRanking {
    std::vector<std::string> models;
    std::vector<std::string> efforts;
    std::vector<std::string> variants{};    // substrings that rank a model above its plain self ("[1m]"), lowest first
    std::string defaultModel{};             // what a session with no model of its own runs, when the catalog does not say
    std::string defaultEffort{};            // likewise its effort
};
struct MergeSettings {
    std::map<std::string, MergeRanking> ranking;
    std::uint64_t inputBytes = 480000;
};
MergeSettings mergeSettings(Host& host, const std::string& path, std::string& why);

// An empty Enter while the AI works with prompts queued (sync::ActionKind::TakeQueue): the server policy's
// decide("take_queue") says whether the open turn stops and the queue goes as the next turn's one prompt, and the text
// that joins the queued prompts (config.json take_queue_join, a blank line by default). True with `join` set: take the
// queue. False with `why` empty: the policy leaves the AI as it is. False with `why` set: the policy failed, and why.
bool takeQueue(Host& host, const std::string& path, bool turnOpen, std::size_t queued, std::string& join,
    std::string& why);

int textZoom(Host& host, const std::string& path, int current, int delta, int low, int high);
// Returns an empty string when the bundle disables the fallback or returns an invalid model.
std::string modelAfterLimit(Host& host, const std::string& path, const std::string& aiName,
    const std::string& account, const std::string& model);
// Whether a model limit switches the session to modelAfterLimit's model by itself, the interrupted work going on there
// at once (decide("switch_model_after_limit"), same context; stock: config.json fable_fallback_auto, true: Glenn,
// 2026-12-02, "If you are out of fable on Claude, please automatically switch to opus."). False: the person's choice
// is offered, as before. A policy that fails or answers anything but a bool reads false.
bool switchModelAfterLimit(Host& host, const std::string& path, const std::string& aiName,
    const std::string& account, const std::string& model);
std::string accountCommand(Host& host, const std::string& path, const std::string& current,
    const std::vector<std::string>& linked, const std::string& command, std::string& why);
std::string accountAfterLimit(Host& host, const std::string& path, const std::string& current,
    const std::vector<std::string>& linked, const std::vector<std::string>& eligible, std::string& why);

// The process wall (policy/rules/server/wall.star, docs/policy.md "The process wall"): the directories nexus-server
// and everything it starts may read and write, and each harness's own state. Glenn, 2026-11-30: "by default it
// accesses the one work directory where the AIs are under, and tmp dirs and that's it".
// Every directory an AI's tools write, colon-joined (Drivers::wallEnv, then the launcher, policy/ai_identity.py): the one
// list a configured directory must lie strictly inside none of, at every layer.
inline constexpr const char* kAIWritersVariable = "NEXUS_AI_WRITERS";
struct WallContext {
    std::string home;                       // the home directory
    std::vector<std::string> aiDirs;        // each AI's own directory on this machine
    std::vector<std::string> temp;          // TMPDIR, the login's temporary directory, /tmp and /private/tmp
    std::vector<std::string> install;       // this build's own directory
    std::vector<std::string> harnessState;  // the harnesses' own state (their sign-in), ~/.nexus/server/harness
};
struct ProcessWall {
    std::vector<std::string> read, write, harness;
    std::vector<std::string> deny; // never readable or writable, even inside a grant (a limited AI's keep-outs)
};
// The server policy's decide("process_wall"), then wallFloor on each list. A policy that fails or answers anything
// but {read, write, harness} lists of strings gives an empty wall and why: nothing is granted, never more.
ProcessWall processWall(Host& host, const std::string& path, const WallContext& context, std::string& why);
// What no policy can grant: a path that is not absolute and plain (no empty, `.` or `..` part, no trailing slash),
// holds a colon (the lists are colon-joined), is the root, is `home` or above it, or is in ~/.ssh, or in ~/.nexus
// anywhere but its server's builds and harness directories, or is ~/.config/nova-bus, in it or above it (nova-bus's mark there says its
// caller is nexus-server). Each dropped path goes to `dropped`.
std::vector<std::string> wallFloor(const std::vector<std::string>& paths, const std::string& home,
    std::vector<std::string>* dropped = nullptr, bool forWrite = false);
// The temporary directory of the AI working in `cwd`, inside `tmpRoot` (the server's TMPDIR, resolved): a directory of
// its own, `nexus-ai-<cwd's name>-<8 hex of cwd>`, never /tmp, /private/tmp or the login's whole temporary directory,
// which every process of the login writes and other AIs' and the person's files sit in (owner's security sweep,
// 2026-11-30: a stale scratchpad there held the person's keys, readable by every AI). Empty when either is not absolute.
std::string aiTemp(const std::string& tmpRoot, const std::string& cwd);
// The wall of every driver but an AI configured admin (`--no-sandbox`, which keeps `wall`), limited or not (an
// allow-list; owner, 2026-11-30): writable, its own
// directory (`--cwd`), its `--write-dir`s (each an extra directory named in ais.json for that AI) and the temporary
// directories (`temp`); readable, those, its `--read-dir`s and the read-only part of `wall`; each only as far as
// `wall` already grants it; denied, its `--keep-out`s, even inside those. Never another AI's directory or the AIs'
// work root, which `wall`, the server's own, holds. The server passes as `temp` the AI's own temporary directory
// (aiTemp) alone.
//
// Each configured directory (`--write-dir`, `--read-dir`) is granted only when configuredDirRefusal finds nothing,
// checked against `home` and `writers` (every AI's directory and the temporary directories, each a place an AI's tools
// write); each refused one goes to `refused` with why, and the server does not start a driver with one (Drivers).
ProcessWall limitedWall(const ProcessWall& wall, const std::vector<std::string>& argv,
    const std::vector<std::string>& temp, const std::string& home, const std::vector<std::string>& writers,
    std::vector<std::string>* refused = nullptr);
// `argv` without each `--read-dir` or `--write-dir` pair that limitedWall refused (`refused`, "<flag> <dir> <why>"): the
// server starts the driver without them, since a driver grants the directories its argv names itself.
std::vector<std::string> withoutRefusedDirs(const std::vector<std::string>& argv, const std::vector<std::string>& refused);
// Why an AI's configured directory (ais.json writable_dirs or readable_dirs) is not granted, or empty when it is. The
// wall names it and every layer under it resolves the name, so it must be an existing directory that is its own real
// path (no link in any component), the home directory or above it never, not on the floor (kWallFloorStores, policy/wall_floor.txt; wallFloor),
// inside one of `roots` (the server's wall, by name or as it resolves), and not strictly inside one of `writers`, whose
// writer could rename it and put a link in its place. One written (`forWrite`) is also owned by the person nexus runs
// as, as every directory the wall grants to write is (grantRootRefusal).
std::string configuredDirRefusal(const std::string& path, const std::vector<std::string>& roots, const std::string& home,
    const std::vector<std::string>& writers, bool forWrite);
// The wall of a driver that is not the admin's (no `--no-sandbox` in `argv`) never writes the admin AI's directories
// (`adminDirs`, ais.json "admin"): the admin runs with no sandbox, so what another AI wrote there (its standing
// instructions, a repository's metadata) would run as the person. A write directory that is one of them or inside one
// is dropped; one that holds one (the AIs' work root above them) becomes read only, the AIs' own directories in it
// staying writable as their own entries. Not a temporary directory, the driver's own `--cwd`, or a directory that is
// `home` or above it (no admin directory is taken as that wide). Readable as before.
ProcessWall adminKeptOut(const ProcessWall& wall, const std::vector<std::string>& argv,
    const std::vector<std::string>& adminDirs, const std::vector<std::string>& temp, const std::string& home);
// Why a driver that is not the admin's (no `--no-sandbox` in `argv`) may not start, or empty when it may: its `--cwd`
// is `home` or a folder that holds it (compared as the file system resolves them). Its wall would then hold the
// rest of the home directory beside its own files, so every AI but the admin works in a directory of its own.
std::string workDirRefusal(const std::vector<std::string>& argv, const std::string& home);
// A directory the wall grants an AI to write (its own directory, its memory directory, its temporary directory, a
// configured write directory) is granted by its name at every start, and whoever writes inside a directory could once
// move it and leave a link at its name. So one is granted only while it is the directory itself: no link at its name
// or in its path (its own real path), a directory, owned by the person nexus runs as. Never resolved to what a link
// names and granted as that.
//
// Whether the path `named` is its own real path when the file system resolves it to `real`: the same, or on macOS
// (`mac`) the same but for the system's own links at the root (/tmp, /var and /etc, each in /private) and the case of
// its letters, which name the same directory there.
bool isOwnRealPath(const std::string& named, const std::string& real, bool mac);
// Where `named` resolves to `real` only by macOS's aliases and the case of its letters: whether any component of the
// name is a symbolic link (or is not there). Every component, not only those whose case differs: on a volume that tells
// case apart a link in a component of the same case can lead into a directory spelled in another case (p/q a link to
// P/q), which the compare alone would take for the name. grantRootRefusal refuses such a name.
bool caseLinkIn(const std::string& named, const std::string& real);
// Why `path` is not granted as such a directory, or empty: it is a symbolic link, is not a directory, belongs to a user
// other than `owner`, or is not its own real path (isOwnRealPath). Empty with `missing` set when nothing is there: the
// layer that makes or refuses a directory that is not there says so itself.
std::string grantRootRefusal(const std::string& path, unsigned owner, bool* missing = nullptr);
// Why a driver that is not the admin's (no `--no-sandbox` in `argv`) may not start, or empty when it may: its `--cwd`
// or its `--memory-dir` is there and is refused by grantRootRefusal for `owner`. The sentence names the directory, the
// reason and what to do.
std::string grantRootsRefusal(const std::vector<std::string>& argv, unsigned owner);
// The variables a started process finds its wall in: each list colon-joined (tools/nova reads them).
inline constexpr const char* kWallReadVariable = "NEXUS_WALL_READ";
inline constexpr const char* kWallWriteVariable = "NEXUS_WALL_WRITE";
inline constexpr const char* kWallDenyVariable = "NEXUS_WALL_DENY";
std::string joinWall(const std::vector<std::string>& paths);
// NEXUS_AI_WRITERS's value (kAIWritersVariable): `writers`, each once, colon-joined. A writer that is not an absolute
// path, or holds ':', the list's separator (which would split it into other paths), cannot be named in it: it goes to
// `left` with why, so the server says so (Drivers::wallEnv) and none is left out silently. An empty entry (no
// temporary directory) is none.
std::string aiWritersList(const std::vector<std::string>& writers, std::vector<std::string>* left);

} // namespace nexus::policy
