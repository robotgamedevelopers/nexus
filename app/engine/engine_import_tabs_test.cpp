// An install of the shape a real one has (app/migration/tests/importer_homes_fixture.h make_v1_live_shape): five AIs, one of
// them admin, every one with `instances`, several tabs each, several accounts of one vendor. v1's directory is imported (app/migration) and the engine opens it: every open tab is on
// this server, in its AI's home, on its own account, and starts, with one exception this build has on purpose: a tab of a
// harness whose login is in the AI's one home for it, on another account than that login's, is refused in words
// (app/engine/tab_start.h).
//
// Made-up names. The drivers are not started for real: the process host records what each would be given.
#include "app/engine/import_hold.h"
#include "app/engine/engine.h"
#include "app/migration/importer.h"
#include "app/migration/homes_check.h"
#include "app/migration/importer_gate.h"
#include "app/migration/tests/importer_homes_fixture.h"
#include "app/tests/claude_token_fixture.h"

#include <fstream>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace mig = nexus::app::migration;
namespace drivers = nexus::app::drivers;
namespace engine = nexus::app::engine;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (cond) return;
    std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
    ++failures;
}

class Host final : public drivers::ProcessHost {
public:
    drivers::MockProcessHost inner;
    std::vector<drivers::HarnessLaunchSpec> started;
    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& fds,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        started.push_back(spec);
        return inner.spawn(spec, fds, out);
    }
};

std::string host_name() {
    char name[256] = {};
    return ::gethostname(name, sizeof name - 1) == 0 ? engine::server_machine("", name) : std::string();
}

void put_program(const fs::path& at) {
    mig::testing::fixture_put(at.string(), "#!/bin/sh\nexit 0\n");
    fs::permissions(at, fs::perms::owner_all | fs::perms::group_exec | fs::perms::others_exec);
}

}  // namespace

