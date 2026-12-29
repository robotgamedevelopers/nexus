// Swap row 1.16, part 3: the Grok profile and the Antigravity room are written at each start, inside the session's
// account home only, as v1.0.80 writes them (app/drivers/rooms.h).
//
// 1. Each rendered file against v1.0.80's text byte for byte, the text built here as v1 builds it: grok_account.py
//    (_AGENT, _SERVED_AGENT, _BUS_AGENT, _worker_agent) and antigravity_account.py (_AGENT, _PROJECT_AGENT,
//    _WORKER_AGENT, write_project_agents, _SETTINGS, _ensure_user_config), with the cases of v1's own tests
//    (test_child_model_effort.py Grok, test_harness_tools.py, test_antigravity_account.py).
// 2. Through the real start path (DriverSessionManager::start_driver on a MockProcessHost): the files are there after
//    a start with v1's content and modes; a link placed at a target, at a directory on the way or at the home itself is
//    refused, not followed, and nothing is spawned; nothing is written anywhere outside the account home.
//
// Files only in a directory of its own in the working directory; no real time, sockets, network or process.
#include "rooms.h"
#include "sessions.h"
#include "startup_text.h"
#include "wall_spec.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                         \
    do {                                 \
        ++g_checks;                      \
        if (!(x)) fail_at(#x, __LINE__); \
    } while (0)

// Python's str.replace(old, new, count): the first `count` occurrences, every one with count -1.
std::string py_replace(std::string s, const std::string& from, const std::string& to, int count = -1) {
    std::size_t at = 0;
    for (int n = 0; count < 0 || n < count; ++n) {
        at = s.find(from, at);
        if (at == std::string::npos) break;
        s.replace(at, from.size(), to);
        at += to.size();
    }
    return s;
}

// ---- v1.0.80 drivers/rpc/nexus_rpc/grok_account.py, as written there ----
const std::string kV1GrokAgent = R"(---
name: nexus-conversation
description: nexus text conversation
discoverSkills: false
agentsMd: false
mcpInheritance: none
injectDefaultTools: false
toolConfig:
  tools:
    - id: GrokBuild:read_file
disallowedTools:
  - GrokBuild:read_file
---
)";
const std::string kV1GrokServed =
    py_replace(py_replace(kV1GrokAgent, "mcpInheritance: none", "mcpInheritance:\n  named: [nexus_project]"),
               "    - id: GrokBuild:read_file\n",
               "    - id: GrokBuild:read_file\n    - id: GrokBuild:search_tool\n    - id: GrokBuild:use_tool\n", 1);
const std::string kV1GrokBus = py_replace(
    kV1GrokServed, "    - id: GrokBuild:use_tool\n",
    "    - id: GrokBuild:use_tool\n    - id: GrokBuild:task\n    - id: GrokBuild:get_task_output\n"
    "    - id: GrokBuild:wait_tasks\n    - id: GrokBuild:kill_task\n",
    1);
std::string v1_grok_worker(const std::string& name = "nexus-worker", const std::string& effort = "medium") {
    return py_replace(py_replace(kV1GrokServed, "name: nexus-conversation", "name: " + name),
                      "description: nexus text conversation",
                      "description: A sub-agent with the same nexus tools as you, at " + effort +
                          " effort, for work you hand it\neffort: " + effort);
}

// ---- v1.0.80 drivers/rpc/nexus_rpc/antigravity_account.py, as written there ----
const std::string kV1AgyDialogue = R"(---
name: nexus-dialogue
description: nexus text conversation
mainAgent: true
subagent: false
commandExecutionPolicy: "off"
inheritMcp: false
inheritCustomizations: false
tools:
  - send_message
---
Reply to the conversation using the AI's supplied standing instructions.
)";
const std::string kV1AgyProject = py_replace(
    py_replace(py_replace(py_replace(kV1AgyDialogue, "nexus-dialogue", "nexus-project"), "inheritMcp: false",
                          "inheritMcp: true"),
               "inheritCustomizations: false", "inheritCustomizations: true"),
    "  - send_message\n", "  - send_message\n  - invoke_subagent\n  - manage_subagents\n");
const std::string kV1AgyWorker = R"(---
name: nexus-worker
description: A sub-agent with the same nexus tools as you, for work you hand it
mainAgent: false
subagent: true
commandExecutionPolicy: "off"
inheritMcp: true
inheritCustomizations: false
tools:
  - send_message
---
Do the work you are given with your nexus tools, then report what you found. Your project shell starts in the AI's
work directory, whatever folder you start in: that folder is only the harness's private chat folder.
)";
// json.dumps({"useG1Credits": True, "permissions": {"deny": [...], "ask": ["mcp(*)"]}}) + "\n"
const std::string kV1AgySettings =
    R"j({"useG1Credits": true, "permissions": {"deny": ["read_file(*)", "write_file(*)", "command(*)", "read_url(*)", )j"
    R"j("execute_url(*)"], "ask": ["mcp(*)"]}})j"
    "\n";

std::string v1_project_lines(const std::string& project) {
    if (project.empty()) return "";
    return "\n\nYour assigned project is " + project +
           ": use the nexus_project project_shell tool there for files, Git, builds and tests. The workspace and "
           "command directory Antigravity names (a room/project-... folder) is nexus's configuration room, not your "
           "project: never read or write files there.";
}

