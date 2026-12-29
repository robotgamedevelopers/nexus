// Row 1.16 (t-sp-instructions), part 1: the roster's per-AI settings, as each AI's driver starts with them.
//
// v1.0.80 reads them from ais.json and accounts.json (src/accounts/registry.cpp) and hands them to the driver it
// starts for the AI (src/server/drivers.cpp:752-760 and :1029-1037, src/server/home.cpp):
//   limited        the AI's "limit", always for an account that is API-billed or that accounts.json does not name
//                  (accounts::limitedFor, registry.cpp:1054-1068); the admin seat is never limited, which the driver
//                  manager decides from the vault seat at each start, never from here
//   max sub-agents the AI's "max_subagents", else the file's top-level one, else 1024 (Registry::maxSubagents,
//                  registry.cpp:313-317; home.cpp addMaxSubagents)
//   memory         on unless the AI's "memory" (or, when it says none, the file's top-level "memory") is false; a
//                  directory the AI's "memory" names, else nexus's own place for it, ~/.nexus/server/ais/<AI>/memory
//                  (Registry::memoryOn, registry.cpp:319-323; home.cpp aiMemoryDir and addMemory). Off is
//                  --no-memory: the harness's own memory is turned off too
//   read dirs      the AI's "old_homes" not yet marked done in <home root>/<AI>/.old-homes-done, and only those that
//                  are directories now (one_home.cpp oldHomesReadable; home.cpp oldHomesGranted), for every harness
//                  (home.cpp takesReadDirs)
//   keep-outs      the file's top-level "limit_keeps_out" (Drivers::keepsOut, drivers.cpp:795-798)
//   home           the directory the AI works in: its default instance's "dir" (its first instance; a session names
//                  none), when that instance's "machine" is this one, compared without case with the server's machine
//                  name and host name (drivers.cpp:713-726, home.cpp sameMachine); the default home of an AI added
//                  with every default, ~/NexusWorkspaces/<AI>, is made when missing (drivers.cpp:2429-2440,
//                  ai_health.cpp defaultHome and makeDefaultHome). Claude files its transcripts by this directory,
//                  so a session carried over from v1 resumes only here. An AI with no instance works where v2 puts
//                  it (<state>/work/<AI>), as v1's drivers file put it.
// Model and effort are the session's own (v1's SessionInfo model and effort, drivers.cpp:1029-1030; v2's
// SessionConfig model and effort, set by /model and /effort and kept with the session), never the roster's.
#pragma once

#include "app/drivers/sessions.h"
#include "app/migration/v1_types.h"

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// v1's names under the login's home (src/server/home.h kAIsUnderHome, kHomeRootUnderHome, kOldHomesDone).
inline constexpr std::string_view kAisUnderHome = ".nexus/server/ais";
inline constexpr std::string_view kHomeRootUnderHome = "nexus";
inline constexpr std::string_view kOldHomesDone = ".old-homes-done";
// v1 reads at most this much of the done file (src/server/one_home.cpp readSmallFile).
inline constexpr std::size_t kOldHomesDoneMaxBytes = 64u * 1024u;

// What ais.json and accounts.json say of one AI, before any path is resolved against the login's home.
struct RosterAiSettings {
    bool limited = true;             // on its default account
    bool ai_limit = true;            // the AI's own "limit": limited on every account
    unsigned max_subagents = drivers::kDefaultMaxSubagents;
    bool memory_on = true;
    std::string memory_dir;          // the AI's own "memory" directory; empty: nexus's own place for it
    std::vector<std::string> old_homes;
    std::vector<std::string> keeps_out;
    std::string cairns_dir;          // the AI's own "cairns" store (home.cpp aiCairnsDir); empty: it names none
    std::string home_root;           // ais.json "home_root"; empty: <login home>/nexus
    std::vector<migration::V1Instance> instances;  // the AI's "instances", the first its default
};

// v1's default home for an AI added with every default (src/server/ai_health.cpp defaultHome).
inline constexpr std::string_view kDefaultHomeUnderHome = "NexusWorkspaces";

// The login's stores no AI's wall reaches (v1.0.80 src/policy/wall_floor.h kWallFloorStores): an old home that is,
// holds or lies inside one is refused.
inline constexpr std::string_view kOldHomeFloorStores[] = {
    ".ssh", ".nexus", ".config/nova-bus", ".config/nova-secrets", ".local/share/nova", "Library/Keychains",
    ".config/gh", ".git-credentials", ".config/git/credentials", ".netrc", "_netrc", ".config/sops", ".gnupg",
    ".aws", ".azure", ".config/gcloud", ".docker", ".kube", ".npmrc", ".pypirc", ".cargo/credentials",
    ".cargo/credentials.toml", ".codex", ".claude", ".claude.json", ".gemini", ".grok", ".config/muse",
    ".local/share/muse",
};

// Whether `name` is a machine name v1 takes (src/accounts/registry.cpp isMachine): 1 to 253 letters, digits, '-'
// or '.', not starting with '-' or '.'.
[[nodiscard]] bool is_machine_name(std::string_view name);

// The machine this server is, for an AI's instance to run here (src/server/home.cpp:329-335 serverMachine,
// server.cpp:746-748): the configured name, else the host name up to its first dot ("studio.local" is "studio"),
// else none when that is not a machine name.
[[nodiscard]] std::string server_machine(std::string_view configured, std::string_view host_name);

// Whether an instance's "machine" is this one: equal without case to the machine name or the host name, neither
// empty (src/server/home.cpp sameMachine).
[[nodiscard]] bool same_machine(std::string_view machine, std::string_view self, std::string_view host_name);

