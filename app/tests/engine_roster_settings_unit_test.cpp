// Unit test, row 1.16 part 1 (t-sp-instructions): the roster's per-AI settings as v1.0.80 reads them for a driver
// (app/engine/roster_settings.h). No clock, no sockets, no processes; the files it reads and makes are under its own
// working directory (ctest runs it in run/app_engine_roster_settings_unit_test).
#include "app/engine/imported_memory.h"
#include "app/engine/roster_settings.h"
#include "app/migration/v1_json.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace migration = nexus::app::migration;
namespace drv = nexus::app::drivers;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

migration::V1Registry registry() {
    migration::V1Registry reg;
    reg.accounts = {{"sub", "claude", migration::V1Billing::Subscription, "", false, ""},
                    {"api", "claude", migration::V1Billing::Api, "", false, ""}};
    migration::V1Ai a;
    a.name = "ivy";
    reg.ais.push_back(a);
    return reg;
}

// accounts::limitedFor (src/accounts/registry.cpp:1054-1068).
void limited_as_v1() {
    auto reg = registry();
    reg.ais[0].limit = true;
    CHECK(engine::roster_ai_settings(reg, 0, "sub").limited);
    reg.ais[0].limit = false;
    CHECK(!engine::roster_ai_settings(reg, 0, "sub").limited);   // "limit": false on a subscription
    CHECK(engine::roster_ai_settings(reg, 0, "api").limited);    // an API-billed account is always limited
    CHECK(engine::roster_ai_settings(reg, 0, "gone").limited);   // an account the files do not name: limited
    CHECK(!engine::roster_ai_settings(reg, 0, "").limited);      // no account: the AI's own "limit"
    CHECK(engine::roster_ai_settings(reg, 7, "sub").limited);    // an AI the registry does not hold: limited
    // A session on another account than the AI's default is decided by its own.
    const auto open = engine::roster_ai_settings(reg, 0, "sub");
    CHECK(!engine::roster_limited(open, {"sub", "spare"}, "spare") && !engine::roster_limited(open, {"sub"}, ""));
    CHECK(engine::roster_limited(open, {"sub", "spare"}, "api") && engine::roster_limited(open, {"sub"}, "gone"));
    reg.ais[0].limit = true;
    CHECK(engine::roster_limited(engine::roster_ai_settings(reg, 0, "sub"), {"sub"}, "sub"));
}

// v1's instanceOf (drivers.cpp:768-777; hub.cpp:3463-3495): the one named; the default when none is, or it is gone.
void instances_as_v1() {
    auto reg = registry();
    CHECK(engine::instance_of(engine::roster_ai_settings(reg, 0, "sub"), "barn") == nullptr);
    reg.ais[0].instances = {{"main", "studio", "/w/ivy"}, {"barn", "studio", "/w/barn"}};
    const auto s = engine::roster_ai_settings(reg, 0, "sub");
    CHECK(engine::instance_of(s, "barn")->dir == "/w/barn");
    for (const char* name : {"", "main", "gone"}) CHECK(engine::instance_of(s, name)->dir == "/w/ivy");
}

// Registry::maxSubagents (registry.cpp:313-317): the AI's, else the file's, else 1024.
void max_subagents_as_v1() {
    auto reg = registry();
    CHECK(engine::roster_ai_settings(reg, 0, "sub").max_subagents == 1024u);
    reg.max_subagents_default = 9u;
    CHECK(engine::roster_ai_settings(reg, 0, "sub").max_subagents == 9u);
    reg.ais[0].max_subagents = 3u;
    CHECK(engine::roster_ai_settings(reg, 0, "sub").max_subagents == 3u);
}

