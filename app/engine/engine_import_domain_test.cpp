// An imported server and the mas-bandwidth domain (parity ledger 27:3). v1 let its AIs work on those repositories; v2 does only
// for a server whose roster names the domain and its holder. Each case imports a made-up v1, opens v2's own engine on it and
// asks nexus_github, as an AI of the server, for a mas-bandwidth pull request: let through means that it got as far as
// running gh, which is not there. No network.
#include "app/drivers/process.h"
#include "app/engine/engine.h"
#include "app/migration/importer.h"
#include "app/migration/tests/importer_v1_fixture.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace mig = nexus::app::migration;
using mig::testing::fixture_put;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
    ++failures;
}

struct Case {
    std::string name, accounts_extra, credentials, mas_owner, workspace_org;
    bool through = false;
    std::string notice;
};

void run(const std::string& base, const Case& c) {
    std::error_code ec;
    fs::remove_all(base, ec);
    const std::string v1 = base + "/v1", to = base + "/v2";
    const std::string accounts = "{" + c.accounts_extra +
                                 R"("version":3,"accounts":[{"name":"acct-north","provider":"claude"}]})" "\n";
    fixture_put(v1 + "/nexus-config/accounts.json", accounts);
    fixture_put(v1 + "/nexus-config/ais.json",
                R"({"version":2,"ais":[{"name":"alder","accounts":["acct-north"],"admin":true},{"name":"birch","accounts":["acct-north"]}]})");
    if (!c.credentials.empty()) fixture_put(v1 + "/nexus-config/credentials.json", c.credentials);
    fs::create_directories(v1 + "/store");
    mig::ImportOptions o;
    o.from = v1;
    o.to = to;
    o.mas_owner = c.mas_owner;
    o.workspace_org = c.workspace_org;
    mig::ImportReport rep;
    const auto done = mig::run_import(o, rep);
    check(done.ok(), c.name + ": the import succeeds: " + done.message);
    const auto noticed = [&](const std::string& words) {
        return std::any_of(rep.notices.begin(), rep.notices.end(),
                           [&](const auto& n) { return n.first == "roster" && n.second.find(words) != std::string::npos; });
    };
    check(c.notice.empty() || noticed(c.notice), c.name + ": the receipt says \"" + c.notice + "\"");
    check(noticed("they limit nobody") == (c.credentials.find(R"("ais")") != std::string::npos || c.credentials.find(R"("default")") != std::string::npos),
          c.name + ": repos grants are named, and only those");

    nexus::app::drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.driver_process_host_override = &host;
    engine::UnifiedServerEngine eng(cfg);
    const auto opened = eng.open();
    check(opened.ok(), c.name + ": v2's engine opens the import: " + opened.what);
    if (!opened.ok()) return;
    int id = 0;
    for (const char* ai : {"alder", "birch"}) {
        const std::string answer = eng.handle_rpc(
            ai, R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) + R"(,"method":"tools/call","params":{"name":"nexus_github","arguments":{"args":["pr","view","1","--repo","mas-bandwidth/nexus"]}}})");
        const bool refused = answer.find("requires the mas-bandwidth owner") != std::string::npos;
        check(refused == !c.through, c.name + ": " + ai + "'s call: " + answer);
        check(!c.through || answer.find("REFUSED") == std::string::npos, c.name + ": nothing else refuses it: " + answer);
    }
    eng.close();
}

}  // namespace

int main() {
    const std::string base = fs::absolute("domain").string();
    const std::string grant = R"({"default":{"repos":{"mas-bandwidth/*":"read"}}})";
    const std::string host = R"({"git_hosts":{"git.example":{"user":"git","repos":{"alder":["mas-bandwidth/ideas"]}}}})";
    const std::string elsewhere = R"({"ais":{"birch":{"repos":{"robotgamedevelopers/nexus":"write"}}}})";
    for (const Case& c : {
             Case{"a grant names it", "", grant, "", "", true, "this server works for mas-bandwidth, held by "},
             Case{"a git host's list names it", "", host, "", "", true, "this server works for mas-bandwidth, held by "},
             Case{"the roster's owner holds it", R"("owner":"casey",)", grant, "", "", true, "held by casey"},
             Case{"the run is told", R"("owner":"casey",)", "", "casey", "mas-bandwidth", true, "held by casey"},
             Case{"nothing names it", "", elsewhere, "", "", false, "NO mas-bandwidth: v2 will refuse every AI"},
             Case{"no credentials.json", "", "", "", "", false, "NO mas-bandwidth: v2 will refuse every AI"},
             Case{"v1's own keys stand", R"("owner":"casey","mas_owner":"rowe","workspace_org":"mas-bandwidth",)", grant, "casey", "", false, ""},
         }) {
        run(base, c);
    }
    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures == 0) std::printf("engine_import_domain_test: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