// The settings of reg.ais[index], whose account is `account` (empty when it has none).
[[nodiscard]] RosterAiSettings roster_ai_settings(const migration::V1Registry& reg, std::size_t index,
                                                  std::string_view account);

// v1's accounts::limitedFor for a session of the AI on `account`, which need not be its default: `subscriptions` are the
// accounts accounts.json names that are not API-billed.
[[nodiscard]] bool roster_limited(const RosterAiSettings& s, const std::vector<std::string>& subscriptions,
                                  std::string_view account);

// v1's home root (home.cpp aiHomeRoot): ais.json's "home_root", else <login home>/nexus; empty with neither.
[[nodiscard]] std::string ai_home_root(const RosterAiSettings& s, std::string_view login_home);

// nexus's own place for an AI's memory under `login_home` (home.cpp aiMemoryDir; memory.ts defaultMemoryDir).
[[nodiscard]] std::string default_memory_dir(std::string_view login_home, std::string_view ai_name);

// The old homes still to be read (home.cpp oldHomesGranted): those not listed in `done_text`, one directory a line,
// compared with surrounding white space and trailing slashes removed.
[[nodiscard]] std::vector<std::string> old_homes_granted(const std::vector<std::string>& old_homes,
                                                         std::string_view done_text);

// What the roster's settings are resolved against, the same for every AI of one open.
struct RosterContext {
    std::string login_home;              // the person's login home (EngineConfig::login_home)
    std::string machine;                 // server_machine(): the configured name, else the short host name
    std::string host_name;               // the whole host name
    // Every directory an AI writes: each AI's home, every stored session's directory, each AI's memory directory
    // (memory on), the wall's tmp and the login's temporary directories.
    std::vector<std::string> writers;
};

// The AI's home from its roster entry: its default instance's "dir" when that instance is on this machine, else
// empty (the caller's place for it, <state>/work/<AI>).
[[nodiscard]] std::string roster_home(const RosterAiSettings& s, const RosterContext& ctx);

// The instance a session belongs to (v1 instanceOf, drivers.cpp:768-777, and hub.cpp:3463-3495): the one named, or the
// AI's default, its first, when none is named or the one named is gone. nullptr when the AI has none.
[[nodiscard]] const migration::V1Instance* instance_of(const RosterAiSettings& s, std::string_view name);

// The AI's memory directory from its roster entry: the one ais.json names, else nexus's own place under
// `login_home`; empty with memory off (or no login home and none named).
[[nodiscard]] std::string roster_memory_dir(const RosterAiSettings& s, std::string_view ai_name,
                                            std::string_view login_home);

// The AI's home made ready and by its real path: roster_home(), the default home ~/NexusWorkspaces/<AI> made when missing
// (every level 0700, as v1's makeDefaultHome, ai_health.cpp:396-406). By its real path, since the wall
// grants real directories only and a harness files its conversations by the real path. Empty as roster_home() is.
[[nodiscard]] std::string ready_home(const RosterAiSettings& s, std::string_view ai_name, const RosterContext& ctx,
                                     std::vector<std::string>* notes = nullptr);

// The login's temporary directories, as v1's wall counts them among the places an AI writes (src/server/drivers.cpp
// wallTemp): $TMPDIR as given and resolved (with its parent when it is a macOS per-login .../T), /tmp, /private/tmp.
[[nodiscard]] std::vector<std::string> login_temp_dirs(const char* tmpdir);

// Why an old home is not granted, or empty (v1.0.80 src/policy/host.cpp:825-861 configuredDirRefusal, read only): not
// a plain absolute path; not an existing directory; not its own real path (a link in it would grant what it names);
// the home directory or one holding it; one of kOldHomeFloorStores under the home, or holding or inside one; inside
// a directory an AI writes (it could rename it and put a link in its place). v1's last two checks, the wall's floor
// and the process wall's roots, are the v2 wall's own (PlatformWallEnforcer::validate_policy_paths and the plan).
[[nodiscard]] std::string old_home_refusal(const std::string& path, std::string_view login_home,
                                           const std::vector<std::string>& writers);
// The place checks of old_home_refusal alone (the home, the login's stores, the writers), with no file system read
// but the home's and writers' resolved spellings. Each of the path, the home and the writers is compared with macOS's
// /System/Volumes/Data prefix taken off, so the data volume's second spelling cannot slip past a check.
[[nodiscard]] std::string old_home_place_refusal(const std::string& path, std::string_view login_home,
                                                 const std::vector<std::string>& writers);

// Sets cfg's limited, max_subagents, memory_dir, memory_off, read_dirs, keep_out and (when the AI's default instance
// is on this machine) project_dir from `s` for `ai_name`, as v1's driver would start with them.
// - Memory: the directory ais.json names (never made), else nexus's own place, made when missing with every level
//   made owner only (0700), as v1's drivers make it (memory.ts openMemoryDir, mkdir recursive mode 0700). With no
//   login home, memory on and no directory named, the AI starts with no memory directory (and memory not off).
// - Old homes: those not listed in <home root>/<AI>/.old-homes-done and not refused by old_home_refusal; each one
//   left out adds a line to `notes`.
// - Home: the default instance's "dir" when that instance is on this machine (the default home ~/NexusWorkspaces/<AI>
//   made when missing, every level 0700, as v1's makeDefaultHome, ai_health.cpp:396-406); an instance on another
//   machine leaves cfg.project_dir as the caller set it and adds a line (v1 started no driver there).
void apply_roster_settings(const RosterAiSettings& s, std::string_view ai_name, const RosterContext& ctx,
                           drivers::SessionConfig& cfg, std::vector<std::string>* notes = nullptr);

} // namespace nexus::app::engine
