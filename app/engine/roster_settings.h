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
    bool limited = true;
    unsigned max_subagents = drivers::kDefaultMaxSubagents;
    bool memory_on = true;
    std::string memory_dir;          // the AI's own "memory" directory; empty: nexus's own place for it
    std::vector<std::string> old_homes;
    std::vector<std::string> keeps_out;
    std::string home_root;           // ais.json "home_root"; empty: <login home>/nexus
    std::vector<migration::V1Instance> instances;  // the AI's "instances", the first its default
};

// v1's default home for an AI added with every default (src/server/ai_health.cpp defaultHome).
inline constexpr std::string_view kDefaultHomeUnderHome = "NexusWorkspaces";

// Whether an instance's "machine" is this one: equal without case to the machine name or the host name, neither
// empty (src/server/home.cpp sameMachine).
[[nodiscard]] bool same_machine(std::string_view machine, std::string_view self, std::string_view host_name);

// The settings of reg.ais[index], whose account is `account` (empty when it has none).
[[nodiscard]] RosterAiSettings roster_ai_settings(const migration::V1Registry& reg, std::size_t index,
                                                  std::string_view account);

// v1's home root (home.cpp aiHomeRoot): ais.json's "home_root", else <login home>/nexus; empty with neither.
[[nodiscard]] std::string ai_home_root(const RosterAiSettings& s, std::string_view login_home);

// nexus's own place for an AI's memory under `login_home` (home.cpp aiMemoryDir; memory.ts defaultMemoryDir).
[[nodiscard]] std::string default_memory_dir(std::string_view login_home, std::string_view ai_name);

// The old homes still to be read (home.cpp oldHomesGranted): those not listed in `done_text`, one directory a line,
// compared with surrounding white space and trailing slashes removed.
[[nodiscard]] std::vector<std::string> old_homes_granted(const std::vector<std::string>& old_homes,
                                                         std::string_view done_text);

// Sets cfg's limited, max_subagents, memory_dir, memory_off, read_dirs and keep_out from `s` for `ai_name`, as v1's
// driver would start with them. Reads <home root>/<AI>/.old-homes-done and checks that each old home is a directory;
// one that is not is left out, and a line saying so is added to `notes`. Makes nexus's own place for the AI's memory
// (mode 0700) when it is missing, as v1's drivers do (memory.ts openMemoryDir, memory.py open_memory_dir); a
// directory ais.json names is never made. With no login home, memory on and no directory named, the AI starts with
// no memory directory (and no --no-memory either): there is nowhere to put nexus's own place.
//
// With the AI's default instance on this machine (`machine_name`, `host_name`), cfg.project_dir becomes its "dir"
// (made, owner only, when it is the default home ~/NexusWorkspaces/<AI> and missing); else cfg.project_dir is left
// as the caller set it, with a line in `notes` when the instance is on another machine (v1 started no driver there).
void apply_roster_settings(const RosterAiSettings& s, std::string_view ai_name, std::string_view login_home,
                           drivers::SessionConfig& cfg, std::vector<std::string>* notes = nullptr,
                           std::string_view machine_name = {}, std::string_view host_name = {});

} // namespace nexus::app::engine
