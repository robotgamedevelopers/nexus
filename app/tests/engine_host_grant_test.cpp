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

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_host_grant_test");
}