// ---- files ----

long this_pid() { return static_cast<long>(::getpid()); }

struct Dir {
    fs::path path;
    explicit Dir(const std::string& tag) {
        path = fs::current_path() / (".rooms-test-" + tag + "-" + std::to_string(this_pid()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
        fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace);
    }
    ~Dir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_text(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
}

unsigned mode_of(const fs::path& p) {
    struct stat s{};
    if (::lstat(p.c_str(), &s) != 0) return 0xFFFFu;
    return static_cast<unsigned>(s.st_mode & 07777u);
}

bool is_link(const fs::path& p) {
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(p, ec));
}

// Everything under `root` but `skip` (the account home): each path with its kind and its bytes or link target.
std::map<std::string, std::string> tree_outside(const fs::path& root, const fs::path& skip) {
    std::map<std::string, std::string> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        const fs::path p = it->path();
        if (p == skip) {
            it.disable_recursion_pending();
            continue;
        }
        const auto status = fs::symlink_status(p, ec);
        std::string what;
        if (fs::is_symlink(status)) {
            what = "link:" + fs::read_symlink(p, ec).string();
        } else if (fs::is_directory(status)) {
            what = "dir:" + std::to_string(mode_of(p));
        } else {
            what = "file:" + std::to_string(mode_of(p)) + ":" + read_text(p);
        }
        out[fs::relative(p, root).string()] = what;
    }
    return out;
}

