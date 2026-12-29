// The engine's nexus_ssh copy wiring, driven through UnifiedServerEngine::open(): the broker it builds must give each
// AI its own <state_dir>/work/<ai> as its only root, and must fence <repo_root>/scripts, <repo_root>/policy and the state
// dir. Deleting the ai_work_root_base line or any protected_trees line in engine.cpp fails a check here (#1281 cold
// review, note 4). Each fence check has a witness: the same root with the engine's fence left out is reachable.
#include "app/engine/engine.h"

#include "app/broker/policy.h"
#include "app/bus/traits.h"
#include "app/engine/wall_enforcer.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;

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

void write_file(const std::string& p, const std::string& body) {
    std::ofstream(p, std::ios::binary) << body;
}

std::string canon(const std::string& p) {
    char buf[PATH_MAX];
    return ::realpath(p.c_str(), buf) != nullptr ? std::string(buf) : std::string();
}

broker::CallerContext caller(const std::string& ai) {
    return broker::CallerContext{ai, "glenn", "robotgamedevelopers", false, "s-copy-roots", false, {}, {}, ""};
}

bool reads(const std::string& path, const broker::BrokerDirectory& dir, const broker::CallerContext& who,
           bool fenced = true) {
    broker::SshCopyLocalTarget t;
    std::string why;
    const broker::SshCopyFence fence = fenced ? broker::ssh_copy_fence_for(dir, who) : broker::SshCopyFence{};
    return broker::validate_ssh_copy_local_path(path, true, broker::ssh_copy_roots_for(dir, who), t, why, fence);
}

bool writes(const std::string& path, const broker::BrokerDirectory& dir, const broker::CallerContext& who) {
    broker::SshCopyLocalTarget t;
    std::string why;
    return broker::validate_ssh_copy_local_path(path, false, broker::ssh_copy_roots_for(dir, who), t, why,
                                                broker::ssh_copy_fence_for(dir, who));
}

