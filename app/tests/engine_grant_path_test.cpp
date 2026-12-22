// Row 5.9 (t-sp-grant-path): a script capability is granted and taken back in a running server through
// capability.grant and capability.revoke, for the caller the connection bound; the owner can hold sprint.coordinate
// and the registry grants; grants survive a restart; a revoked grant is refused at the next call.
// No real time (a fixed clock), no sockets, no network: the store is in this test's working directory.
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;
namespace store = nexus::app::store;

namespace {

class FixedClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return 1'796'000'000'000ULL; }
};

const std::string kVerbs = "scripts/sprint/mcp_verbs.star";
const std::string kSha(40, 'a');

std::string change(engine::UnifiedServerEngine& eng, const std::string& caller, const std::string& op,
                   const std::string& actor, const std::string& grant, std::uint64_t expect) {
    return eng.handle_rpc(caller, "{\"op\":\"capability." + op + "\",\"actor\":\"" + actor + "\",\"grant\":\"" +
                                      grant + "\",\"expect\":" + std::to_string(expect) + "}");
}

std::uint64_t version_of(engine::UnifiedServerEngine& eng, const std::string& actor, const std::string& grant) {
    const auto rec = eng.store().get("engine_grant", actor + ":" + grant);
    return rec.has_value() ? rec->version : 0ULL;
}

bool ok(const std::string& r) { return r.find("\"ok\":true") != std::string::npos; }
bool refused(const std::string& r) { return r.find("REFUSED") != std::string::npos; }
// A script call answers {"ok":true,"result":...}; the script's own refusal is an "ok":false inside the result.
bool script_ok(const std::string& r) {
    return r.rfind("{\"ok\":true,\"result\":{", 0) == 0 && r.find("\"ok\":false") == std::string::npos;
}

std::string add_machine(engine::UnifiedServerEngine& eng, const std::string& caller, const std::string& name) {
    return eng.handle_rpc(
        caller,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\",\"fn\":\"api_write\",\"args\":[{"
        "\"op\":\"add\",\"kind\":\"machine\",\"name\":\"" + name + "\",\"actor\":\"" + caller +
            "\",\"reason\":\"grant path\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
}

bool added(engine::UnifiedServerEngine& eng, const std::string& caller, const std::string& name) {
    const std::string r = add_machine(eng, caller, name);
    const bool stored = eng.store().get("fleet_machine", name).has_value();
    CHECK(stored == script_ok(r));
    return script_ok(r) && stored;
}

std::string stream_add(engine::UnifiedServerEngine& eng, const std::string& caller, const std::string& stream) {
    return eng.handle_rpc(
        caller, "{\"op\":\"starlark.call\",\"module\":\"" + kVerbs + "\",\"fn\":\"dispatch\",\"args\":["
                "\"stream add\",{\"stream\":\"" + stream + "\",\"repo\":\"robotgamedevelopers/nexus\",\"base_sha\":\"" +
                kSha + "\"}]}");
}

bool coordinator_refused(const std::string& r) { return r.find("needs sprint.coordinate") != std::string::npos; }

engine::EngineConfig config(const std::string& dir, FixedClock& clock) {
    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    return cfg;
}

}  // namespace