// ---- the start path ----

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;

    explicit Rig(const fs::path& server_home) {
        CHECK(st::Store::open(mem, "rooms", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv-rooms", server_home.string(), mgr).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
        mgr->set_admin_authority([](const std::string&) { return false; });
    }

    Status start(Harness h, const fs::path& home, const fs::path& project, bool tools, const std::string& sid = "s1") {
        SessionConfig cfg;
        cfg.session_id = sid;
        cfg.ai_name = "example-ai";
        cfg.harness = h;
        cfg.account = "example-account";
        cfg.binary = "/bin/example-harness";
        cfg.account_home = home.string();
        cfg.project_dir = project.string();
        cfg.include_project_tools = tools;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        return mgr->start_driver(sid);
    }
};

// ---- 1. rendered text against v1 ----

void test_grok_profiles_are_v1s() {
    CHECK(render_grok_agent_md(false) == kV1GrokAgent);
    CHECK(render_grok_agent_md(true) == kV1GrokBus);
    CHECK(render_grok_worker_md() == v1_grok_worker());
    CHECK(render_grok_worker_md("nexus-worker-high", "high") == v1_grok_worker("nexus-worker-high", "high"));
    CHECK(render_grok_worker_md("nexus-worker-xhigh", "xhigh") == v1_grok_worker("nexus-worker-xhigh", "xhigh"));
    // v1 test_harness_tools: the worker's tools are read_file (disallowed), search_tool and use_tool, no spawn tool.
    CHECK(render_grok_worker_md().find("GrokBuild:task") == std::string::npos);
    CHECK(render_grok_agent_md(false).find("GrokBuild:task") == std::string::npos);
    std::printf("  PASS test_grok_profiles_are_v1s\n");
}

void test_grok_worker_types_are_v1s() {
    // v1 test_child_model_effort: the account catalog of 2026-12-18 offers grok-4.7 xhigh, high, medium, low.
    const std::map<std::string, std::string> want = {{"nexus-worker", "medium"},
                                                     {"nexus-worker-xhigh", "xhigh"},
                                                     {"nexus-worker-high", "high"},
                                                     {"nexus-worker-medium", "medium"},
                                                     {"nexus-worker-low", "low"}};
    CHECK(grok_worker_types({"xhigh", "high", "medium", "low"}) == want);
    CHECK((grok_worker_types({}) == std::map<std::string, std::string>{{"nexus-worker", "medium"}}));
    CHECK((grok_worker_types({"high", "Bad"}) ==
           std::map<std::string, std::string>{{"nexus-worker", "high"}, {"nexus-worker-high", "high"}}));
    for (const char* ok : {"nexus-worker", "nexus-worker-high", "nexus-worker-low", "nexus-worker-xhigh"}) {
        CHECK(grok_worker_effort(ok).has_value());
    }
    CHECK(grok_worker_effort("nexus-worker") == std::optional<std::string>("medium"));
    CHECK(grok_worker_effort("nexus-worker-xhigh") == std::optional<std::string>("xhigh"));
    for (const char* no : {"general-purpose", "nexus-worker-", "nexus-worker-HIGH", "nexus-worker-a-b", "nexus-workers"}) {
        CHECK(!grok_worker_effort(no).has_value());
    }
    std::printf("  PASS test_grok_worker_types_are_v1s\n");
}

void test_antigravity_room_files_are_v1s() {
    CHECK(render_antigravity_settings_json() == kV1AgySettings);
    CHECK(render_antigravity_dialogue_agent_md() == kV1AgyDialogue);

    AntigravityRoomConfig none;
    CHECK(render_antigravity_project_agent_md(none) == kV1AgyProject);
    CHECK(render_antigravity_worker_agent_md(none) == kV1AgyWorker);

    // write_project_agents with a project and no instructions: both get the project's lines.
    AntigravityRoomConfig project;
    project.project_dir = "/example/work";
    CHECK(render_antigravity_project_agent_md(project) == kV1AgyProject + v1_project_lines("/example/work"));
    CHECK(render_antigravity_worker_agent_md(project) == kV1AgyWorker + v1_project_lines("/example/work"));

    // v1 test_an_antigravity_worker_carries_the_standing_instructions_and_the_real_project.
    const std::string standing = "Prefix\n\nHome checkout: /example/home\n\n# AGENTS.md\n\nRULE-ALWAYS-TEST-FIRST";
    AntigravityRoomConfig full;
    full.project_dir = "/example/work";
    full.instructions = standing;
    CHECK(render_antigravity_project_agent_md(full) ==
          kV1AgyProject + v1_project_lines("/example/work") +
              "\n\nYour standing instructions are appended to this prompt from the files of your home checkout, "
              "/example/home. If they are no longer in your context (after a compaction), read those files again "
              "before you act.");
    CHECK(render_antigravity_worker_agent_md(full) ==
          kV1AgyWorker + v1_project_lines("/example/work") +
              "\n\nThe standing instructions of the AI you work for, which hold for you too:\n\n" + standing);
    // With no home checkout line, the clause is left out.
    AntigravityRoomConfig bare;
    bare.instructions = "Only rules.";
    CHECK(render_antigravity_project_agent_md(bare) ==
          kV1AgyProject +
              "\n\nYour standing instructions are appended to this prompt. If they are no longer in your context "
              "(after a compaction), read those files again before you act.");
    std::printf("  PASS test_antigravity_room_files_are_v1s\n");
}

void test_antigravity_user_config_merge_is_v1s() {
    auto parsed = [](const std::string& text) {
        JsonValue v;
        CHECK(parse_json(text, v).is_ok());
        return v;
    };
    const JsonValue seeded = parsed(R"({"userSettings":{"useAiCredits":true}})");
    CHECK(parsed(merge_antigravity_user_config(std::nullopt)) == seeded);
    // v1 test_user_config_seeds_ai_credits_and_preserves_existing_keys.
    CHECK(parsed(merge_antigravity_user_config(std::string(
              R"({"plugins":{"swarm":{"enabled":true}},"userSettings":{"themeMode":1,"useAiCredits":false},)"
              R"("user_settings":{"fontSize":14,"use_ai_credits":false}})"))) ==
          parsed(R"({"plugins":{"swarm":{"enabled":true}},)"
                 R"("userSettings":{"fontSize":14,"themeMode":1,"useAiCredits":true}})"));
    for (const char* bad : {"{corrupt json", "[1, 2, 3]"}) {
        CHECK(parsed(merge_antigravity_user_config(std::string(bad))) == seeded);
    }
    CHECK(merge_antigravity_user_config(std::nullopt).back() == '\n');
    std::printf("  PASS test_antigravity_user_config_merge_is_v1s\n");
}

// v1 test_child_model_effort Grok.test_the_worker_types_by_effort_are_written_and_the_gone_removed.
void test_grok_typed_workers_written_and_the_gone_removed() {
    Dir d("typed");
    const fs::path home = d.path / "account";
    fs::create_directory(home);
    fs::permissions(home, fs::perms::owner_all, fs::perm_options::replace);
    const fs::path agents = home / ".grok/agents";
    auto names = [&] {
        std::set<std::string> out;
        for (const auto& e : fs::directory_iterator(agents)) out.insert(e.path().filename().string());
        return out;
    };
    CHECK(write_grok_profiles(home.string(), true, grok_worker_types({"xhigh", "high", "medium", "low"})).is_ok());
    CHECK((names() == std::set<std::string>{"nexus-worker-high.md", "nexus-worker-low.md", "nexus-worker-medium.md",
                                            "nexus-worker-xhigh.md", "nexus-worker.md"}));
    CHECK(read_text(agents / "nexus-worker-high.md") == v1_grok_worker("nexus-worker-high", "high"));
    CHECK(read_text(agents / "nexus-worker.md") == v1_grok_worker());
    CHECK(mode_of(agents / "nexus-worker-high.md") == 0600u);
    // With no catalog the typed workers stay; a catalog without xhigh removes that one only, and no other file.
    CHECK(write_grok_profiles(home.string(), false).is_ok());
    CHECK(fs::is_regular_file(agents / "nexus-worker-xhigh.md"));
    write_text(agents / "someone-else.md", "kept");
    CHECK(write_grok_profiles(home.string(), false, grok_worker_types({"high", "medium", "low"})).is_ok());
    CHECK((names() == std::set<std::string>{"nexus-worker-high.md", "nexus-worker-low.md", "nexus-worker-medium.md",
                                            "nexus-worker.md", "someone-else.md"}));
    CHECK(read_text(agents / "someone-else.md") == "kept");
    std::printf("  PASS test_grok_typed_workers_written_and_the_gone_removed\n");
}

// ---- 2. through start_driver ----

void test_grok_start_writes_its_profiles() {
    for (const bool tools : {true, false}) {
        Dir d(tools ? "grok-bus" : "grok-plain");
        const fs::path home = d.path / "accounts" / "example-account";  // not there yet: the start makes it
        const fs::path project = d.path / "work";
        fs::create_directories(project);
        write_text(d.path / "beside.txt", "untouched");
        const auto before = tree_outside(d.path, home);

        const fs::path room = home / "room";
        std::vector<std::string> session_cwds;
        Rig rig(d.path);
        rig.host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            JsonValue request;
            if (!parse_json(line, request).is_ok() || request.get_str("method").value_or("") != "session/new") {
                return {};
            }
            const auto* params = request.get("params");
            CHECK(params != nullptr);
            session_cwds.push_back(params->get_str("cwd").value_or(""));
            return {};
        });
        CHECK(rig.start(Harness::Grok, home, project, tools).is_ok());
        CHECK(rig.host.spawned_specs().size() == 1);
        const auto& launch = rig.host.spawned_specs().front();
        CHECK(fs::path(launch.cwd) == room);
        CHECK(launch.env.count("HOME") == 1 && fs::path(launch.env.at("HOME")) == home);
        CHECK(launch.env.count("GROK_HOME") == 1 && fs::path(launch.env.at("GROK_HOME")) == home / ".grok");
        CHECK(launch.env.count("TMPDIR") == 1 && fs::path(launch.env.at("TMPDIR")) == home / ".grok/tmp");
        CHECK(session_cwds.size() == 1 && fs::path(session_cwds.front()) == room);

        const std::string profile = tools ? "nexus-bus-agent.md" : "nexus-agent.md";
        CHECK(read_text(home / "room" / profile) == (tools ? kV1GrokBus : kV1GrokAgent));
        CHECK(!fs::exists(home / "room" / (tools ? "nexus-agent.md" : "nexus-bus-agent.md")));
        CHECK(read_text(home / ".grok/agents/nexus-worker.md") == v1_grok_worker());
        CHECK(mode_of(home / "room" / profile) == 0600u);
        CHECK(mode_of(home / ".grok/agents/nexus-worker.md") == 0600u);
        for (const char* dir : {"", ".grok", ".grok/tmp", ".grok/agents", "room"}) {
            CHECK(mode_of(home / dir) == 0700u);
        }
        // The profile the launch names is the one written.
        bool named = false;
        for (const auto& a : launch.argv) named = named || a == (room / profile).string();
        CHECK(named);
        // The account holds vendor state and the private room.
        std::set<std::string> top;
        for (const auto& e : fs::directory_iterator(home)) top.insert(e.path().filename().string());
        CHECK((top == std::set<std::string>{".grok", "room"}));
        // Nothing outside it: the directories above it were made, and nothing else changed.
        auto after = tree_outside(d.path, home);
        CHECK(after.erase("accounts") == 1);
        CHECK(after == before);
    }
    std::printf("  PASS test_grok_start_writes_its_profiles\n");
}