void test_engine_copy_roots_wiring() {
    const fs::path top = fs::temp_directory_path() / ("nexus_engine_copy_roots_test_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(top, ec);
    const std::string state_dir = (top / "state").string();
    const std::string repo_root = (top / "repo").string();
    fs::create_directories(repo_root + "/scripts");
    fs::create_directories(repo_root + "/policy");
    fs::create_directories(repo_root + "/src");
    write_file(repo_root + "/scripts/notes.txt", "scripts\n");
    write_file(repo_root + "/policy/notes.txt", "policy\n");
    write_file(repo_root + "/src/main.cpp", "int main() {}\n");

    nexus::app::bus::ManualClock clock;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir;
    cfg.repo_root = repo_root;
    cfg.clock_override = &clock;
    engine::UnifiedServerEngine eng(cfg);
    const auto st = eng.open();
    CHECK(st.ok());
    if (!st.ok()) {
        std::fprintf(stderr, "open failed: %s\n", st.what.c_str());
        return;
    }
    const broker::BrokerDirectory& dir = eng.broker().directory();

    // The engine creates work/ and one directory per configured AI. This test has no roster, so it makes the
    // seat directories the copy checks use.
    const std::string work = canon(state_dir + "/work");
    CHECK(!work.empty());
    fs::create_directories(work + "/emma");
    fs::create_directories(work + "/rowan");
    fs::create_directories(canon(state_dir) + "/tmp");
    write_file(work + "/emma/mine.txt", "emma\n");
    write_file(work + "/rowan/theirs.txt", "rowan\n");
    write_file(canon(state_dir) + "/tmp/t.txt", "tmp\n");

    const broker::CallerContext emma = caller("emma");
    const broker::CallerContext rowan = caller("rowan");

    // ai_work_root_base: each AI's own work dir is its root, both ways, and a relative path lands there.
    CHECK(reads(work + "/emma/mine.txt", dir, emma));
    CHECK(writes(work + "/emma/new.txt", dir, emma));
    CHECK(writes("rel.txt", dir, emma));
    CHECK(reads(work + "/rowan/theirs.txt", dir, rowan));
    // ...and never another AI's.
    CHECK(!reads(work + "/rowan/theirs.txt", dir, emma));
    CHECK(!writes(work + "/rowan/planted.txt", dir, emma));
    CHECK(!reads(work + "/emma/mine.txt", dir, rowan));
    // The AI's own temporary directory, both ways, and no other AI's.
    fs::create_directories(canon(state_dir) + "/tmp/emma");
    fs::create_directories(canon(state_dir) + "/tmp/rowan");
    write_file(canon(state_dir) + "/tmp/emma/note.txt", "emma\n");
    write_file(canon(state_dir) + "/tmp/rowan/note.txt", "rowan\n");
    CHECK(reads(canon(state_dir) + "/tmp/emma/note.txt", dir, emma));
    CHECK(writes(canon(state_dir) + "/tmp/emma/new.txt", dir, emma));
    CHECK(!reads(canon(state_dir) + "/tmp/rowan/note.txt", dir, emma));
    // The temporary directory her harness gives its own shell (Codex: its account home's tmp), and none that a link put in
    // its place leads to: the AI writes the account home, and the server is outside her wall.
    {
        const std::string home = canon(state_dir) + "/harness/codex/emma";
        fs::create_directories(home + "/tmp");
        write_file(home + "/tmp/made.txt", "made\n");
        write_file(home + "/auth.json", "not a file to send\n");
        CHECK(!reads(home + "/tmp/made.txt", dir, emma));  // no session of hers yet
        std::uint64_t sid = 0;
        CHECK(eng.bus().add_ai("emma").ok && eng.bus().open_session("emma", sid, "main", "local", true).ok);
        nexus::app::drivers::SessionConfig c;
        c.session_id = std::to_string(sid);
        c.ai_name = "emma";
        c.harness = nexus::app::drivers::Harness::Codex;
        c.binary = "/bin/codex";
        c.project_dir = work + "/emma";
        c.account_home = home;
        CHECK(eng.drivers().create_or_update_session(c).is_ok());
        CHECK(reads(home + "/tmp/made.txt", dir, emma) && writes(home + "/tmp/new.txt", dir, emma));
        CHECK(!reads(home + "/tmp/made.txt", dir, rowan));
        CHECK(!reads(home + "/auth.json", dir, emma) && !reads(home + "/tmp/../auth.json", dir, emma));
        fs::rename(home + "/tmp", home + "/was");
        fs::create_directory_symlink(work + "/rowan", home + "/tmp");
        CHECK(!reads(home + "/tmp/theirs.txt", dir, emma) && !writes(home + "/tmp/planted.txt", dir, emma));
        fs::remove(home + "/tmp");
        // A link there opens no other root of hers either.
        broker::BrokerDirectory elsewhere = dir;
        elsewhere.resolve_ai_project_dir = [&](const broker::CallerContext&) { return home; };
        CHECK(!reads(home + "/auth.json", elsewhere, emma));
        fs::create_directory_symlink(home, home + "/tmp");
        CHECK(!reads(home + "/auth.json", elsewhere, emma) && !writes(home + "/new.txt", elsewhere, emma));
        fs::remove(home + "/tmp");
        fs::rename(home + "/was", home + "/tmp");
        CHECK(reads(home + "/tmp/made.txt", dir, emma));
        using nexus::app::drivers::Harness;
        CHECK(engine::harness_shell_temp_dirs(Harness::Codex, "/h") == std::vector<std::string>{"/h/tmp"});
        const auto claude = engine::harness_shell_temp_dirs(Harness::Claude, "/h");
        CHECK(claude.size() == 2 && claude[0] == "/h/tmp" && claude[1].rfind(canon("/tmp") + "/nx-", 0) == 0);
        CHECK(engine::harness_shell_temp_dirs(Harness::Grok, "/h").empty() && engine::harness_shell_temp_dirs(Harness::Codex, "").empty());
    }
    // What the session's wall keeps out, inside the AI's own directory too; and what a harness reads as its settings.
    {
        broker::BrokerDirectory kept = dir;
        fs::create_directories(work + "/emma/kept");
        write_file(work + "/emma/kept/secret.txt", "kept\n");
        CHECK(reads(work + "/emma/kept/secret.txt", kept, emma));
        kept.resolve_ai_kept_out = [&](const broker::CallerContext&) { return std::vector<std::string>{work + "/emma/kept"}; };
        CHECK(!reads(work + "/emma/kept/secret.txt", kept, emma) && !writes(work + "/emma/kept/new.txt", kept, emma));
        CHECK(reads(work + "/emma/mine.txt", kept, emma) && dir.resolve_ai_kept_out != nullptr);
        CHECK(!writes(work + "/emma/.mcp.json", dir, emma));
    }
    // The engine feeds no shared roots: the repo is no root at all.
    CHECK(dir.allowed_workspace_roots.empty());
    CHECK(!reads(repo_root + "/src/main.cpp", dir, emma));

    // protected_trees: were a shared root ever fed, the engine's fence keeps it off scripts/, policy/ and the state dir.
    // One root per fenced tree, so each protected_trees line has its own check.
    broker::BrokerDirectory fed = dir;
    fed.allowed_workspace_roots = {repo_root + "/scripts", repo_root + "/policy", state_dir + "/tmp", repo_root + "/src"};
    CHECK(reads(repo_root + "/scripts/notes.txt", fed, emma, false));  // witness: reachable without the fence
    CHECK(reads(repo_root + "/policy/notes.txt", fed, emma, false));
    CHECK(reads(state_dir + "/tmp/t.txt", fed, emma, false));
    CHECK(!reads(repo_root + "/scripts/notes.txt", fed, emma));
    CHECK(!reads(repo_root + "/policy/notes.txt", fed, emma));
    CHECK(!reads(state_dir + "/tmp/t.txt", fed, emma));
    // The fence is not wider than the trees: src/ stays readable, and the own dir inside the state dir is exempt.
    CHECK(reads(repo_root + "/src/main.cpp", fed, emma));
    CHECK(reads(work + "/emma/mine.txt", fed, emma));
    // A shared root that holds the whole repo or the whole work/ is fenced too.
    broker::BrokerDirectory wide = dir;
    wide.allowed_workspace_roots = {repo_root, state_dir + "/work"};
    CHECK(!reads(repo_root + "/src/main.cpp", wide, emma));
    CHECK(!reads(work + "/rowan/theirs.txt", wide, emma));

    fs::remove_all(top, ec);
}

}  // namespace

int main() {
    test_engine_copy_roots_wiring();
    std::printf("app_engine_copy_roots_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