int main() {
    FixedClock clock;
    const std::string dir = "grant-path-state";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());
    CHECK(platform::durable_make_directory(dir + "/nexus-config").ok());
    const std::string accounts =
        "{\"version\":3,\"owner\":\"pat\",\"workspace_org\":\"pat-org\","
        "\"accounts\":[{\"name\":\"pat-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
    const std::string ais =
        "{\"version\":2,\"ais\":["
        "{\"name\":\"ada\",\"accounts\":[\"pat-work\"],\"admin\":true},"
        "{\"name\":\"mallory\",\"accounts\":[\"pat-work\"],\"admin\":false}]}";
    CHECK(platform::durable_replace(dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok());
    CHECK(platform::durable_replace(dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok());

    // The grant row's value: "1" or "1 <by>" is held; anything else is not.
    CHECK(engine::grant_row_held(store::Bytes{'1'}));
    CHECK(engine::grant_row_held(store::Bytes{'1', ' ', 'p'}));
    CHECK(!engine::grant_row_held(store::Bytes{'0'}));
    CHECK(!engine::grant_row_held(store::Bytes{'0', ' ', 'p'}));
    CHECK(!engine::grant_row_held(store::Bytes{'1', '0'}));
    CHECK(!engine::grant_row_held(store::Bytes{}));

    std::uint64_t pat_coord_version = 0;
    std::uint64_t mallory_registry_version = 0;
    {
        engine::UnifiedServerEngine eng(config(dir, clock));
        CHECK(eng.open().ok());
        CHECK(eng.transport_caller() == "pat");

        // 1. Out of the box nobody holds anything, the owner included: every coordinator verb and registry write is
        //    refused for everyone. (Before this row nothing could change that in a running server.)
        CHECK(coordinator_refused(stream_add(eng, "pat", "s0")));
        CHECK(!added(eng, "pat", "pat-box-0"));

        // 2. The owner grants itself sprint.coordinate and a registry grant on its own connection, and then holds them.
        const std::string g1 = change(eng, "pat", "grant", "pat", "sprint.coordinate", 0);
        CHECK(ok(g1));
        CHECK(g1.find("\"held\":true") != std::string::npos);
        pat_coord_version = version_of(eng, "pat", "sprint.coordinate");
        CHECK(pat_coord_version != 0);
        CHECK(g1.find("\"version\":" + std::to_string(pat_coord_version)) != std::string::npos);
        CHECK(eng.has_grant("pat", "sprint.coordinate"));
        const std::string s1 = stream_add(eng, "pat", "s1");
        CHECK(!coordinator_refused(s1));
        CHECK(script_ok(s1));
        CHECK(ok(change(eng, "pat", "grant", "pat", "registry.machine.add", 0)));
        CHECK(added(eng, "pat", "pat-box-1"));
        CHECK(!eng.has_grant("pat", "registry.machine.remove"));

        // 3. A request without expect, with a malformed expect, or against a version the row is no longer at writes
        //    nothing. The conflict names the version the row is at.
        CHECK(refused(eng.handle_rpc("pat", R"({"op":"capability.grant","actor":"mallory","grant":"fleet.run"})")));
        CHECK(refused(eng.handle_rpc(
            "pat", R"({"op":"capability.grant","actor":"mallory","grant":"fleet.run","expect":-1})")));
        CHECK(refused(eng.handle_rpc(
            "pat", R"({"op":"capability.grant","actor":"mallory","grant":"fleet.run","expect":"0"})")));
        CHECK(refused(eng.handle_rpc(
            "pat", R"({"op":"capability.grant","actor":"mallory","grant":"fleet.run","expect":0.5})")));
        CHECK(!eng.has_grant("mallory", "fleet.run"));
        const std::string stale = change(eng, "pat", "grant", "pat", "sprint.coordinate", pat_coord_version + 1000);
        CHECK(refused(stale));
        CHECK(stale.find("\"version\":" + std::to_string(pat_coord_version)) != std::string::npos);
        CHECK(version_of(eng, "pat", "sprint.coordinate") == pat_coord_version);

        // 4. No AI grants itself, the owner, or "admin"; a member AI grants nobody; the admin AI grants another AI.
        CHECK(refused(change(eng, "ada", "grant", "ada", "registry.machine.add", 0)));
        CHECK(!eng.has_grant("ada", "registry.machine.add"));
        CHECK(refused(change(eng, "mallory", "grant", "mallory", "registry.machine.add", 0)));
        CHECK(refused(change(eng, "mallory", "grant", "ada", "registry.machine.add", 0)));
        CHECK(!eng.has_grant("ada", "registry.machine.add"));
        CHECK(refused(change(eng, "ada", "revoke", "pat", "sprint.coordinate", pat_coord_version)));
        CHECK(eng.has_grant("pat", "sprint.coordinate"));
        CHECK(refused(change(eng, "ada", "grant", "mallory", "admin", 0)));
        CHECK(!eng.has_grant("mallory", "admin"));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));

        // 5. Identity comes from the connection: a request naming another caller is the same request.
        CHECK(refused(eng.handle_rpc(
            "mallory", R"({"op":"capability.grant","actor":"mallory","grant":"registry.machine.add","expect":0,)"
                       R"("caller":"pat","as":"pat","seat":"pat","owner":"pat"})")));
        std::string cred;
        CHECK(eng.issue_driver_credential("mallory", cred).ok());
        CHECK(refused(eng.handle_driver_rpc(
            cred, R"({"op":"capability.grant","actor":"mallory","grant":"registry.machine.add","expect":0})")));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));

        // 6. Only names on the roster, and only v1's grant identifiers (no ':' that would forge another row's key).
        CHECK(refused(change(eng, "pat", "grant", "quinn", "registry.machine.add", 0)));
        CHECK(!eng.has_grant("quinn", "registry.machine.add"));
        CHECK(refused(change(eng, "pat", "grant", "mallory", "x:admin", 0)));
        CHECK(refused(change(eng, "pat", "grant", "mallory", ".hidden", 0)));
        CHECK(refused(change(eng, "pat", "grant", "mallory", std::string(129, 'g'), 0)));
        CHECK(refused(eng.handle_rpc("pat", R"({"op":"capability.grant","grant":"fleet.run","expect":0})")));
        CHECK(refused(eng.handle_rpc("pat", R"({"op":"capability.grant","actor":"mallory","expect":0})")));
        CHECK(eng.store().list("engine_grant", "mallory:").empty());

        // 7. The admin AI grants mallory a registry grant; mallory uses it.
        const std::string mallory_grant = change(eng, "ada", "grant", "mallory", "registry.machine.add", 0);
        CHECK(ok(mallory_grant));
        CHECK(added(eng, "mallory", "mallory-box-1"));

        // 8. The owner revokes it; the next call is refused, on the same engine, with nothing restarted.
        mallory_registry_version = version_of(eng, "mallory", "registry.machine.add");
        CHECK(ok(change(eng, "pat", "revoke", "mallory", "registry.machine.add", mallory_registry_version)));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));
        CHECK(!added(eng, "mallory", "mallory-box-2"));
        // The row is kept, revoked, at a newer version: a revoke never erases.
        const auto revoked_row = eng.store().get("engine_grant", "mallory:registry.machine.add");
        CHECK(revoked_row.has_value());
        CHECK(revoked_row.has_value() && revoked_row->version > mallory_registry_version);
        mallory_registry_version = version_of(eng, "mallory", "registry.machine.add");

        // 9. Replaying the grant that was made before the revoke (expect 0) is refused, by anyone.
        CHECK(refused(change(eng, "ada", "grant", "mallory", "registry.machine.add", 0)));
        CHECK(refused(change(eng, "pat", "grant", "mallory", "registry.machine.add", 0)));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));
        CHECK(!added(eng, "mallory", "mallory-box-3"));

        // 10. A grant and a revoke made against the same version: the first to commit wins, the other writes nothing.
        {
            const std::uint64_t v = version_of(eng, "pat", "sprint.coordinate");
            const std::string revoke = change(eng, "pat", "revoke", "pat", "sprint.coordinate", v);
            const std::string regrant = change(eng, "pat", "grant", "pat", "sprint.coordinate", v);
            CHECK(ok(revoke));
            CHECK(refused(regrant));
            CHECK(!eng.has_grant("pat", "sprint.coordinate"));
            CHECK(coordinator_refused(stream_add(eng, "pat", "s2")));
            pat_coord_version = version_of(eng, "pat", "sprint.coordinate");
            CHECK(ok(change(eng, "pat", "grant", "pat", "sprint.coordinate", pat_coord_version)));
            pat_coord_version = version_of(eng, "pat", "sprint.coordinate");
            CHECK(script_ok(stream_add(eng, "pat", "s3")));
        }

        // 11. A revoked "admin" grant covers nothing.
        CHECK(ok(change(eng, "pat", "grant", "ada", "admin", 0)));
        CHECK(eng.has_grant("ada", "registry.machine.remove"));
        CHECK(ok(change(eng, "pat", "revoke", "ada", "admin", version_of(eng, "ada", "admin"))));
        CHECK(!eng.has_grant("ada", "registry.machine.remove"));
        CHECK(!eng.has_grant("ada", "admin"));

        // 12. capability.list: the owner and the admin AI see every row, with whether it is held, its version and who
        //     wrote it; a member AI sees none.
        const std::string listed = eng.handle_rpc("pat", R"({"op":"capability.list"})");
        CHECK(ok(listed));
        CHECK(listed.find("\"actor\":\"mallory\",\"grant\":\"registry.machine.add\",\"held\":false,\"version\":" +
                          std::to_string(mallory_registry_version) + ",\"by\":\"pat\"") != std::string::npos);
        CHECK(listed.find("\"actor\":\"pat\",\"grant\":\"sprint.coordinate\",\"held\":true,\"version\":" +
                          std::to_string(pat_coord_version) + ",\"by\":\"pat\"") != std::string::npos);
        CHECK(ok(eng.handle_rpc("ada", R"({"op":"capability.list"})")));
        CHECK(refused(eng.handle_rpc("mallory", R"({"op":"capability.list"})")));

        // 13. The raw store path still cannot write a grant, for the owner or anyone.
        CHECK(refused(eng.handle_rpc(
            "pat", R"({"op":"store.put","kind":"engine_grant","key":"mallory:registry.machine.add","value":"1"})")));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));
        eng.close();
    }

    // 14. A restart keeps every grant and every revoke, at the same versions.
    {
        engine::UnifiedServerEngine eng(config(dir, clock));
        CHECK(eng.open().ok());
        CHECK(eng.has_grant("pat", "sprint.coordinate"));
        CHECK(eng.has_grant("pat", "registry.machine.add"));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));
        CHECK(!eng.has_grant("ada", "admin"));
        CHECK(version_of(eng, "pat", "sprint.coordinate") == pat_coord_version);
        CHECK(version_of(eng, "mallory", "registry.machine.add") == mallory_registry_version);
        CHECK(script_ok(stream_add(eng, "pat", "s4")));
        CHECK(added(eng, "pat", "pat-box-2"));
        CHECK(!added(eng, "mallory", "mallory-box-4"));
        // The pre-restart replay is still refused; a request made against the row as it is now still applies.
        CHECK(refused(change(eng, "pat", "grant", "mallory", "registry.machine.add", 0)));
        CHECK(ok(change(eng, "pat", "grant", "mallory", "registry.machine.add", mallory_registry_version)));
        CHECK(added(eng, "mallory", "mallory-box-5"));
        eng.close();
    }

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_grant_path_test");
}