void test_antigravity_start_writes_its_room() {
    Dir d("agy");
    const fs::path home = d.path / "account";
    const fs::path project = d.path / "work";
    fs::create_directories(project);
    write_text(project / "AGENTS.md", "ROOM-RULE-WORD\n");
    fs::create_directory(home);
    fs::permissions(home, fs::perms::owner_all, fs::perm_options::replace);
    // The harness's own config, with a key nexus keeps and the legacy name nexus folds in; its directory 0755.
    fs::create_directories(home / ".gemini/config");
    fs::permissions(home / ".gemini", fs::perms::owner_all, fs::perm_options::replace);
    fs::permissions(home / ".gemini/config", fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                                 fs::perms::others_read | fs::perms::others_exec,
                    fs::perm_options::replace);
    write_text(home / ".gemini/config/config.json",
               R"({"plugins":{"a":1},"user_settings":{"fontSize":14,"use_ai_credits":false}})");
    const auto before = tree_outside(d.path, home);

    Rig rig(d.path);
    CHECK(rig.start(Harness::Antigravity, home, project, true).is_ok());
    CHECK(rig.host.spawned_specs().size() == 1);
    const fs::path room = home / "room/tab-s1";
    CHECK(fs::path(rig.host.spawned_specs().front().cwd) == room);
    CHECK(rig.mgr->session("s1")->config.project_dir == project.string());

    CHECK(read_text(home / ".gemini/antigravity-cli/settings.json") == kV1AgySettings);
    CHECK(read_text(room / ".agents/agents/nexus-dialogue/agent.md") == kV1AgyDialogue);
    // The very first start already gives both agents the AI's standing instructions, and the worker's carry them whole
    // as they stand before the lines on the AI's own tools (v1 driver.py:1724, before :1766-1791).
    const std::string standing = launcher_startup_text("", project.string()) + "\n\n" + std::string(kAiSetupGuide) +
                                 "\n\n" + std::string(kFileAccessRule);
    CHECK(standing.find("ROOM-RULE-WORD") != std::string::npos);
    CHECK(read_text(room / ".agents/agents/nexus-project/agent.md") ==
          kV1AgyProject + v1_project_lines(project.string()) +
              "\n\nYour standing instructions are appended to this prompt. If they are no longer in your context "
              "(after a compaction), read those files again before you act.");
    CHECK(read_text(room / ".agents/agents/nexus-worker/agent.md") ==
          kV1AgyWorker + v1_project_lines(project.string()) +
              "\n\nThe standing instructions of the AI you work for, which hold for you too:\n\n" + standing);
    JsonValue cfg;
    CHECK(parse_json(read_text(home / ".gemini/config/config.json"), cfg).is_ok());
    JsonValue want;
    CHECK(parse_json(R"({"plugins":{"a":1},"userSettings":{"fontSize":14,"useAiCredits":true}})", want).is_ok());
    CHECK(cfg == want);
    CHECK(mode_of(home / ".gemini/config") == 0700u);
    for (const char* f : {".gemini/antigravity-cli/settings.json", ".gemini/config/config.json",
                          "room/tab-s1/.agents/agents/nexus-dialogue/agent.md", "room/tab-s1/.agents/agents/nexus-project/agent.md",
                          "room/tab-s1/.agents/agents/nexus-worker/agent.md"}) {
        CHECK(mode_of(home / f) == 0600u);
    }
    for (const char* dir : {"tmp", "room", "room/tab-s1", "room/tab-s1/.agents", "room/tab-s1/.agents/agents",
                            ".gemini/antigravity-cli"}) {
        CHECK(mode_of(home / dir) == 0700u);
    }
    // The room's MCP configuration is written after the session opens (row 1.3), never at the start.
    CHECK(!fs::exists(room / ".agents/mcp_config.json"));
    CHECK(tree_outside(d.path, home) == before);

    // Without the project tools: the dialogue room only, as v1's _command.
    Dir d2("agy-plain");
    const fs::path home2 = d2.path / "account";
    Rig rig2(d2.path);
    CHECK(rig2.start(Harness::Antigravity, home2, project, false).is_ok());
    CHECK(rig2.host.spawned_specs().size() == 1);
    CHECK(fs::path(rig2.host.spawned_specs().front().cwd) == home2 / "room");
    CHECK(fs::is_regular_file(home2 / "room/.agents/agents/nexus-dialogue/agent.md"));
    CHECK(!fs::exists(home2 / "room/.agents/agents/nexus-project"));
    CHECK(!fs::exists(home2 / "room/.agents/agents/nexus-worker"));
    std::printf("  PASS test_antigravity_start_writes_its_room\n");
}

