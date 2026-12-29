// The import and v2's start, end to end, for a Claude account with an email (roadmap row 5.4, kind 4): the account's directory
// is what v1.0.80's own helper wrote, its renewal journal at rest beside the sign-in (app/vault/tests/v1_store_fixture.h).
// After the import v2's start finds that sign-in and its access token; with the journal of a renewal whose outcome v1 does not
// know it finds none. Every name and token is made up. No process, no network.
#include "app/engine/claude_token.h"
#include "app/migration/importer.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/vault/tests/v1_store_fixture.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace mig = nexus::app::migration;
namespace vault = nexus::app::vault;
namespace fx = nexus::app::vault::testing;
using mig::testing::fixture_put;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
    ++failures;
}

engine::VerifiedStart imported(const std::string& base, const std::string& journal) {
    const std::string v1 = base + "/v1", to = base + "/v2", account = v1 + "/accounts/acct-south";
    std::error_code ec;
    fs::remove_all(base, ec);
    fixture_put(v1 + "/nexus-config/accounts.json",
                R"({"version":3,"owner":"casey","accounts":[{"name":"acct-south","provider":"claude","email":"casey@mail.example"}]})");
    fixture_put(v1 + "/nexus-config/ais.json",
                R"({"version":2,"ais":[{"name":"alder","accounts":["acct-south"],"admin":true}]})");
    fs::create_directories(v1 + "/store");
    fixture_put(account + "/verified-claude.json", fx::kVerifiedSignIn);
    fixture_put(account + "/verified-claude.lock", "");
    fixture_put(account + "/.verified-claude-renew/config/.credentials.json", "{}");
    fixture_put(account + "/.verified-claude-renew/source.json", journal);
    mig::ImportOptions o;
    o.from = v1;
    o.to = to;
    mig::ImportReport rep;
    const auto done = mig::run_import(o, rep);
    check(done.ok(), "the import succeeds: " + done.message);
    std::shared_ptr<vault::WrapKeyStore> wrap;
    check(vault::make_file_server_wrap_key_store(to, wrap).ok(), "the wrapping key is found");
    vault::VaultStore store(to + "/vault", wrap);
    check(store.load().ok(), "the vault opens");
    engine::ClaudeAccountRoster roster;
    roster.email = "casey@mail.example";
    roster.holders = {"alder"};
    return engine::verified_start(store, "acct-south", roster, 1800000000000.0);  // before the grant ends
}

}  // namespace

int main() {
    const std::string base = fs::absolute("sign-in").string();
    const engine::VerifiedStart rest = imported(base, fx::kVerifiedJournalAtRest);
    check(rest.is == engine::VerifiedStart::Is::token && rest.signed_in.access_token.view_utf8() == "made-up-access-0006" &&
              rest.signed_in.refresh_token.view_utf8() == "made-up-refresh-0007",
          "v2's start has v1's sign-in, its journal at rest beside it: " + rest.why);
    std::string cut = fx::kVerifiedJournalAtRest;
    cut.replace(cut.find("guard"), 5, "sending");
    check(imported(base, cut).is != engine::VerifiedStart::Is::token, "one whose renewal did not finish is not there to be used");
    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures == 0) std::printf("engine_import_sign_in_test: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
