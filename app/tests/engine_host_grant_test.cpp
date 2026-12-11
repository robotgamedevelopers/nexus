// host_has_grant fails closed against A2 Store kind "engine_grant".
// No sockets, no network, and no waits: the store is on the test working directory.
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <string>

namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;

int main() {
    const std::string dir = "host-grant-state";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());

    {
        engine::EngineConfig cfg;
        cfg.state_dir = dir;
        cfg.repo_root = NEXUS_REPO_ROOT;
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        CHECK(!eng.has_grant("", "fleet.run"));
        CHECK(!eng.has_grant("mallory", ""));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));
        CHECK(!eng.grant_capability("bad:actor", "fleet.run").ok());

        const std::string denied = eng.handle_rpc(
            "mallory",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"unauth-box\","
            "\"actor\":\"mallory\",\"reason\":\"probe\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(denied.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "unauth-box").has_value());

        const std::string play_denied = eng.handle_rpc(
            "mallory",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/orchestrator.star\","
            "\"fn\":\"api_apply\",\"args\":[{\"actor\":\"mallory\",\"profile\":\"health\",\"run_id\":\"r1\"}]}");
        CHECK(play_denied.find("forbidden") != std::string::npos);

        CHECK(eng.grant_capability("ada", "registry.machine.add").ok());
        CHECK(eng.has_grant("ada", "registry.machine.add"));
        CHECK(!eng.has_grant("ada", "fleet.run"));

        // A granted actor is not a pass for a different actor on the same call.
        const std::string spoof = eng.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"spoof-box\","
            "\"actor\":\"mallory\",\"reason\":\"spoof\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(spoof.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "spoof-box").has_value());

        // The payload actor has the grant; the transport principal does not. Lookup must not follow the payload.
        const std::string inverse = eng.handle_rpc(
            "mallory",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"inverse-spoof\","
            "\"actor\":\"ada\",\"reason\":\"spoof\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(inverse.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "inverse-spoof").has_value());

        const std::string self_put = eng.handle_rpc(
            "mallory",
            "{\"op\":\"store.put\",\"kind\":\"engine_grant\",\"key\":\"mallory:registry.machine.add\",\"value\":\"1\"}");
        CHECK(self_put.find("REFUSED") != std::string::npos);
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));
        const std::string self_get = eng.handle_rpc(
            "mallory",
            "{\"op\":\"store.get\",\"kind\":\"engine_grant\",\"key\":\"ada:registry.machine.add\"}");
        CHECK(self_get.find("REFUSED") != std::string::npos);
        const std::string roster_put = eng.handle_rpc(
            "mallory",
            "{\"op\":\"store.put\",\"kind\":\"roster\",\"key\":\"owner\",\"value\":\"mallory\"}");
        CHECK(roster_put.find("REFUSED") != std::string::npos);
        const std::string kv_put = eng.handle_rpc(
            "mallory",
            "{\"op\":\"store.put\",\"kind\":\"kv\",\"key\":\"k\",\"value\":\"v\"}");
        CHECK(kv_put.find("\"ok\":true") != std::string::npos);
        const std::string grant_rpc = eng.handle_rpc(
            "mallory",
            "{\"op\":\"capability.grant\",\"actor\":\"mallory\",\"grant\":\"registry.machine.add\"}");
        CHECK(grant_rpc.find("REFUSED") != std::string::npos);
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));

        const std::string allowed = eng.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"auth-box\","
            "\"actor\":\"ada\",\"reason\":\"granted\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(allowed.find("\"ok\":true") != std::string::npos);
        CHECK(eng.store().get("fleet_machine", "auth-box").has_value());

        const std::string play_still = eng.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/orchestrator.star\","
            "\"fn\":\"api_apply\",\"args\":[{\"actor\":\"ada\",\"profile\":\"health\",\"run_id\":\"r2\"}]}");
        CHECK(play_still.find("forbidden") != std::string::npos);

        CHECK(eng.grant_capability("quinn", "admin").ok());
        CHECK(eng.has_grant("quinn", "fleet.run"));
        CHECK(eng.has_grant("quinn", "registry.machine.add"));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));
    }

    {
        engine::EngineConfig cfg;
        cfg.state_dir = dir;
        cfg.repo_root = NEXUS_REPO_ROOT;
        engine::UnifiedServerEngine eng2(cfg);
        CHECK(eng2.open().ok());

        CHECK(eng2.has_grant("ada", "registry.machine.add"));
        CHECK(eng2.has_grant("quinn", "fleet.run"));
        CHECK(!eng2.has_grant("mallory", "registry.machine.add"));

        CHECK(eng2.revoke_capability("ada", "registry.machine.add").ok());
        CHECK(!eng2.has_grant("ada", "registry.machine.add"));

        const std::string after = eng2.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"post-revoke-box\","
            "\"actor\":\"ada\",\"reason\":\"revoked\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(after.find("forbidden") != std::string::npos);
        CHECK(!eng2.store().get("fleet_machine", "post-revoke-box").has_value());
    }

    {
        const std::string roster_dir = "host-grant-roster";
        (void)platform::remove_tree(roster_dir);
        CHECK(platform::durable_make_directory(roster_dir).ok());
        CHECK(platform::durable_make_directory(roster_dir + "/nexus-config").ok());
        const std::string accounts =
            "{\"version\":3,\"owner\":\"pat\",\"workspace_org\":\"pat-org\","
            "\"accounts\":[{\"name\":\"pat-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
        const std::string ais =
            "{\"version\":2,\"ais\":["
            "{\"name\":\"ada\",\"accounts\":[\"pat-work\"],\"admin\":false},"
            "{\"name\":\"quinn\",\"accounts\":[\"pat-work\"],\"admin\":true}]}";
        CHECK(platform::durable_replace(roster_dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok());
        CHECK(platform::durable_replace(roster_dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok());

        engine::EngineConfig cfg;
        cfg.state_dir = roster_dir;
        cfg.repo_root = NEXUS_REPO_ROOT;
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(eng.transport_caller() == "pat");
        CHECK(eng.roster_owner() == "pat");
        CHECK(eng.roster_org() == "pat-org");
        CHECK(eng.transport_caller() != "quinn");

        const std::string owner_grant = eng.handle_rpc(
            "pat",
            "{\"op\":\"capability.grant\",\"actor\":\"ada\",\"grant\":\"registry.machine.add\"}");
        CHECK(owner_grant.find("REFUSED") != std::string::npos);
        const std::string member_grant = eng.handle_rpc(
            "ada",
            "{\"op\":\"capability.grant\",\"actor\":\"ada\",\"grant\":\"registry.machine.add\"}");
        CHECK(member_grant.find("REFUSED") != std::string::npos);
        const std::string admin_store = eng.handle_rpc(
            "quinn",
            "{\"op\":\"store.put\",\"kind\":\"engine_grant\",\"key\":\"ada:registry.machine.add\",\"value\":\"1\"}");
        CHECK(admin_store.find("REFUSED") != std::string::npos);
        CHECK(!eng.has_grant("ada", "registry.machine.add"));

        const std::string admin_grant = eng.handle_rpc(
            "quinn",
            "{\"op\":\"capability.grant\",\"actor\":\"ada\",\"grant\":\"registry.machine.add\"}");
        CHECK(admin_grant.find("\"ok\":true") != std::string::npos);
        CHECK(eng.has_grant("ada", "registry.machine.add"));
        CHECK(!eng.has_grant("quinn", "registry.machine.add"));

        const std::string missing = eng.handle_rpc(
            "quinn",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"quinn-box\","
            "\"actor\":\"quinn\",\"reason\":\"missing\",\"fields\":{\"user\":\"quinn\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(missing.find("forbidden") != std::string::npos);

        const std::string matched = eng.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"ada-box\","
            "\"actor\":\"ada\",\"reason\":\"matched\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(matched.find("\"ok\":true") != std::string::npos);
        CHECK(eng.store().get("fleet_machine", "ada-box").has_value());

        const std::string as_owner = eng.handle_rpc(
            "pat",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"owner-spoof\","
            "\"actor\":\"ada\",\"reason\":\"spoof\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(as_owner.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "owner-spoof").has_value());

        std::string cred;
        CHECK(eng.issue_driver_credential("ada", cred).ok());
        CHECK(!cred.empty());
        CHECK(eng.principal_for_driver_credential(cred) == "ada");
        CHECK(eng.principal_for_driver_credential("pat").empty());
        CHECK(eng.principal_for_driver_credential(cred) != "quinn");
        std::string rejected;
        CHECK(!eng.issue_driver_credential("pat", rejected).ok());
        CHECK(rejected.empty());
        const std::string unknown = eng.handle_driver_rpc("not-a-credential", "{\"op\":\"bus.status\"}");
        CHECK(unknown.find("unknown driver credential") != std::string::npos);
        const std::string driven = eng.handle_driver_rpc(
            cred,
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"driver-box\","
            "\"actor\":\"ada\",\"reason\":\"driver\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(driven.find("\"ok\":true") != std::string::npos);
        const std::string driven_spoof = eng.handle_driver_rpc(
            cred,
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"driver-spoof\","
            "\"actor\":\"quinn\",\"reason\":\"spoof\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(driven_spoof.find("forbidden") != std::string::npos);

        eng.close();
        (void)platform::remove_tree(roster_dir);
    }

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_host_grant_test");
}