// Once Antigravity's session opens, its room gets the seat's MCP configuration (row 1.3), and every other file of the
// room stays as the start wrote it: the worker keeps the standing instructions without the lines on its parent's own
// tools. Catches the later write giving the worker its parent's whole startup text.
void test_antigravity_mcp_write_keeps_the_room() {
    Dir d("agy-mcp");
    const fs::path home = d.path / "account";
    const fs::path project = d.path / "work";
    fs::create_directories(project);
    write_text(project / "AGENTS.md", "ROOM-RULE-WORD\n");
    Rig rig(d.path);
    rig.mgr->set_seat_mcp_provider(
        {[](const SessionConfig& cfg, bool, bool is_child, DriverSessionManager::SeatMcpBinding& out) {
             out.mcp_socket = "/tmp/example-" + cfg.session_id + (is_child ? "-child.sock" : ".sock");
             return Status::ok();
         },
         [](const std::string&, bool) {}});
    std::vector<std::string> acp_cwds;
    rig.host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        JsonValue doc;
        if (!parse_json(line, doc).is_ok()) return {};
        if (doc.get_str("method").value_or("") != "session/new") return {};
        const auto* params = doc.get("params");
        CHECK(params != nullptr);
        acp_cwds.push_back(params->get_str("cwd").value_or(""));
        return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(doc.get_u64("id").value_or(0)) +
                ",\"result\":{\"sessionId\":\"agy-conversation-1\"}}"};
    });
    CHECK(rig.start(Harness::Antigravity, home, project, true).is_ok());
    const fs::path room = home / "room/tab-s1";
    const fs::path second_room = home / "room/tab-s2";
    const fs::path agents = room / ".agents/agents";
    const std::string worker = read_text(agents / "nexus-worker/agent.md");
    const std::string own = read_text(agents / "nexus-project/agent.md");
    CHECK(worker.find("ROOM-RULE-WORD") != std::string::npos);
    CHECK(!fs::exists(room / ".agents/mcp_config.json"));
    std::uint64_t now = 1000;
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    const fs::path first_config = room / ".agents/mcp_config.json";
    const std::string first_mcp = read_text(first_config);
    CHECK(first_mcp.find("/tmp/example-s1-child.sock") != std::string::npos);
    CHECK(read_text(agents / "nexus-worker/agent.md") == worker);
    CHECK(read_text(agents / "nexus-project/agent.md") == own);
    CHECK(rig.start(Harness::Antigravity, home, project, true, "s2").is_ok());
    CHECK(read_text(first_config) == first_mcp);
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s2", 0, now += 10);
    CHECK(read_text(first_config) == first_mcp);
    CHECK(read_text(second_room / ".agents/mcp_config.json").find("/tmp/example-s2-child.sock") != std::string::npos);
    CHECK((acp_cwds == std::vector<std::string>{room.string(), second_room.string()}));
    std::printf("  PASS test_antigravity_mcp_write_keeps_the_room\n");
}