int main() {
    std::string base = (fs::current_path() / "engine-import-tabs-XXXXXX").string();
    if (::mkdtemp(base.data()) == nullptr) return 1;
    char resolved[PATH_MAX];
    if (::realpath(base.c_str(), resolved) != nullptr) base = resolved;
    const std::string v1 = base + "/v1", to = base + "/v2", login = base + "/login";

    mig::testing::put_v1_store(v1, mig::testing::make_v1_live_shape(v1, base + "/homes", host_name()));
    const std::vector<mig::testing::LiveRow> tabs = mig::testing::live_open_tabs();
    std::error_code ec;

    mig::ImportOptions io;
    io.from = v1;
    io.to = to;
    io.home_dir = login;
    fs::create_directories(login, ec);
    mig::ImportReport rep;
    const auto imported = mig::run_import(io, rep);
    check(imported.ok(), "the import succeeds: " + imported.message);
    mig::GateOptions go;
    go.from = v1;
    go.to = to;
    mig::GateReport gate;
    const auto released = mig::release_v1_gate(go, gate);
    check(released.ok(), "the release succeeds: " + released.message);
    if (failures != 0) return 1;

    fs::create_directories(login, ec);
    put_program(base + "/bin/nexus-wall-exec");
    put_program(base + "/bin/vendor");
    const std::string vendor = "\"" + base + "/bin/vendor\"";
    mig::testing::fixture_put(to + "/nexus-config/driver-launch.json",
                              "{\"version\":1,\"binaries\":{\"claude\":" + vendor + ",\"codex\":" + vendor + ",\"grok\":" +
                                  vendor + ",\"antigravity\":" + vendor + ",\"muse\":" + vendor + "}}");
    nexus::app::test::store_claude_fixture_tokens(to + "/nexus-config");

    Host host;
    nexus::app::bus::ManualClock clock(mig::testing::kT0 + 90'000);
    engine::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.wall_exec_bin = base + "/bin/nexus-wall-exec";
    cfg.login_home = login;
    // Before the person's word, on a copy with a login of Codex's that a start would copy into its AI's home: each tab's wall is
    // looked at, as the switch asks before it goes on, and no file is made, changed or copied, and nothing starts.
    {
        const fs::path held = base + "/held";
        fs::copy(to, held, fs::copy_options::recursive | fs::copy_options::copy_symlinks);
        fs::remove_all(held / "migration");
        for (const auto& ai : fs::directory_iterator(held / "harness/codex", ec)) fs::remove(ai.path() / ".codex/auth.json", ec);
        mig::testing::fixture_put((held / "accounts/acct-codex/.codex/auth.json").string(), "{\"made\":\"up\"}\n");
        engine::EngineConfig hc = cfg;
        hc.state_dir = held.string();
        engine::UnifiedServerEngine eng(hc);
        const auto opened = eng.open(false);
        check(opened.ok() && eng.import_held(), "the held import opens: " + opened.what);
        const auto files = [&] {
            std::map<std::string, std::string> out;
            for (const auto& e : fs::recursive_directory_iterator(held)) {
                if (!e.is_regular_file() || e.is_symlink()) continue;
                std::ifstream in(e.path(), std::ios::binary);
                out[e.path().string()] = std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
            return out;
        };
        const auto before = files();
        for (const auto& [name, bytes] : before) {
            check(bytes != "{\"made\":\"up\"}\n" || name.find("/accounts/acct-codex/") != std::string::npos, "the open copied no login: " + name);
        }
        for (const mig::testing::LiveRow& t : tabs) {
            const auto wall = eng.drivers().check_wall(std::to_string(t.id));
            check(wall.is_ok(), "the wall of " + std::string(t.ai) + "'s tab " + std::to_string(t.id) + ": " + wall.message());
        }
        std::string changed;
        const auto after = files();
        for (const auto& [name, bytes] : after) {
            const auto was = before.find(name);
            if (was == before.end() || was->second != bytes) changed += (was == before.end() ? " made " : " changed ") + name;
        }
        for (const auto& [name, bytes] : before) changed += after.count(name) == 0 ? " gone " + name : "";
        check(changed.empty(), "a look at every wall leaves every file as it was:" + changed);
        check(host.started.empty(), "and starts nothing");
        eng.close();
    }
    mig::HomesCheckReport homes_same;
    const auto same = mig::check_homes(v1, to, homes_same);
    check(same.ok() && homes_same.trees != 0, "the conversations' directories are in v2 as in v1: " + same.message);
    std::ofstream(to + "/" + nexus::app::engine::kImportGoFile).flush();  // the person's word: the AIs may start
    // Twice: the first open settles the tabs, the second finds them settled.
    for (int open = 1; open <= 2; ++open) {
        const std::string at = "open " + std::to_string(open) + ": ";
        host.started.clear();
        engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open(false);
        check(opened.ok(), at + "the engine opens: " + opened.what);
        if (!opened.ok()) return 1;
        std::map<std::uint64_t, bool> here;
        const auto bs = eng.bus().snapshot();
        for (const auto& s : bs.sessions) {
            if (!s.archived && s.instance == "local") here[s.id] = true;
        }
        check(here.size() == tabs.size(), at + "this server has the " + std::to_string(tabs.size()) + " tabs of v1 and no other, not " +
                                               std::to_string(here.size()));
        check(bs.continuing_sessions.size() == 5, at + "each AI has its main tab");
        if (open == 1) {
            // What the first open gives the tabs is stored in one commit: at a store of a real size each one is slow.
            std::map<std::string, std::uint64_t> last;
            for (const auto& h : eng.store().history(std::string(drivers::DriverSessionManager::kSessionKind))) {
                last[h.key] = std::max(last[h.key], h.tx_seq);
            }
            std::set<std::uint64_t> commits;
            for (const mig::testing::LiveRow& t : tabs) commits.insert(last[std::to_string(t.id)]);
            check(commits.size() == 1, at + "the tabs' settings are stored in one commit, not " + std::to_string(commits.size()));
        }
        std::size_t started = 0;
        for (const mig::testing::LiveRow& t : tabs) {
            const std::string id = std::to_string(t.id), who = at + t.ai + "'s tab " + id;
            check(here.count(t.id) == 1, who + " is on this server");
            const auto* snap = eng.drivers().session(id);
            if (snap == nullptr) {
                check(false, who + " has its record");
                continue;
            }
            const std::string home = base + "/homes/" + t.dir;
            check(snap->config.project_dir == home, who + " works in " + home + ", not " + snap->config.project_dir);
            check(snap->config.account == t.account && drivers::harness_name(snap->config.harness) == t.harness,
                  who + " keeps its account and harness");
            check(snap->config.model == "model-" + id, who + " keeps its model");
            const auto status = eng.drivers().start_driver(id);
            check(status.is_ok() == t.starts, who + (t.starts ? " starts: " : " is refused") + status.message());
            if (!t.starts) {
                check(status.message().find("login is the account acct-codex's") != std::string::npos,
                      who + " is refused for its login: " + status.message());
            }
            started += t.starts ? 1 : 0;
            check(host.started.size() == started, who + ": one program started for each tab that starts");
        }
        eng.close();
    }
    fs::remove_all(base, ec);
    std::printf("app_engine_import_tabs_test: %d check(s) failed\n", failures);
    return failures == 0 ? 0 : 1;
}