// Registry::memoryOn (registry.cpp:319-323) and aiMemoryDir (home.cpp:66-79).
void memory_as_v1() {
    auto reg = registry();
    auto s = engine::roster_ai_settings(reg, 0, "sub");
    CHECK(s.memory_on && s.memory_dir.empty());                // on, in nexus's own place
    reg.memory_default = false;
    CHECK(!engine::roster_ai_settings(reg, 0, "sub").memory_on);
    reg.ais[0].memory_on = true;
    CHECK(engine::roster_ai_settings(reg, 0, "sub").memory_on);  // the AI's true wins over the file's false
    reg.memory_default = true;
    reg.ais[0].memory_on = false;
    CHECK(!engine::roster_ai_settings(reg, 0, "sub").memory_on); // the AI's false wins over the file's true
    reg.ais[0].memory_dir = "/somewhere/notes";
    s = engine::roster_ai_settings(reg, 0, "sub");
    CHECK(s.memory_on && s.memory_dir == "/somewhere/notes");  // a directory named is memory on
    CHECK(engine::default_memory_dir("/home/pat/", "ivy") == "/home/pat/.nexus/server/ais/ivy/memory");
    CHECK(engine::default_memory_dir("", "ivy").empty());
    CHECK(engine::default_memory_dir("relative", "ivy").empty());
}

// home.cpp oldHomesGranted: a done line matches with spaces and trailing slashes taken off either side.
void old_homes_granted_as_v1() {
    const std::vector<std::string> homes = {"/a/old", "/b/old/", "/c/old"};
    const auto out = engine::old_homes_granted(homes, "  /a/old//  \n/b/old\n\n");
    CHECK(out.size() == 1 && out[0] == "/c/old");
    CHECK(engine::old_homes_granted(homes, "").size() == 3);
    CHECK(engine::old_homes_granted(homes, "/a").size() == 3);  // a prefix is not a match
}

void same_machine_as_v1() {
    CHECK(engine::same_machine("Studio", "studio", ""));
    CHECK(engine::same_machine("bench.local", "", "BENCH.local"));
    CHECK(!engine::same_machine("bench", "", ""));             // neither name known: never here
    CHECK(!engine::same_machine("bench", "", "bench.local"));  // the whole host name alone is not the short one
    // serverMachine (home.cpp:329-335): the configured name, else the host name up to its first dot.
    CHECK(engine::server_machine("", "studio.local") == "studio");
    CHECK(engine::server_machine("", "studio") == "studio");
    CHECK(engine::server_machine("Box", "studio.local") == "Box");
    CHECK(engine::server_machine("", "").empty());
    CHECK(engine::server_machine("", "bad_name.local").empty());  // not a machine name: no instance runs here
    CHECK(engine::same_machine("studio", engine::server_machine("", "studio.local"), "studio.local"));
    CHECK(engine::is_machine_name("a-b.c") && !engine::is_machine_name("-a") && !engine::is_machine_name(".a"));
}

// The data volume's second spelling on macOS (/System/Volumes/Data/...) is compared as the first: a path, a home or
// a writer so spelled is checked as if it were not. Pure: no file system read for these made-up paths.
void firmlink_spelling_folded() {
    const std::string home = "/Users/pat";
    const std::vector<std::string> writers = {"/Users/pat/NexusWorkspaces/other",
                                              "/System/Volumes/Data/Users/pat/NexusWorkspaces/third"};
    const std::string fl = "/System/Volumes/Data";
    CHECK(engine::old_home_place_refusal(fl + "/Users/pat/NexusWorkspaces/other/x", home, writers)
              .find("a directory an AI writes") != std::string::npos);
    CHECK(engine::old_home_place_refusal("/Users/pat/NexusWorkspaces/third/x", home, writers)
              .find("a directory an AI writes") != std::string::npos);
    CHECK(engine::old_home_place_refusal(fl + "/Users/pat/.ssh/keys", home, writers).find("~/.ssh") !=
          std::string::npos);
    CHECK(engine::old_home_place_refusal(fl + "/Users", home, writers).find("holds it") != std::string::npos);
    CHECK(engine::old_home_place_refusal("/Users/pat/old", fl + "/Users/pat", writers).empty());
    CHECK(engine::old_home_place_refusal("/Users/pat/.ssh", fl + "/Users/pat", writers).find("~/.ssh") !=
          std::string::npos);
    CHECK(engine::old_home_place_refusal("/Users/pat/old", home, writers).empty());
    for (const char* own : {".nexus", ".nexus-v2", ".nexus-vault-wrap", ".nexus-v2-vault-wrap"}) {
        CHECK(engine::old_home_place_refusal("/Users/pat/" + std::string(own) + "/work/pat", home, writers)
                  .find("~/" + std::string(own) + ",") != std::string::npos);
    }
    {   // Nor may the homes of the AIs added with every default lie in one (ais.json home_root).
        nexus::app::migration::V1Registry reg;
        reg.home_root = "/Users/pat/NexusWorkspaces";
        CHECK(nexus::app::migration::validate_v1_registry(reg, home).ok());
        for (const char* own : {".nexus", ".nexus-v2", ".nexus-vault-wrap", ".nexus-v2-vault-wrap"}) {
            reg.home_root = "/Users/pat/" + std::string(own) + "/homes";
            CHECK(!nexus::app::migration::validate_v1_registry(reg, home).ok());
        }
    }
    // Only the whole prefix: /System/Volumes/DataX is another place.
    CHECK(engine::old_home_place_refusal("/System/Volumes/DataX/Users/pat/NexusWorkspaces/other/x", home, writers)
              .empty());
}

