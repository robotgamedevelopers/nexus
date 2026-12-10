// Verifies drivers.md C2: host_has_grant fails closed against the authoritative A2 Store
// grant table ("engine_grant") rather than answering true unconditionally.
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

        // 1. Fail-closed on empty/invalid/ungranted queries
        CHECK(!eng.has_grant("", "fleet.run"));
        CHECK(!eng.has_grant("mallory", ""));
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));
        CHECK(!eng.grant_capability("bad:actor", "fleet.run").ok());

        // 2. Ungranted records.star api_write MUST be refused (no A2 Store write)
        const std::string r1 = eng.handle_rpc(
            "mallory",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"unauth-box\","
            "\"actor\":\"mallory\",\"reason\":\"probe\",\"fields\":{\"user\":\"glenn\",\"os\":\"linux\",\"arch\":\"x86_64\",\"cores\":8,\"roles\":[\"bench\"]}}]}");
        CHECK(r1.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "unauth-box").has_value());

        // 3. Ungranted orchestrator.star api_apply MUST be refused
        const std::string r2 = eng.handle_rpc(
            "mallory",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/orchestrator.star\","
            "\"fn\":\"api_apply\",\"args\":[{\"actor\":\"mallory\",\"profile\":\"health\",\"run_id\":\"r1\"}]}");
        CHECK(r2.find("forbidden") != std::string::npos);

        // 4. Explicit grant allows ONLY that capability, not unrelated grants
        CHECK(eng.grant_capability("emma", "registry.machine.add").ok());
        CHECK(eng.has_grant("emma", "registry.machine.add"));
        CHECK(!eng.has_grant("emma", "fleet.run"));

        const std::string r3 = eng.handle_rpc(
            "emma",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"auth-box\","
            "\"actor\":\"emma\",\"reason\":\"granted\",\"fields\":{\"user\":\"glenn\",\"os\":\"linux\",\"arch\":\"x86_64\",\"cores\":8,\"roles\":[\"bench\"]}}]}");
        CHECK(r3.find("\"ok\":true") != std::string::npos);
        CHECK(eng.store().get("fleet_machine", "auth-box").has_value());

        const std::string r4 = eng.handle_rpc(
            "emma",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/orchestrator.star\","
            "\"fn\":\"api_apply\",\"args\":[{\"actor\":\"emma\",\"profile\":\"health\",\"run_id\":\"r2\"}]}");
        CHECK(r4.find("forbidden") != std::string::npos);

        // 5. Admin grant satisfies both fleet and registry capabilities
        CHECK(eng.grant_capability("rowan", "admin").ok());
        CHECK(eng.has_grant("rowan", "fleet.run"));
        CHECK(eng.has_grant("rowan", "registry.machine.add"));
    }

    // 6. Grants persist across engine restart; revoke immediately denies
    {
        engine::EngineConfig cfg;
        cfg.state_dir = dir;
        cfg.repo_root = NEXUS_REPO_ROOT;
        engine::UnifiedServerEngine eng2(cfg);
        CHECK(eng2.open().ok());

        CHECK(eng2.has_grant("emma", "registry.machine.add"));
        CHECK(eng2.has_grant("rowan", "fleet.run"));
        CHECK(!eng2.has_grant("mallory", "registry.machine.add"));

        CHECK(eng2.revoke_capability("emma", "registry.machine.add").ok());
        CHECK(!eng2.has_grant("emma", "registry.machine.add"));

        const std::string r5 = eng2.handle_rpc(
            "emma",
            "{\"op\":\"starlark.call\",\"module\":\"game/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"post-revoke-box\","
            "\"actor\":\"emma\",\"reason\":\"revoked\",\"fields\":{\"user\":\"glenn\",\"os\":\"linux\",\"arch\":\"x86_64\",\"cores\":8,\"roles\":[\"bench\"]}}]}");
        CHECK(r5.find("forbidden") != std::string::npos);
        CHECK(!eng2.store().get("fleet_machine", "post-revoke-box").has_value());
    }

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_host_grant_test");
}