// A link where a file or directory of the room goes, or as the home itself, is refused: the start fails, nothing is
// spawned, the link stays a link and what it points at is unchanged.
void test_links_are_refused_not_followed() {
    struct Case {
        Harness harness;
        const char* at;      // the link's place under the home ("" for the home itself)
        bool to_dir;         // the link points at a directory (else a file)
    };
    const Case cases[] = {
        {Harness::Grok, "room/nexus-bus-agent.md", false},
        {Harness::Grok, ".grok/agents/nexus-worker.md", false},
        {Harness::Grok, ".grok", true},
        {Harness::Grok, "", true},
        {Harness::Antigravity, ".gemini/antigravity-cli/settings.json", false},
        {Harness::Antigravity, ".gemini/config/config.json", false},
        {Harness::Antigravity, "room/tab-s1/.agents/agents/nexus-worker/agent.md", false},
        {Harness::Antigravity, ".gemini", true},
        {Harness::Antigravity, "room", true},
        {Harness::Antigravity, "", true},
    };
    int n = 0;
    for (const auto& c : cases) {
        Dir d("link-" + std::to_string(n++));
        const fs::path home = d.path / "account";
        const fs::path project = d.path / "work";
        fs::create_directories(project);
        const fs::path outside_file = d.path / "outside.txt";
        const fs::path outside_dir = d.path / "outside-dir";
        write_text(outside_file, "{}");
        fs::create_directory(outside_dir);
        fs::permissions(outside_dir, fs::perms::owner_all, fs::perm_options::replace);
        const std::string at = c.at;
        const fs::path link = at.empty() ? home : home / at;
        if (!at.empty()) {
            fs::create_directory(home);
            fs::permissions(home, fs::perms::owner_all, fs::perm_options::replace);
            fs::create_directories(link.parent_path());
            for (fs::path p = link.parent_path(); p != home; p = p.parent_path()) {
                fs::permissions(p, fs::perms::owner_all, fs::perm_options::replace);
            }
        }
        fs::create_symlink(c.to_dir ? outside_dir : outside_file, link);
        const auto before = tree_outside(d.path, at.empty() ? d.path / "no-home" : home);

        Rig rig(d.path);
        const Status s = rig.start(c.harness, home, project, true);
        if (s.is_ok()) std::fprintf(stderr, "a link at '%s' was not refused\n", c.at);
        CHECK(!s.is_ok());
        CHECK(rig.host.spawned_specs().empty());
        CHECK(is_link(link));
        CHECK(read_text(outside_file) == "{}");
        CHECK(fs::is_empty(outside_dir));
        CHECK(tree_outside(d.path, at.empty() ? d.path / "no-home" : home) == before);
    }
    std::printf("  PASS test_links_are_refused_not_followed\n");
}

// A directory of the room that another user could write is refused (v1 antigravity_account._directory).
void test_group_writable_room_directory_is_refused() {
    Dir d("wide");
    const fs::path home = d.path / "account";
    fs::create_directories(home / "room");
    fs::permissions(home, fs::perms::owner_all, fs::perm_options::replace);
    fs::permissions(home / "room", fs::perms::owner_all | fs::perms::group_all, fs::perm_options::replace);
    Rig rig(d.path);
    CHECK(!rig.start(Harness::Antigravity, home, d.path, false).is_ok());
    CHECK(rig.host.spawned_specs().empty());
    CHECK(!fs::exists(home / "room/.agents"));
    std::printf("  PASS test_group_writable_room_directory_is_refused\n");
}