// roster_memory_dir: the named directory, else nexus's own place; none with memory off.
void memory_dir_of_roster() {
    engine::RosterAiSettings s;
    CHECK(engine::roster_memory_dir(s, "ivy", "/home/pat") == "/home/pat/.nexus/server/ais/ivy/memory");
    s.memory_dir = "/notes/ivy";
    CHECK(engine::roster_memory_dir(s, "ivy", "/home/pat") == "/notes/ivy");
    s.memory_on = false;
    CHECK(engine::roster_memory_dir(s, "ivy", "/home/pat").empty());
}

// Every level made for a new directory is owner only, not just the last (ai_health.cpp:396-406).
bool private_levels(const fs::path& top, const fs::path& dir) {
#if defined(_WIN32)
    (void)top;
    (void)dir;
    return true;
#else
    for (fs::path p = dir; p != top && p.has_relative_path(); p = p.parent_path()) {
        if ((fs::status(p).permissions() & fs::perms::all) != fs::perms::owner_all) return false;
    }
    return true;
#endif
}

void apply_in_a_directory() {
    const fs::path root = fs::canonical(fs::current_path()) / "apply";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path home = root / "home";
    const fs::path writer = root / "state" / "work" / "ivy";
    fs::create_directories(home / "old-kept", ec);
    fs::create_directories(home / "old-done", ec);
    fs::create_directories(home / "nexus" / "ivy", ec);
    fs::create_directories(home / ".ssh" / "keys", ec);
    fs::create_directories(writer / "inside", ec);
    fs::create_directories(root / "real-old", ec);
    fs::create_symlink(root / "real-old", root / "linked-old", ec);
    {
        std::ofstream done(home / "nexus" / "ivy" / ".old-homes-done");
        done << (home / "old-done").string() << "/\n";
    }

    auto reg = registry();
    reg.limit_keeps_out = {(root / "kept").string()};
    reg.ais[0].max_subagents = 5u;
    reg.ais[0].old_homes = {(home / "old-kept").string(), (home / "old-done").string(),
                            (home / "old-missing").string(), (root / "linked-old").string(),
                            (writer / "inside").string(), (home / ".ssh" / "keys").string(), home.string()};
    reg.ais[0].instances = {{"main", "bench", (home / "NexusWorkspaces" / "ivy").string()},
                            {"other", "elsewhere", (root / "other").string()}};
    const auto s = engine::roster_ai_settings(reg, 0, "sub");

    engine::RosterContext ctx;
    ctx.login_home = home.string();
    ctx.host_name = "bench.local";                       // as a Mac names itself
    ctx.machine = engine::server_machine("", ctx.host_name);
    ctx.writers = {writer.string()};

    drv::SessionConfig cfg;
    cfg.project_dir = writer.string();
    cfg.model = "kept-model";
    cfg.effort = "kept-effort";
    std::vector<std::string> notes;
    engine::apply_roster_settings(s, "ivy", ctx, cfg, &notes);
    CHECK(cfg.limited);
    CHECK(cfg.max_subagents == 5u);
    CHECK(cfg.keep_out == reg.limit_keeps_out);
    {
        auto free = reg;  // one that is not limited is not touched by limit_keeps_out, as in v1
        free.ais[0].limit = false;
        CHECK(!engine::roster_ai_settings(free, 0, "sub").limited);
        CHECK(engine::roster_ai_settings(free, 0, "sub").keeps_out.empty());
    }
    CHECK(!cfg.memory_off);
    CHECK(cfg.memory_dir == (home / ".nexus/server/ais/ivy/memory").string());
    CHECK(fs::is_directory(cfg.memory_dir));                    // nexus's own place is made when missing
    CHECK(private_levels(home, cfg.memory_dir));                // .nexus, server, ais, ivy and memory: all 0700
    // Only the old home that is a plain, real directory outside every writer and the login's stores.
    CHECK(cfg.read_dirs.size() == 1 && cfg.read_dirs.front() == (home / "old-kept").string());
    auto said = [&](const std::string& what, const char* why) {
        for (const auto& n : notes) {
            if (n.find(what + " ") != std::string::npos && n.find(why) != std::string::npos) return true;
        }
        return false;
    };
    CHECK(said((home / "old-missing").string(), "is not an existing directory"));
    CHECK(said((root / "linked-old").string(), "is not its own real path"));
    CHECK(said((writer / "inside").string(), "a directory an AI writes"));
    CHECK(said((home / ".ssh" / "keys").string(), "~/.ssh"));
    CHECK(said(home.string(), "is the home directory or holds it"));
    CHECK(!said((home / "old-done").string(), ""));             // done: left out without a word, as v1
    // Host "bench.local", instance machine "bench": the instance is here, and the AI works in its directory.
    CHECK(cfg.project_dir == (home / "NexusWorkspaces" / "ivy").string());
    CHECK(fs::is_directory(cfg.project_dir));                   // the default home is made when missing
    CHECK(private_levels(home, cfg.project_dir));               // NexusWorkspaces and ivy: both 0700
    CHECK(cfg.model == "kept-model" && cfg.effort == "kept-effort");  // the session's own, never the roster's

    // A named memory directory is never made; memory off clears it.
    reg.ais[0].memory_dir = (root / "named-notes").string();
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, cfg, nullptr);
    CHECK(cfg.memory_dir == (root / "named-notes").string() && !fs::exists(root / "named-notes"));
    reg.ais[0].memory_dir.clear();
    reg.ais[0].memory_on = false;
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, cfg, nullptr);
    CHECK(cfg.memory_off && cfg.memory_dir.empty());

    // No login home: no memory place, and no old home (nothing to check them against, as v1).
    reg.ais[0].memory_on = true;
    engine::RosterContext homeless = ctx;
    homeless.login_home.clear();
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", homeless, cfg, nullptr);
    CHECK(!cfg.memory_off && cfg.memory_dir.empty());
    CHECK(cfg.read_dirs.empty());

    // The default instance on another machine: the AI keeps the directory it had, and a line says why.
    drv::SessionConfig away;
    away.project_dir = "/state/work/ivy";
    notes.clear();
    reg.ais[0].instances = {{"far", "elsewhere", (root / "far").string()}};
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, away, &notes);
    CHECK(away.project_dir == "/state/work/ivy");
    bool said_elsewhere = false;
    for (const auto& n : notes) said_elsewhere = said_elsewhere || n.find("elsewhere") != std::string::npos;
    CHECK(said_elsewhere);
    // An instance directory that is not the default home is never made.
    reg.ais[0].instances = {{"main", "BENCH", (root / "not-made").string()}};
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, away, nullptr);
    CHECK(away.project_dir == (root / "not-made").string() && !fs::exists(root / "not-made"));

    fs::remove_all(root, ec);
}

