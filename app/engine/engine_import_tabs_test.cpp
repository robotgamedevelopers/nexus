// An install of the shape a real one has: five AIs, one of them admin, every one with `instances`, several tabs each,
// several accounts of one vendor. v1's directory is imported (app/migration) and the engine opens it: every open tab is on
// this server, in its AI's home, on its own account, and starts, with one exception this build has on purpose: a tab of a
// harness whose login is in the AI's one home for it, on another account than that login's, is refused in words
// (app/engine/tab_start.h).
//
// Made-up names. The drivers are not started for real: the process host records what each would be given.
#include "app/engine/engine.h"
#include "app/migration/importer.h"
#include "app/migration/importer_gate.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/tests/claude_token_fixture.h"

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

struct Tab {
    std::uint64_t id;
    const char* ai;
    const char* harness;
    const char* account;
    const char* instance;  // as v1 stores it: the name, or none in a session from before the AI had instances
    bool starts;
};

const std::vector<Tab> kTabs = {
    {1, "alder", "claude", "moon", "main", true},     {2, "alder", "claude", "sun", "main", true},
    {3, "alder", "claude", "moon", "", true},         {4, "birch", "claude", "sun", "main", true},
    {5, "birch", "claude", "sun", "main", true},      {6, "cedar", "codex", "wind", "main", true},
    {7, "cedar", "codex", "wind", "main", true},      {8, "cedar", "codex", "rain", "main", false},
    {9, "dogwood", "claude", "moon", "main", true},   {10, "dogwood", "codex", "rain", "main", true},
    {11, "elm", "grok", "snow", "main", true},         {12, "elm", "grok", "snow", "main", true},
};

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
    const auto home = [&](const std::string& ai) { return base + "/homes/" + ai; };

    mig::V1StoreState st;
    for (const Tab& t : kTabs) {
        mig::V1Session& s = st.sessions[t.id];
        s.id = t.id;
        s.info.ai_name = t.ai;
        s.info.harness = t.harness;
        s.info.account = t.account;
        s.info.instance = t.instance;
        s.info.model = "model-" + std::to_string(t.id);
        s.transcript.push_back(mig::testing::fixture_entry(0, "Hello from " + std::to_string(t.id), mig::testing::kT0));
        s.driver.next_turn = 2;
    }
    st.next_session = kTabs.size() + 1;
    mig::testing::make_v1_from(v1, st);
    std::error_code ec;
    fs::remove_all(v1 + "/notes", ec);
    std::string accounts;
    for (const auto& [name, provider] : std::map<std::string, std::string>{
             {"moon", "claude"}, {"sun", "claude"}, {"wind", "codex"}, {"rain", "codex"}, {"snow", "grok"}}) {
        accounts += (accounts.empty() ? "" : ",") + std::string("{\"name\":\"") + name + "\",\"provider\":\"" + provider +
                    "\",\"billing\":\"subscription\"}";
    }
    mig::testing::fixture_put(v1 + "/nexus-config/accounts.json",
                              "{\"version\":3,\"owner\":\"casey\",\"accounts\":[" + accounts + "]}\n");
    std::string ais;
    for (const auto& [name, list] : std::vector<std::pair<std::string, std::string>>{
             {"alder", "\"moon\",\"sun\""}, {"birch", "\"sun\",\"moon\""}, {"cedar", "\"wind\",\"rain\""},
             {"dogwood", "\"moon\",\"rain\""}, {"elm", "\"snow\""}}) {
        fs::create_directories(home(name), ec);
        ais += (ais.empty() ? "" : ",") + std::string("{\"name\":\"") + name + "\",\"accounts\":[" + list + "],\"admin\":" +
               (name == "alder" ? "true" : "false") + ",\"instances\":[{\"name\":\"main\",\"machine\":\"" + host_name() +
               "\",\"dir\":\"" + home(name) + "\"}]}";
    }
    mig::testing::fixture_put(v1 + "/nexus-config/ais.json", "{\"version\":2,\"ais\":[" + ais + "]}\n");

    mig::ImportOptions io;
    io.from = v1;
    io.to = to;
    io.home_dir = io.from + "-home";  // a release needs an import given one
    fs::create_directories(io.home_dir);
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
                                  vendor + "}}");
    nexus::app::test::store_claude_fixture_tokens(to + "/nexus-config");

    Host host;
    nexus::app::bus::ManualClock clock(mig::testing::kT0 + 90'000);
    engine::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.wall_exec_bin = base + "/bin/nexus-wall-exec";
    cfg.login_home = login;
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
        check(here.size() == kTabs.size(), at + "this server has the " + std::to_string(kTabs.size()) + " tabs of v1 and no other, not " +
                                               std::to_string(here.size()));
        check(bs.continuing_sessions.size() == 5, at + "each AI has its main tab");
        if (open == 1) {
            // What the first open gives the tabs is stored in one commit: at a store of a real size each one is slow.
            std::map<std::string, std::uint64_t> last;
            for (const auto& h : eng.store().history(std::string(drivers::DriverSessionManager::kSessionKind))) {
                last[h.key] = std::max(last[h.key], h.tx_seq);
            }
            std::set<std::uint64_t> commits;
            for (const Tab& t : kTabs) commits.insert(last[std::to_string(t.id)]);
            check(commits.size() == 1, at + "the tabs' settings are stored in one commit, not " + std::to_string(commits.size()));
        }
        std::size_t started = 0;
        for (const Tab& t : kTabs) {
            const std::string id = std::to_string(t.id), who = at + t.ai + "'s tab " + id;
            check(here.count(t.id) == 1, who + " is on this server");
            const auto* snap = eng.drivers().session(id);
            if (snap == nullptr) {
                check(false, who + " has its record");
                continue;
            }
            check(snap->config.project_dir == home(t.ai), who + " works in " + home(t.ai) + ", not " + snap->config.project_dir);
            check(snap->config.account == t.account && drivers::harness_name(snap->config.harness) == std::string(t.harness),
                  who + " keeps its account and harness");
            check(snap->config.model == "model-" + id, who + " keeps its model");
            const auto status = eng.drivers().start_driver(id);
            check(status.is_ok() == t.starts, who + (t.starts ? " starts: " : " is refused") + status.message());
            if (!t.starts) {
                check(status.message().find("login is the account wind's") != std::string::npos,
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
