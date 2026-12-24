// Which directories one AI's start is refused over, through the engine's own wall and start path (a stand-in spawn: the
// wall is planned, nothing runs):
//   - every stored session on the retired shared accounts/<account> home, second tabs too, is moved to its AI's own;
//   - another AI's work directory that is this AI's too, or holds it, does not refuse this AI (as v1);
//   - a directory another AI turned into a link does not refuse this AI;
//   - and what is another AI's stays refused.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "app/engine/engine.h"
#include "app/engine/wall_enforcer.h"

namespace drv = nexus::app::drivers;
namespace engine = nexus::app::engine;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            ++g_failures;                                                                 \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                                 \
    } while (0)

void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}

std::string dir(const fs::path& p) {
    fs::create_directories(p);
    fs::permissions(p, fs::perms::owner_all);
    return p.string();
}

struct Rig {
    fs::path base;
    fs::path state;
    drv::MockProcessHost host;
    std::unique_ptr<engine::UnifiedServerEngine> eng;

    explicit Rig(const char* name) : base(fs::canonical(fs::current_path()) / name), state(base / "state") {
        std::error_code ec;
        fs::remove_all(base, ec);
        put(state / "nexus-config/accounts.json",
            R"({"version":3,"owner":"pat","accounts":[{"name":"shared","provider":"codex","billing":"subscription"}]})");
        put(state / "nexus-config/ais.json",
            R"({"version":2,"ais":[{"name":"pam","accounts":["shared"],"admin":true},)"
            R"({"name":"ada","accounts":["shared"],"admin":false},{"name":"ben","accounts":["shared"],"admin":false}]})");
        put(base / "bin/nexus-wall-exec", "#!/bin/sh\nexit 0\n");
        fs::permissions(base / "bin/nexus-wall-exec", fs::perms::owner_all);
        open();
    }
    ~Rig() {
        close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    void open() {
        engine::EngineConfig cfg;
        cfg.state_dir = state.string();
        cfg.driver_process_host_override = &host;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        CHECK(eng->open().ok());
    }
    void close() {
        if (eng) eng->close();
        eng.reset();
    }
    drv::SessionConfig config(const std::string& id, const std::string& ai, const std::string& project) {
        drv::SessionConfig sc;
        sc.session_id = id;
        sc.ai_name = ai;
        sc.account = "shared";
        sc.harness = drv::Harness::Codex;
        sc.binary = "/bin/sh";
        sc.account_home = dir(state / "harness/codex" / ai);
        sc.project_dir = project;
        return sc;
    }
    void add(const drv::SessionConfig& sc) { CHECK(eng->drivers().create_or_update_session(sc).is_ok()); }
    bool starts(const std::string& id) {
        const auto st = eng->drivers().start_driver(id);
        if (!st.is_ok()) last = st.message();
        return st.is_ok();
    }
    std::string last;
};

void test_every_stored_session_leaves_the_shared_home() {
    Rig r("account-homes-legacy");
    const std::string shared = dir(r.state / "accounts/shared");
    for (const char* id : {"1", "2"}) {
        auto sc = r.config(id, "ada", dir(r.state / "work/ada"));
        sc.account_home = shared;
        r.add(sc);
    }
    auto kept = r.config("3", "ben", dir(r.state / "work/ben"));
    r.add(kept);
    CHECK(!r.starts("2"));  // the wall refuses the shared home
    r.close();
    r.open();
    const std::string own = (r.state / "harness/codex/ada").string();
    for (const char* id : {"1", "2"}) {
        const auto* s = r.eng->drivers().session(id);
        CHECK(s != nullptr && s->config.account_home == own);
        CHECK(r.starts(id));
    }
    const auto* s = r.eng->drivers().session("3");
    CHECK(s != nullptr && s->config.account_home == kept.account_home);
}

void test_shared_and_nested_work_directories() {
    Rig r("account-homes-nested");
    // The admin works above everyone.
    r.add(r.config("adm", "pam", r.base.string()));
    // Two AIs on one project.
    const std::string both = dir(r.base / "both");
    r.add(r.config("a1", "ada", both));
    r.add(r.config("b1", "ben", both));
    if (!r.starts("a1")) std::fprintf(stderr, "a1: %s\n", r.last.c_str());
    CHECK(r.eng->drivers().session("a1")->driver_alive);
    if (!r.starts("b1")) std::fprintf(stderr, "b1: %s\n", r.last.c_str());
    CHECK(r.eng->drivers().session("b1")->driver_alive);
    // One inside the other: the inner starts, the outer, whose grant would take in the inner's, is refused.
    Rig n("account-homes-inner");
    n.add(n.config("b1", "ben", dir(n.base / "outer")));
    n.add(n.config("a1", "ada", dir(n.base / "outer/ada")));
    CHECK(n.starts("a1"));
    CHECK(!n.starts("b1"));
    CHECK(n.last.find("sibling") != std::string::npos);
}

void test_a_link_another_ai_planted() {
    for (const char* target : {"state/work/ada", "."}) {
        Rig r("account-homes-link");
        const std::string ada = dir(r.state / "work/ada");
        const std::string ben = dir(r.state / "work/ben");
        auto b = r.config("b1", "ben", ben);
        b.memory_dir = ben + "/memory";
        // The last name of the path, and a directory on the way to it.
        fs::create_directory_symlink(r.base / target, b.memory_dir);
        r.add(b);
        auto b2 = r.config("b2", "ben", ben);
        fs::create_directory_symlink(r.base / target, fs::path(ben) / "way");
        b2.memory_dir = ben + "/way/memory";
        r.add(b2);
        r.add(r.config("a1", "ada", ada));
        if (!r.starts("a1")) std::fprintf(stderr, "a1: %s\n", r.last.c_str());
        CHECK(r.eng->drivers().session("a1")->driver_alive);
        CHECK(!r.starts("b1"));
        CHECK(!r.starts("b2"));
    }
}

void test_what_is_anothers_stays_refused() {
    Rig r("account-homes-others");
    auto b = r.config("b1", "ben", dir(r.base / "ben"));
    b.memory_dir = dir(r.base / "ben-memory");
    r.add(b);
    const std::string ada = dir(r.state / "work/ada");
    dir(r.base / "ben/inside");
    for (const std::string& theirs : {b.project_dir, b.project_dir + "/inside", b.memory_dir, b.account_home}) {
        auto a = r.config("a1", "ada", ada);
        a.read_dirs = {theirs};
        r.add(a);
        CHECK(!r.starts("a1"));
        a.read_dirs.clear();
        a.memory_dir = theirs;
        r.add(a);
        CHECK(!r.starts("a1"));
    }
}

} // namespace

int main() {
    test_every_stored_session_leaves_the_shared_home();
    test_shared_and_nested_work_directories();
    test_a_link_another_ai_planted();
    test_what_is_anothers_stays_refused();
    if (g_failures != 0) {
        std::fprintf(stderr, "engine_account_homes_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("engine_account_homes_test: all checks passed\n");
    return 0;
}