void imported_memory() {
    const fs::path root = fs::canonical(fs::current_path()) / "imported";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path state = root / "state", home = root / "home", other = root / "other";
    const fs::path brought = state / "ais/ivy/memory", place = home / "working-memory";
    fs::create_directories(home, ec);
    fs::create_directories(other, ec);
    fs::create_directories(brought, ec);
    const auto put = [](const fs::path& p, const char* t) { std::ofstream(p) << t; };
    put(brought / "MEMORY.md", "one\n");
    std::vector<std::string> notes, others;
    const auto where = [&](const fs::path& h, bool may_move = true,
                           engine::ImportedMemoryStop stop = engine::ImportedMemoryStop::None) {
        notes.clear();
        return engine::imported_memory_dir(state.string(), "ivy", h.string(), may_move, &notes, stop, others);
    };
    CHECK(where(home).empty() && fs::exists(brought));                      // no import left a mark: not ours to move
    put(state / "ais/ivy" / engine::kImportedMemoryMark, "");
    CHECK(where("") == brought.string() && notes.size() == 1);              // no home to itself
    CHECK(where(home, false) == brought.string() && fs::exists(brought));   // a driver may be using it
    fs::create_directories(place, ec);
    put(place / "other.md", "theirs\n");
    CHECK(where(home) == brought.string() && notes.size() == 1);            // never over what is there
    CHECK(fs::exists(place / "other.md") && fs::exists(brought / "MEMORY.md"));
    fs::remove_all(place, ec);
    fs::create_directory_symlink(root / "state", place, ec);
    CHECK(where(home) == brought.string());                                 // nor through a link
    fs::remove(place, ec);
    fs::create_directories(place, ec);
    CHECK(where(home, true, engine::ImportedMemoryStop::Recorded).empty()); // the server ends between the two steps
    CHECK(fs::exists(brought / "MEMORY.md"));
    CHECK(where(home) == place.string() && notes.empty());                  // over an empty one
    CHECK(fs::exists(place / "MEMORY.md") && !fs::exists(brought));
    CHECK(where(home) == place.string() && where(home, false) == place.string());  // and stays there
    fs::create_directories(brought, ec);                                    // made again, empty, by nobody's right
    CHECK(where(home) == place.string());
    CHECK(where(other) == place.string() && where("") == place.string());   // another home, or none: the same memory
    fs::remove_all(place, ec);
    CHECK(where(home) == place.string() && fs::is_directory(place) && notes.size() == 1);  // removed: made again
    CHECK(fs::status(place).permissions() == fs::perms::owner_all);
    CHECK(where(other) == place.string() && notes.empty());                 // nothing in either: where it was

    // The person moves the home, and ais.json names the new place: before it does, and after.
    put(place / "MEMORY.md", "two\n");
    const fs::path moved = root / "moved", moved_to = moved / "working-memory";
    fs::rename(home, moved, ec);
    CHECK(where(home) == place.string() && notes.size() == 1 && !fs::exists(home));  // nowhere to make it
    CHECK(where(moved) == moved_to.string() && notes.size() == 1);
    CHECK(where(moved) == moved_to.string() && notes.empty());              // recorded
    // Only what was in it moved, and an empty memory was made again in the old one meanwhile.
    fs::create_directories(home, ec);
    fs::rename(moved_to, place, ec);
    CHECK(where(moved) == place.string() && notes.size() == 1 && !fs::exists(moved_to));  // back where it was before
    CHECK(where(home) == place.string() && notes.empty() && fs::exists(place / "MEMORY.md"));
    // On a disk that is away, the AI writes another meanwhile, and the disk comes back: nothing is put away, both are named.
    const fs::path desk = root / "desk", off = root / "home.off";
    fs::create_directories(desk, ec);
    fs::rename(home, off, ec);
    CHECK(where(desk) == (desk / "working-memory").string() && notes.size() == 1);
    fs::rename(off, home, ec);
    CHECK(where(desk) == place.string() && notes.size() == 1);              // nothing written: the old one again
    fs::rename(home, off, ec);
    CHECK(where(desk) == (desk / "working-memory").string());
    put(desk / "working-memory/MEMORY.md", "three\n");
    fs::rename(off, home, ec);
    CHECK(where(home) == (desk / "working-memory").string() && notes.size() == 1 &&
          notes[0].find(place.string()) != std::string::npos);
    CHECK(fs::exists(place / "MEMORY.md"));
    fs::remove_all(desk, ec);
    CHECK(where(home) == place.string());
    // Gone with its home, and not in the new one: an empty one there, and with no home the state's own.
    fs::remove_all(home, ec);
    CHECK(where(other) == (other / "working-memory").string() && notes.size() == 1);
    CHECK(fs::is_directory(other / "working-memory"));
    fs::remove_all(other, ec);
    CHECK(where("") == brought.string() && fs::is_directory(brought) && notes.size() == 1);
    // A link the AI left in its place is never taken for it.
    fs::create_directories(other, ec);
    fs::create_directory_symlink(moved, other / "working-memory", ec);
    CHECK(where(moved) == (other / "working-memory").string());
    // Nor is another AI's memory, or one that cannot be looked into; and with no mark to read there is none to use.
    fs::remove(other / "working-memory", ec);
    fs::create_directories(other / "working-memory", ec);
    fs::create_directories(state / "ais/jan", ec);
    fs::create_directories(moved_to, ec);
    put(moved_to / "MEMORY.md", "jan's\n");
    put(state / "ais/jan" / engine::kImportedMemoryMark, (moved_to.string() + "\n").c_str());
    CHECK(where(moved) == (other / "working-memory").string());
    // With her own home gone too, still not: jan's stays jan's, and this start is refused.
    fs::rename(other, root / "other.off", ec);
    CHECK(where(moved) == (other / "working-memory").string() && !fs::exists(other) && notes.size() == 1);
    fs::rename(root / "other.off", other, ec);
    // Where jan's was before is not jan's.
    put(state / "ais/jan" / engine::kImportedMemoryMark, ((root / "jan").string() + "\n" + moved_to.string() + "\n").c_str());
    // An earlier place of ivy's, in a home ais.json gives another AI now.
    others = {moved.string()};
    CHECK(where(other) == (other / "working-memory").string() && notes.empty());
    others = {moved_to.string()};
    CHECK(where(other) == (other / "working-memory").string() && notes.empty());
    others = {(root / "move").string(), (moved_to / "deeper").string()};    // neither is that place, or holds it
    fs::remove_all(state / "ais/jan", ec);
#if !defined(_WIN32)
    if (::geteuid() != 0) {
        fs::permissions(moved_to, fs::perms::none, ec);
        CHECK(where(moved) == (other / "working-memory").string());
        fs::permissions(moved_to, fs::perms::owner_all, ec);
        const fs::path mark = state / "ais/ivy" / engine::kImportedMemoryMark;
        fs::permissions(mark, fs::perms::none, ec);
        CHECK(where(moved) == mark.string() && notes.size() == 1);          // no directory: the start is refused
        fs::permissions(mark, fs::perms::owner_read | fs::perms::owner_write, ec);
    }
#endif
    CHECK(where(moved) == moved_to.string());
    fs::remove_all(root, ec);
}