// Grok's standing instructions ride the first prompt of the conversation the driver began, once. A driver that stops
// after opening the conversation and before any prompt still owes them to it, in the process that resumes it. So does a
// server that died with that prompt's turn open: the prompt may never have been written.
void test_owed_instructions_outlive_the_driver() {
    Dir d("owed");
    const fs::path home = d.path / "account";
    const fs::path project = d.path / "work";
    fs::create_directories(project);
    write_text(project / "AGENTS.md", "OWED-RULE-WORD\n");
    Rig rig(d.path);
    std::vector<std::string> prompts;
    std::vector<std::string> opens;
    bool answers = false;
    rig.host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        JsonValue doc;
        if (!parse_json(line, doc).is_ok()) return {};
        const std::string method = doc.get_str("method").value_or("");
        if (method == "session/prompt") {
            prompts.emplace_back(line);
            if (answers) {
                return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(doc.get_u64("id").value_or(0)) +
                        ",\"result\":{\"stopReason\":\"end_turn\"}}"};
            }
        }
        if (method == "session/new" || method == "session/load") {
            opens.push_back(method);
            return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(doc.get_u64("id").value_or(0)) +
                    ",\"result\":{\"sessionId\":\"grok-conversation-1\"}}"};
        }
        return {};
    });
    CHECK(rig.start(Harness::Grok, home, project, true).is_ok());
    std::uint64_t now = 1000;
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    CHECK(rig.mgr->session("s1")->vendor_session_id == "grok-conversation-1");
    CHECK(prompts.empty());

    // The server comes back: the conversation is resumed, and has never had them.
    rig.mgr.reset();
    CHECK(DriverSessionManager::open(*rig.store, rig.host, "srv-rooms", d.path.string(), rig.mgr).is_ok());
    rig.mgr->set_wall_wrapper(pass_through_wall);
    rig.mgr->set_admin_authority([](const std::string&) { return false; });
    CHECK(rig.mgr->restart_driver("s1", now += 10).is_ok());
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    CHECK(opens.size() == 2 && opens.back() == "session/load");
    CHECK(rig.mgr->submit_prompt("s1", "first").is_ok());
    CHECK(prompts.size() == 1);
    CHECK(prompts.front().find("nexus://ai/startup") != std::string::npos);
    CHECK(prompts.front().find("OWED-RULE-WORD") != std::string::npos);

    const auto server_returns = [&] {
        rig.mgr.reset();
        CHECK(DriverSessionManager::open(*rig.store, rig.host, "srv-rooms", d.path.string(), rig.mgr).is_ok());
        rig.mgr->set_wall_wrapper(pass_through_wall);
        rig.mgr->set_admin_authority([](const std::string&) { return false; });
    };
    // The server dies with that turn open. Its record is stored before its line is written, so nothing says whether the
    // conversation had them: they go again with the next prompt.
    CHECK(!rig.mgr->session("s1")->instructions_owed);
    server_returns();
    CHECK(rig.mgr->session("s1")->instructions_owed);
    CHECK(rig.mgr->restart_driver("s1", now += 10).is_ok());
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    answers = true;
    CHECK(rig.mgr->submit_prompt("s1", "second").is_ok());
    CHECK(prompts.size() == 2 && prompts.back().find("OWED-RULE-WORD") != std::string::npos);
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    CHECK(rig.mgr->session("s1")->open_turn == 0);

    // Once the harness ended a turn that carried them, never again: not in the process that resumes the conversation.
    CHECK(!rig.mgr->session("s1")->instructions_owed);
    server_returns();
    CHECK(!rig.mgr->session("s1")->instructions_owed);
    CHECK(rig.mgr->restart_driver("s1", now += 10).is_ok());
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    CHECK(rig.mgr->submit_prompt("s1", "third").is_ok());
    CHECK(prompts.size() == 3 && prompts.back().find("OWED-RULE-WORD") == std::string::npos);
    std::printf("  PASS test_owed_instructions_outlive_the_driver\n");
}

// The engine's part: the start each wanting session waits on gets this definition.
void land_definition(DriverSessionManager& mgr, const char* word, std::uint64_t now) {
    CommittedInstructionsResult def;
    def.prompt_text = word;
    def.commit_sha = std::string(40, 'a');
    for (const auto& id : mgr.take_wanted_definitions()) CHECK(mgr.definition_landed(id, Status::ok(), def, now).is_ok());
}

// A driver handed over by a swap between its start and its first prompt has its instructions in the process that is
// gone: it is started again, on its own definition, before that prompt goes. /clear keeps what the start was given.
void test_a_handover_before_the_first_prompt_keeps_the_definition() {
    Dir d("handed-over");
    const fs::path home = d.path / "account";
    const fs::path project = d.path / "work";
    fs::create_directories(project);
    Rig rig(d.path);
    std::vector<std::string> prompts;
    rig.host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        JsonValue doc;
        if (!parse_json(line, doc).is_ok()) return {};
        const std::string method = doc.get_str("method").value_or("");
        if (method == "session/prompt") prompts.emplace_back(line);
        if (method != "session/new" && method != "session/load") return {};
        return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(doc.get_u64("id").value_or(0)) +
                ",\"result\":{\"sessionId\":\"grok-conversation-1\"}}"};
    });
    const auto needed = [](const std::string&) { return true; };
    rig.mgr->set_definition_required(needed);
    CHECK(rig.start(Harness::Grok, home, project, true).is_ok());
    CHECK(rig.host.spawned_specs().empty());
    land_definition(*rig.mgr, "FIRST-WORD", 1000);
    std::uint64_t now = 1000;
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    CHECK(rig.host.spawned_specs().size() == 1 && prompts.empty());

    std::map<std::string, HandoverProcessState> live;
    CHECK(rig.mgr->detach_session_for_handover("s1", live["s1"]).is_ok());
    rig.mgr.reset();
    CHECK(DriverSessionManager::open_for_swap(*rig.store, rig.host, "srv-rooms", d.path.string(), live, rig.mgr, {}, now,
                                              [](const std::string&) { return false; }).is_ok());
    rig.mgr->set_wall_wrapper(pass_through_wall);
    rig.mgr->set_definition_required(needed);
    CHECK(rig.mgr->session("s1")->driver_alive);
    CHECK(rig.mgr->starts_again_first("s1"));  // so the bus keeps a message for it until it is up (bus_wake_sink.cpp)
    // Another AI's message is what starts it again: taken into the queue, so the bus never gives it twice.
    std::uint64_t turn = 9;
    CHECK(rig.mgr->submit_bus_prompt("s1", "one", BusGive{1, 1}, &turn, true).is_ok());
    CHECK(turn == 0 && rig.mgr->session("s1")->queue.size() == 1);
    CHECK(rig.mgr->submit_prompt("s1", "two").is_ok());
    CHECK(prompts.empty());
    land_definition(*rig.mgr, "SECOND-WORD", now);
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    CHECK(rig.host.spawned_specs().size() == 2);
    CHECK(prompts.size() == 1);
    CHECK(prompts.front().find("SECOND-WORD") != std::string::npos && prompts.front().find("one") != std::string::npos);
    CHECK(rig.mgr->session("s1")->queue.size() == 1);

    // /clear, with the definition no longer asked at each start: the new conversation is still given it.
    CHECK(rig.mgr->clear_session_context("s1").is_ok());
    CHECK(rig.mgr->session("s1")->instructions_commit_sha == std::string(40, 'a'));
    rig.mgr->set_definition_required(nullptr);
    CHECK(rig.mgr->submit_prompt("s1", "after clear").is_ok());
    for (int i = 0; i < 4; ++i) (void)rig.mgr->poll_session("s1", 0, now += 10);
    CHECK(prompts.size() == 2 && prompts.back().find("SECOND-WORD") != std::string::npos);
    std::printf("  PASS test_a_handover_before_the_first_prompt_keeps_the_definition\n");
}

