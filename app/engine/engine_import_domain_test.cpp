// An imported server and the mas-bandwidth domain (parity ledger 27:3). v1 let its AIs work on those repositories; v2 does only
// for a server whose roster names the domain and its holder. Each case imports a made-up v1, opens v2's own engine on it and
// asks nexus_github, as an AI of the server, for a mas-bandwidth pull request: let through means that it got as far as
// running gh, which is not there. No network.
#include "app/drivers/child_process.h"
#include "app/engine/engine.h"
#include "app/migration/importer.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>

#include <pwd.h>
#include <unistd.h>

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
    std::string name, accounts_extra, credentials, mas_owner, workspace_org, owner;
    bool through = false;
    std::string notice;
    std::string refusal;  // the import refuses, saying this, and makes nothing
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
    fixture_put(v1 + "/accounts/acct-north/oauth-token", "made-up-claude-token-0013\n");
    mig::ImportOptions o;
    o.from = v1;
    o.to = to;
    o.mas_owner = c.mas_owner;
    o.workspace_org = c.workspace_org;
    mig::ImportReport rep;
    const auto done = mig::run_import(o, rep);
    if (!c.refusal.empty()) {
        check(done.code == mig::StatusCode::Refused && done.message.find(c.refusal) != std::string::npos && !fs::exists(to),
              c.name + ": refused before --to is made: " + done.message);
        return;
    }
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
    check(nexus::app::vault::make_file_server_wrap_key_store(to, cfg.vault_wrap_store).ok(), c.name + ": the wrapping key is found");
    engine::UnifiedServerEngine eng(cfg);
    const auto opened = eng.open();
    check(opened.ok(), c.name + ": v2's engine opens the import: " + opened.what);
    if (!opened.ok()) return;
    // The seats were made by the import, with a secret in one of them: each is the owner's, and holds the domain if he does.
    for (const char* seat : {"server", "alder", "birch"}) {
        const auto* rec = eng.vault().find_seat(seat);
        check(rec != nullptr && nexus::app::vault::owner_name(rec->owner) == c.owner, c.name + ": the seat of " + seat + " is " + c.owner + "'s");
        check(rec != nullptr && eng.vault().holds_mas(rec->owner) == c.through, c.name + ": and holds the domain or not, as he does");
    }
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
    const std::string elsewhere = R"({"ais":{"birch":{"repos":{"robotgamedevelopers/nexus":"write"}}}})";
    const struct passwd* pw = ::getpwuid(::geteuid());
    const std::string me = pw != nullptr ? pw->pw_name : "";
    const std::string casey = R"("owner":"casey",)", mine = "this server works for mas-bandwidth, held by its owner, ";
    const std::string none = "NO mas-bandwidth: v2 will refuse every AI";
    for (const Case& c : {
             Case{"a grant names it", "", grant, "", "", me, true, mine + me, ""},
             Case{"the roster's owner holds it", casey, grant, "", "", "casey", true, mine + "casey", ""},
             Case{"the run is told", casey, "", "Casey", "mas-bandwidth", "casey", true, mine + "casey", ""},
             Case{"the run is told the holder alone", "", "", me, "", me, true, mine + me, ""},
             Case{"nothing names it", "", elsewhere, "", "", me, false, none, ""},
             Case{"no credentials.json", "", "", "", "", me, false, none, ""},
             Case{"v1's own keys stand", casey + R"("mas_owner":"casey","workspace_org":"mas-bandwidth",)", grant, "", "", "casey", true, "", ""},
             Case{"they name another holder", casey + R"("mas_owner":"rowe","workspace_org":"mas-bandwidth",)", grant, "", "", "casey", false,
                  "for v1's roster has mas_owner \"rowe\", and this server's owner is casey", ""},
             Case{"an empty organisation stands", casey + R"("workspace_org":"",)", grant, "", "", "casey", false, "workspace_org \"\"", ""},
             Case{"told another holder", "", "", me + "f", "mas-bandwidth", "", false, "", "but this server's owner is " + me},
             Case{"told no name", "", "", "a/b", "mas-bandwidth", "", false, "", "but this server's owner is "},
             Case{"told no text", "", "", "", "mas\xff", "", false, "", "does not read as JSON"},
             Case{"told against v1's roster", R"("workspace_org":"elsewhere",)", "", "", "mas-bandwidth", "", false, "", "workspace_org \"elsewhere\""},
             Case{"an owner v2 refuses", R"("owner":"a/b",)", grant, "", "", "", false, "", "v2 refuses the owner"},
         }) {
        run(base, c);
    }
    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures == 0) std::printf("engine_import_domain_test: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