// A home reached through a link is the directory the link names.
void linked_home() {
    const fs::path root = fs::canonical(fs::current_path()) / "linked";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "real", ec);
    fs::create_directory_symlink(root / "real", root / "link", ec);
    auto reg = registry();
    reg.ais[0].instances = {{"main", "bench", (root / "link").string()}};
    engine::RosterContext ctx;
    ctx.machine = "bench";
    drv::SessionConfig cfg;
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, cfg, nullptr);
    CHECK(cfg.project_dir == (root / "real").string());
    // The memory named through that link is named by the home's real path; one beside it is as given.
    reg.ais[0].memory_dir = (root / "link/working-memory").string();
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, cfg, nullptr);
    CHECK(cfg.memory_dir == (root / "real/working-memory").string());
    reg.ais[0].memory_dir = (root / "linked-notes").string();
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, cfg, nullptr);
    CHECK(cfg.memory_dir == (root / "linked-notes").string());
    // Spelled by another way in, the home and the memory in it are the same directories.
    fs::create_directory_symlink(root, root / "way", ec);
    reg.ais[0].instances = {{"main", "bench", (root / "way/real").string()}};
    reg.ais[0].memory_dir = (root / "real/working-memory").string();
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, cfg, nullptr);
    CHECK(cfg.project_dir == (root / "real").string() && cfg.memory_dir == (root / "real/working-memory").string());
    reg.ais[0].instances = {{"main", "bench", (root / "real").string()}};
    reg.ais[0].memory_dir = (root / "way/real/working-memory").string();
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", ctx, cfg, nullptr);
    CHECK(cfg.memory_dir == (root / "real/working-memory").string());
    fs::remove_all(root, ec);
}

}  // namespace

int main() {
    limited_as_v1();
    instances_as_v1();
    max_subagents_as_v1();
    memory_as_v1();
    old_homes_granted_as_v1();
    same_machine_as_v1();
    firmlink_spelling_folded();
    memory_dir_of_roster();
    apply_in_a_directory();
    imported_memory();
    linked_home();
    std::printf("app_engine_roster_settings_unit_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
