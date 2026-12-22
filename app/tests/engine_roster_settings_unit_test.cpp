// Unit test, row 1.16 part 1 (t-sp-instructions): the roster's per-AI settings as v1.0.80 reads them for a driver
// (app/engine/roster_settings.h). No clock, no sockets, no processes; the files it reads and makes are under its own
// working directory (ctest runs it in run/app_engine_roster_settings_unit_test).
#include "app/engine/roster_settings.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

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
    CHECK(!engine::same_machine("bench", "studio", "studio.local"));
}

void apply_in_a_directory() {
    const fs::path root = fs::absolute("apply");
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path home = root / "home";
    fs::create_directories(home / "old-kept", ec);
    fs::create_directories(home / "old-done", ec);
    fs::create_directories(home / "nexus" / "ivy", ec);
    {
        std::ofstream done(home / "nexus" / "ivy" / ".old-homes-done");
        done << (home / "old-done").string() << "/\n";
    }

    auto reg = registry();
    reg.limit_keeps_out = {(root / "kept").string()};
    reg.ais[0].max_subagents = 5u;
    reg.ais[0].old_homes = {(home / "old-kept").string(), (home / "old-done").string(), (home / "old-missing").string()};
    reg.ais[0].instances = {{"main", "bench", (home / "NexusWorkspaces" / "ivy").string()},
                            {"other", "elsewhere", (root / "other").string()}};
    const auto s = engine::roster_ai_settings(reg, 0, "sub");

    drv::SessionConfig cfg;
    cfg.project_dir = (root / "state" / "work" / "ivy").string();
    cfg.model = "kept-model";
    cfg.effort = "kept-effort";
    std::vector<std::string> notes;
    engine::apply_roster_settings(s, "ivy", home.string(), cfg, &notes, "", "BENCH");
    CHECK(cfg.limited);
    CHECK(cfg.max_subagents == 5u);
    CHECK(cfg.keep_out == reg.limit_keeps_out);
    CHECK(!cfg.memory_off);
    CHECK(cfg.memory_dir == (home / ".nexus/server/ais/ivy/memory").string());
    CHECK(fs::is_directory(cfg.memory_dir));                    // nexus's own place is made when missing
#if !defined(_WIN32)
    CHECK((fs::status(cfg.memory_dir).permissions() & fs::perms::all) == fs::perms::owner_all);
#endif
    CHECK(cfg.read_dirs.size() == 1 && cfg.read_dirs[0] == (home / "old-kept").string());
    CHECK(notes.size() == 1 && notes[0].find("old-missing") != std::string::npos);
    CHECK(cfg.project_dir == (home / "NexusWorkspaces" / "ivy").string());  // the default instance, on this machine
    CHECK(fs::is_directory(cfg.project_dir));                   // the default home is made when missing
    CHECK(cfg.model == "kept-model" && cfg.effort == "kept-effort");  // the session's own, never the roster's

    // A named memory directory is never made; memory off clears it and says so.
    reg.ais[0].memory_dir = (root / "named-notes").string();
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", home.string(), cfg, nullptr);
    CHECK(cfg.memory_dir == (root / "named-notes").string() && !fs::exists(root / "named-notes"));
    reg.ais[0].memory_dir.clear();
    reg.ais[0].memory_on = false;
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", home.string(), cfg, nullptr);
    CHECK(cfg.memory_off && cfg.memory_dir.empty());

    // No login home: no memory place, and the old homes are read with no done file.
    reg.ais[0].memory_on = true;
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", "", cfg, nullptr);
    CHECK(!cfg.memory_off && cfg.memory_dir.empty());
    CHECK(cfg.read_dirs.size() == 2);

    // The default instance on another machine: the AI keeps the directory it had, and a line says why.
    drv::SessionConfig away;
    away.project_dir = "/state/work/ivy";
    notes.clear();
    reg.ais[0].instances = {{"far", "elsewhere", (root / "far").string()}};
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", home.string(), away, &notes,
                                  "bench", "bench.local");
    CHECK(away.project_dir == "/state/work/ivy");
    bool said_elsewhere = false;
    for (const auto& n : notes) said_elsewhere = said_elsewhere || n.find("elsewhere") != std::string::npos;
    CHECK(said_elsewhere);
    // An instance directory that is not the default home is never made.
    reg.ais[0].instances = {{"main", "bench", (root / "not-made").string()}};
    engine::apply_roster_settings(engine::roster_ai_settings(reg, 0, "sub"), "ivy", home.string(), away, nullptr,
                                  "bench", "");
    CHECK(away.project_dir == (root / "not-made").string() && !fs::exists(root / "not-made"));

    fs::remove_all(root, ec);
}

}  // namespace

int main() {
    limited_as_v1();
    max_subagents_as_v1();
    memory_as_v1();
    old_homes_granted_as_v1();
    same_machine_as_v1();
    apply_in_a_directory();
    std::printf("app_engine_roster_settings_unit_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
