// One interpreter per host. All calls are made on its owning thread.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "policy/application.h"

struct NexusPolicyHost;

namespace nexus::policy {

class Host {
public:
    explicit Host(const char* side);
    ~Host();
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // The window starts its bundle reader before opening and adopts a ready program at frame boundaries.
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

    // Returns a JSON value, or an empty string and an actionable error on failure.
    std::string decide(const std::string& bundlePath, const char* event, const std::string& context, std::string& why);

private:
    NexusPolicyHost* host_;
    std::string initError_;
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
std::string accountCommand(Host& host, const std::string& path, const std::string& current,
    const std::vector<std::string>& linked, const std::string& command, std::string& why);
std::string accountAfterLimit(Host& host, const std::string& path, const std::string& current,
    const std::vector<std::string>& linked, const std::vector<std::string>& eligible, std::string& why);

// The process wall (policy/rules/server/wall.star, docs/policy.md "The process wall"): the directories nexus-server
// and everything it starts may read and write, and each harness's own state. Glenn, 2026-11-30: "by default it
// accesses the one work directory where the AIs are under, and tmp dirs and that's it".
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
// A harness's compaction (server.star decide "compaction", config.json "compaction", docs/policy.md "Compaction"):
// the one line every AI is told, in its turn, after its harness compacted its context (the same for every harness,
// Supervisor::compacted), and for `harness` (empty: none) the context size at which the harness compacts by itself and
// the share of its window past which the driver compacts at the next turn's start instead of in a turn (0: the
// harness's own, as every one where the policy says nothing).
struct Compaction {
    std::string note;
    std::uint64_t autoCompactTokens = 0;
    std::uint64_t boundaryPercent = 0;
};
constexpr std::size_t kMaxCompactionNoteBytes = 1024;
// A policy that fails, or answers anything but {note: text of 1 to kMaxCompactionNoteBytes bytes on one line,
// auto_compact_tokens: 0 or more, boundary_percent: 0 to 99}, gives no note, the harness's own compaction, and why.
Compaction compaction(Host& host, const std::string& path, const std::string& harness, std::string& why);

// The server policy's decide("process_wall"), then wallFloor on each list. A policy that fails or answers anything
// but {read, write, harness} lists of strings gives an empty wall and why: nothing is granted, never more.
ProcessWall processWall(Host& host, const std::string& path, const WallContext& context, std::string& why);
// What no policy can grant: a path that is not absolute and plain (no empty, `.` or `..` part, no trailing slash),
// holds a colon (the lists are colon-joined), is the root, is `home` or above it, or is in ~/.ssh, or in ~/.nexus
// anywhere but its server's builds and harness directories, or is ~/.config/nova-bus, in it or above it (nova-bus's mark there says its
// caller is nexus-server). Each dropped path goes to `dropped`.
std::vector<std::string> wallFloor(const std::vector<std::string>& paths, const std::string& home,
    std::vector<std::string>* dropped = nullptr);
// The wall of a driver started limited to its directory (`--limit cwd` in `argv`): writable, its own directory (`--cwd`),
// its `--write-dir`s and the temporary directories (`temp`); readable, those, its `--read-dir`s and the read-only part
// of `wall`; each only as far as `wall` already grants it; denied, its `--keep-out`s, even inside those. Never another AI's directory or the AIs' work root, which
// `wall` grants every driver. Any other driver's wall is `wall` itself.
ProcessWall limitedWall(const ProcessWall& wall, const std::vector<std::string>& argv,
    const std::vector<std::string>& temp);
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
// The variables a started process finds its wall in: each list colon-joined (tools/nova reads them).
inline constexpr const char* kWallReadVariable = "NEXUS_WALL_READ";
inline constexpr const char* kWallWriteVariable = "NEXUS_WALL_WRITE";
inline constexpr const char* kWallDenyVariable = "NEXUS_WALL_DENY";
std::string joinWall(const std::vector<std::string>& paths);

} // namespace nexus::policy