// v1 memory.py open_memory_dir: a memory directory ais.json names that is not there refuses the start.
void test_a_missing_memory_directory_refuses_the_start() {
    Dir d("no-memory");
    const fs::path project = d.path / "work";
    fs::create_directories(project);
    fs::create_directories(d.path / "login");
    Rig rig(d.path / "login");
    SessionConfig cfg;
    cfg.session_id = "s1";
    cfg.ai_name = "example-ai";
    cfg.harness = Harness::Codex;
    cfg.binary = "/bin/example-harness";
    cfg.account_home = (d.path / "account").string();
    cfg.project_dir = project.string();
    cfg.memory_dir = (d.path / "notes").string();
    CHECK(rig.mgr->create_or_update_session(cfg).is_ok());
    const Status refused = rig.mgr->start_driver("s1");
    CHECK(!refused.is_ok() && refused.message().find("does not exist") != std::string::npos);
    CHECK(rig.host.spawned_specs().empty());
    fs::create_directory(d.path / "notes");
    CHECK(rig.mgr->start_driver("s1").is_ok());
    CHECK(rig.host.spawned_specs().size() == 1);

    // Nexus's own place is made again when it has gone since the roster was read, and the admin's is never opened.
    Rig own(d.path / "login");
    cfg.memory_dir = (d.path / "login/.nexus/server/ais/example-ai/memory").string();
    fs::create_directories(d.path / "login/.nexus");
    CHECK(own.mgr->create_or_update_session(cfg).is_ok());
    CHECK(own.mgr->start_driver("s1").is_ok());
    CHECK(mode_of(cfg.memory_dir) == 0700u);
    Rig boss(d.path / "login");
    boss.mgr->set_admin_authority([](const std::string&) { return true; });
    cfg.memory_dir = (d.path / "never-there").string();
    CHECK(boss.mgr->create_or_update_session(cfg).is_ok());
    CHECK(boss.mgr->start_driver("s1").is_ok());
    CHECK(!fs::exists(cfg.memory_dir));
    std::printf("  PASS test_a_missing_memory_directory_refuses_the_start\n");
}

} // namespace

int main() {
    ::umask(022);
    // Imported conversation folders and live launches must use the same working directory.
    const auto cwd = [](Harness h, bool tools) {
        return driver_working_dir(h, "/acct", "/project", "42", tools);
    };
    for (const bool tools : {false, true}) {
        CHECK(cwd(Harness::Claude, tools) == "/project");
        CHECK(cwd(Harness::Codex, tools) == "/project");
        CHECK(cwd(Harness::Grok, tools) == "/acct/room");
        CHECK(driver_working_dir(Harness::Grok, "", "/project", "42", tools) == "/project");
        CHECK(cwd(Harness::Muse, tools) == "/acct/room");
    }
    CHECK(cwd(Harness::Antigravity, false) == "/acct/room");
    CHECK(cwd(Harness::Antigravity, true) == "/acct/room/tab-42");
    CHECK(driver_working_dir(Harness::Antigravity, "/acct", "/project", "../invalid", true).empty());
    // An AI's first home of a harness, and one beside it, not in it, for each further account.
    CHECK(harness_home("/s", Harness::Codex, "ivy") == "/s/harness/codex/ivy");
    CHECK(harness_home("/s", Harness::Codex, "ivy", "spare") == "/s/harness-accounts/codex/ivy/spare");
    CHECK(harness_home("", Harness::Codex, "ivy").empty() && harness_home("/s", Harness::Codex, "").empty());
    for (const char* bad : {".", "..", "a/b", "../x", "a\\b", "a\nb"}) {
        CHECK(harness_home("/s", Harness::Codex, bad).empty() && harness_home("/s", Harness::Codex, "ivy", bad).empty());
    }
    test_grok_profiles_are_v1s();
    test_grok_worker_types_are_v1s();
    test_antigravity_room_files_are_v1s();
    test_antigravity_user_config_merge_is_v1s();
    test_grok_typed_workers_written_and_the_gone_removed();
    test_grok_start_writes_its_profiles();
    test_antigravity_start_writes_its_room();
    test_antigravity_mcp_write_keeps_the_room();
    test_links_are_refused_not_followed();
    test_group_writable_room_directory_is_refused();
    test_owed_instructions_outlive_the_driver();
    test_a_handover_before_the_first_prompt_keeps_the_definition();
    test_a_missing_memory_directory_refuses_the_start();
    std::printf("app_drivers_rooms: %d checks passed\n", g_checks);
    return 0;
}
