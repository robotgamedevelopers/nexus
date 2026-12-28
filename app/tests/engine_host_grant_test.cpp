// host_has_grant fails closed against A2 Store kind "engine_grant".
// No sockets, no network, and no waits: the store is on the test working directory.
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <string>
#include <vector>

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
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"unauth-box\","
            "\"actor\":\"mallory\",\"reason\":\"probe\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(denied.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "unauth-box").has_value());

        const std::string play_denied = eng.handle_rpc(
            "mallory",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/orchestrator.star\","
            "\"fn\":\"api_apply\",\"args\":[{\"actor\":\"mallory\",\"profile\":\"health\",\"run_id\":\"r1\"}]}");
        CHECK(play_denied.find("forbidden") != std::string::npos);

        CHECK(eng.grant_capability("ada", "registry.machine.add").ok());
        CHECK(eng.has_grant("ada", "registry.machine.add"));
        CHECK(!eng.has_grant("ada", "fleet.run"));

        // A granted actor is not a pass for a different actor on the same call.
        const std::string spoof = eng.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"spoof-box\","
            "\"actor\":\"mallory\",\"reason\":\"spoof\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(spoof.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "spoof-box").has_value());

        // The payload actor has the grant; the transport principal does not. Lookup must not follow the payload.
        const std::string inverse = eng.handle_rpc(
            "mallory",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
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
        CHECK(kv_put.find("REFUSED") != std::string::npos);
        CHECK(!eng.store().get("kv", "k").has_value());
        const std::string unowned_user_put = eng.handle_rpc(
            "mallory",
            "{\"op\":\"store.put\",\"kind\":\"user.notes\",\"key\":\"k\",\"value\":\"v\"}");
        CHECK(unowned_user_put.find("REFUSED") != std::string::npos);
        CHECK(!eng.store().get("user.notes", "k").has_value());
        const std::string grant_rpc = eng.handle_rpc(
            "mallory",
            "{\"op\":\"capability.grant\",\"actor\":\"mallory\",\"grant\":\"registry.machine.add\"}");
        CHECK(grant_rpc.find("REFUSED") != std::string::npos);
        CHECK(!eng.has_grant("mallory", "registry.machine.add"));

        const std::string allowed = eng.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"auth-box\","
            "\"actor\":\"ada\",\"reason\":\"granted\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(allowed.find("\"ok\":true") != std::string::npos);
        CHECK(eng.store().get("fleet_machine", "auth-box").has_value());

        const std::string play_still = eng.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/orchestrator.star\","
            "\"fn\":\"api_apply\",\"args\":[{\"actor\":\"ada\",\"profile\":\"health\",\"run_id\":\"r2\"}]}");
        CHECK(play_still.find("forbidden") != std::string::npos);

        // The commit guard's people are set through the verb by an AI with the capability only, whoever the request says.
        const auto set_people = [&](const char* who, const char* req) {
            return eng.handle_rpc(who, std::string("{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/orchestrator.star\","
                                                   "\"fn\":\"api_set_guard_people\",\"args\":[") + req + "]}");
        };
        CHECK(set_people("mallory", R"({"people":["orla@example.com"]})").find("forbidden") != std::string::npos);
        CHECK(set_people("mallory", R"({"actor":"quinn","people":["orla@example.com"]})").find("forbidden") !=
              std::string::npos);
        CHECK(!eng.store().get("fleet_commit_guard", "owner").has_value());

        CHECK(eng.grant_capability("quinn", "admin").ok());
        CHECK(set_people("quinn", R"({"people":[]})").find("no_guarded_person") != std::string::npos);
        CHECK(set_people("quinn", R"({"people":["orla@example.com"],"dry_run":true})").find("\"ok\":true") !=
              std::string::npos);
        CHECK(!eng.store().get("fleet_commit_guard", "owner").has_value());
        CHECK(set_people("quinn", R"({"people":["Orla@Example.com"],"reason":"set up"})").find("orla@example.com") !=
              std::string::npos);
        CHECK(eng.store().get("fleet_commit_guard", "owner").has_value());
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
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"post-revoke-box\","
            "\"actor\":\"ada\",\"reason\":\"revoked\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(after.find("forbidden") != std::string::npos);
        CHECK(!eng2.store().get("fleet_machine", "post-revoke-box").has_value());
    }

    {
        // t-sp-owner-config: the mas-bandwidth owner is the config's "mas_owner". Absent, no owner holds the
        // domain: no name is built in, whoever the install's owner is.
        const std::string mas_dir = "host-grant-mas-owner";
        (void)platform::remove_tree(mas_dir);
        CHECK(platform::durable_make_directory(mas_dir).ok());
        CHECK(platform::durable_make_directory(mas_dir + "/nexus-config").ok());
        const std::string ais =
            "{\"version\":2,\"ais\":[{\"name\":\"wren\",\"accounts\":[\"orla-work\"],\"admin\":true}]}";
        CHECK(platform::durable_replace(mas_dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok());
        const auto load_with = [&](const std::string& top, engine::ConfiguredRoster& out) {
            const std::string accounts =
                "{\"version\":3," + top +
                "\"accounts\":[{\"name\":\"orla-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
            CHECK(platform::durable_replace(mas_dir + "/nexus-config/accounts.json", accounts.data(), accounts.size())
                      .ok());
            return engine::load_configured_roster(mas_dir, out);
        };
        engine::ConfiguredRoster named;
        CHECK(load_with("\"owner\":\"orla\",\"mas_owner\":\"orla\",", named).ok());
        CHECK(named.owner == "orla" && named.mas_owner == "orla");
        engine::ConfiguredRoster other;
        CHECK(load_with("\"owner\":\"orla\",\"mas_owner\":\"ives\",", other).ok());
        CHECK(other.owner == "orla" && other.mas_owner == "ives");
        engine::ConfiguredRoster absent;
        CHECK(load_with("\"owner\":\"orla\",", absent).ok());
        CHECK(absent.owner == "orla" && absent.mas_owner.empty());
        // The old built-in owner name gets nothing by being the owner.
        engine::ConfiguredRoster old_name;
        CHECK(load_with("\"owner\":\"glenn\",", old_name).ok());
        CHECK(old_name.owner == "glenn" && old_name.mas_owner.empty());
        engine::ConfiguredRoster bad;
        // Set aside, and nobody has it: the server opens.
        CHECK(load_with("\"owner\":\"orla\",\"mas_owner\":\"../ives\",", bad).ok() && bad.mas_owner.empty() && bad.incomplete);
        CHECK(load_with("\"owner\":\"orla\",\"mas_owner\":7,", bad).ok() && bad.mas_owner.empty() && bad.incomplete);

        // The cutover records the same owner on the seats it migrates; one already given stays, a bad config refuses.
        nexus::app::migration::HandoverOptions handover;
        handover.v1.v1_server_dir = mas_dir;
        CHECK(!engine::give_handover_owner(handover).ok() && handover.owner.empty() && handover.mas_owner.empty());
        CHECK(load_with("\"owner\":\"orla\",\"mas_owner\":\"orla\",", named).ok());
        CHECK(engine::give_handover_owner(handover).ok() && handover.owner == "orla" && handover.mas_owner == "orla");
        handover.owner = "ives";
        handover.mas_owner.clear();
        CHECK(engine::give_handover_owner(handover).ok() && handover.owner == "ives" && handover.mas_owner == "orla");
        handover.mas_owner = "ives";
        CHECK(engine::give_handover_owner(handover).ok() && handover.owner == "ives" && handover.mas_owner == "ives");
        nexus::app::migration::HandoverOptions no_config;
        no_config.v1.v1_server_dir = mas_dir + "/none";
        CHECK(engine::give_handover_owner(no_config).ok() && no_config.owner.empty() && no_config.mas_owner.empty());
        engine::EngineConfig cfg;
        cfg.state_dir = mas_dir;
        cfg.repo_root = NEXUS_REPO_ROOT;
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(eng.roster_owner() == "orla");
        CHECK(eng.roster_mas_owner() == "orla");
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

        // Row 5.9: the owner may grant, but every grant names the row's version it was made against (expect).
        const std::string owner_grant = eng.handle_rpc(
            "pat",
            "{\"op\":\"capability.grant\",\"actor\":\"ada\",\"grant\":\"registry.machine.add\"}");
        CHECK(owner_grant.find("REFUSED") != std::string::npos);
        CHECK(owner_grant.find("needs expect") != std::string::npos);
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
            "{\"op\":\"capability.grant\",\"actor\":\"ada\",\"grant\":\"registry.machine.add\",\"expect\":0}");
        CHECK(admin_grant.find("\"ok\":true") != std::string::npos);
        CHECK(eng.has_grant("ada", "registry.machine.add"));
        CHECK(!eng.has_grant("quinn", "registry.machine.add"));

        const std::string missing = eng.handle_rpc(
            "quinn",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"quinn-box\","
            "\"actor\":\"quinn\",\"reason\":\"missing\",\"fields\":{\"user\":\"quinn\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(missing.find("forbidden") != std::string::npos);

        const std::string matched = eng.handle_rpc(
            "ada",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"ada-box\","
            "\"actor\":\"ada\",\"reason\":\"matched\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(matched.find("\"ok\":true") != std::string::npos);
        CHECK(eng.store().get("fleet_machine", "ada-box").has_value());

        const std::string as_owner = eng.handle_rpc(
            "pat",
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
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
        // The driver's presence changes reach the same bus used for peer delivery.
        const auto tools = eng.handle_driver_rpc(cred, R"({"jsonrpc":"2.0","id":301,"method":"tools/list","params":{}})");
        CHECK(tools.find("nexus_duty") != std::string::npos);
        const auto off = eng.handle_driver_rpc(cred,
            R"({"jsonrpc":"2.0","id":302,"method":"tools/call","params":{"name":"nexus_duty","arguments":{"state":"off"}}})");
        CHECK(off.find("off duty") != std::string::npos);
        CHECK(eng.bus().presence("ada").duty == nexus::app::bus::Duty::Off);
        CHECK(eng.bus().presence("quinn").duty != nexus::app::bus::Duty::Off);
        const auto back = eng.handle_driver_rpc(cred,
            R"({"jsonrpc":"2.0","id":303,"method":"tools/call","params":{"name":"nexus_duty","arguments":{"state":"on"}}})");
        CHECK(back.find("since you were last here") != std::string::npos);
        CHECK(eng.bus().presence("ada").duty == nexus::app::bus::Duty::On);
        const std::string driven = eng.handle_driver_rpc(
            cred,
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"driver-box\","
            "\"actor\":\"ada\",\"reason\":\"driver\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(driven.find("\"ok\":true") != std::string::npos);
        const std::string driven_spoof = eng.handle_driver_rpc(
            cred,
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"driver-spoof\","
            "\"actor\":\"quinn\",\"reason\":\"spoof\",\"fields\":{\"user\":\"ada\",\"os\":\"linux\",\"arch\":\"x86_64\"}}]}");
        CHECK(driven_spoof.find("forbidden") != std::string::npos);

        // Audit 01 H-1 (Row 1.1): store.put / store.get allow only the configured owner and user.* kinds.
        {
            const std::string ok_put = eng.handle_rpc(
                "pat",
                R"({"op":"store.put","kind":"user.notes","key":"memo","value":"hello-owner"})");
            CHECK(ok_put.find("\"ok\":true") != std::string::npos);
            const std::string ok_get = eng.handle_rpc(
                "pat",
                R"({"op":"store.get","kind":"user.notes","key":"memo"})");
            CHECK(ok_get.find("\"ok\":true") != std::string::npos);
            CHECK(ok_get.find("\"found\":true") != std::string::npos);
            CHECK(ok_get.find("hello-owner") != std::string::npos);

            const std::string ok_put2 = eng.handle_rpc(
                "pat",
                R"({"op":"store.put","kind":"user.prefs_1-a.b","key":"k","value":"v2"})");
            CHECK(ok_put2.find("\"ok\":true") != std::string::npos);

            // Length cap boundary on the full "user.<name>" kind string (max 64 bytes = "user." + 59-byte <name>):
            // 64 bytes is allowed for owner; 65 bytes is refused even for owner.
            const std::string kind64 = "user." + std::string(59, 'a');
            CHECK(kind64.size() == 64);
            const std::string put64 = eng.handle_rpc(
                "pat",
                "{\"op\":\"store.put\",\"kind\":\"" + kind64 + "\",\"key\":\"k64\",\"value\":\"val-64\"}");
            CHECK(put64.find("\"ok\":true") != std::string::npos);
            const std::string get64 = eng.handle_rpc(
                "pat",
                "{\"op\":\"store.get\",\"kind\":\"" + kind64 + "\",\"key\":\"k64\"}");
            CHECK(get64.find("\"ok\":true") != std::string::npos);
            CHECK(get64.find("\"found\":true") != std::string::npos);
            CHECK(get64.find("val-64") != std::string::npos);

            const std::string kind65 = "user." + std::string(60, 'a');
            CHECK(kind65.size() == 65);
            const std::string put65 = eng.handle_rpc(
                "pat",
                "{\"op\":\"store.put\",\"kind\":\"" + kind65 + "\",\"key\":\"k65\",\"value\":\"val-65\"}");
            CHECK(put65.find("\"ok\":false") != std::string::npos);
            CHECK(put65.find("REFUSED: store.put only accepts allow-listed user.* kinds") != std::string::npos);
            CHECK(!eng.store().get(kind65, "k65").has_value());
            const std::string get65 = eng.handle_rpc(
                "pat",
                "{\"op\":\"store.get\",\"kind\":\"" + kind65 + "\",\"key\":\"k65\"}");
            CHECK(get65.find("\"ok\":false") != std::string::npos);
            CHECK(get65.find("REFUSED: store.get only accepts allow-listed user.* kinds") != std::string::npos);

            // Omitted kind and non-string kind values fail closed (no implicit "kv" fallback).
            CHECK(eng.handle_rpc("pat", R"({"op":"store.put","key":"k","value":"v"})")
                      .find("REFUSED: store.put only accepts allow-listed user.* kinds") != std::string::npos);
            CHECK(eng.handle_rpc("pat", R"({"op":"store.get","key":"k"})")
                      .find("REFUSED: store.get only accepts allow-listed user.* kinds") != std::string::npos);
            const char* non_string_kinds[] = {
                "123",
                "true",
                "false",
                "null",
                "[\"user.notes\"]",
                "{\"name\":\"user.notes\"}",
            };
            for (const char* raw_kind : non_string_kinds) {
                const std::string ns_put = eng.handle_rpc(
                    "pat",
                    std::string("{\"op\":\"store.put\",\"kind\":") + raw_kind +
                        ",\"key\":\"ns\",\"value\":\"v\"}");
                CHECK(ns_put.find("\"ok\":false") != std::string::npos);
                CHECK(ns_put.find("REFUSED: store.put only accepts allow-listed user.* kinds") != std::string::npos);
                const std::string ns_get = eng.handle_rpc(
                    "pat",
                    std::string("{\"op\":\"store.get\",\"kind\":") + raw_kind +
                        ",\"key\":\"ns\"}");
                CHECK(ns_get.find("\"ok\":false") != std::string::npos);
                CHECK(ns_get.find("REFUSED: store.get only accepts allow-listed user.* kinds") != std::string::npos);
            }

            // Explicit character-class rejections on user.<name>: uppercase, non-ASCII UTF-8 / high byte, and embedded NUL.
            CHECK(eng.handle_rpc("pat", R"({"op":"store.put","kind":"user.Notes","key":"u","value":"v"})")
                      .find("REFUSED: store.put only accepts allow-listed user.* kinds") != std::string::npos);
            CHECK(eng.handle_rpc("pat", R"({"op":"store.get","kind":"user.Notes","key":"u"})")
                      .find("REFUSED: store.get only accepts allow-listed user.* kinds") != std::string::npos);
            CHECK(!eng.store().get("user.Notes", "u").has_value());

            const std::string utf8_put = eng.handle_rpc(
                "pat",
                "{\"op\":\"store.put\",\"kind\":\"user.caf\xc3\xa9\",\"key\":\"u8\",\"value\":\"v\"}");
            CHECK(utf8_put.find("\"ok\":false") != std::string::npos);
            CHECK(utf8_put.find("REFUSED: store.put only accepts allow-listed user.* kinds") != std::string::npos);
            const std::string utf8_get = eng.handle_rpc(
                "pat",
                "{\"op\":\"store.get\",\"kind\":\"user.caf\xc3\xa9\",\"key\":\"u8\"}");
            CHECK(utf8_get.find("\"ok\":false") != std::string::npos);
            CHECK(utf8_get.find("REFUSED: store.get only accepts allow-listed user.* kinds") != std::string::npos);
            const std::string highbyte_put = eng.handle_rpc(
                "pat",
                "{\"op\":\"store.put\",\"kind\":\"user.bad\x80\",\"key\":\"hb\",\"value\":\"v\"}");
            CHECK(highbyte_put.find("\"ok\":false") != std::string::npos);

            // Embedded NUL via JSON \u0000 escape (decodes to std::string("user.a\0b", 8)) and via literal '\0' byte.
            const std::string nul_kind("user.a\0b", 8);
            const std::string nul_esc_put = eng.handle_rpc(
                "pat",
                R"({"op":"store.put","kind":"user.a\u0000b","key":"nul","value":"v"})");
            CHECK(nul_esc_put.find("\"ok\":false") != std::string::npos);
            CHECK(nul_esc_put.find("REFUSED: store.put only accepts allow-listed user.* kinds") != std::string::npos);
            const std::string nul_esc_get = eng.handle_rpc(
                "pat",
                R"({"op":"store.get","kind":"user.a\u0000b","key":"nul"})");
            CHECK(nul_esc_get.find("\"ok\":false") != std::string::npos);
            CHECK(nul_esc_get.find("REFUSED: store.get only accepts allow-listed user.* kinds") != std::string::npos);
            const std::string nul_raw_req =
                std::string("{\"op\":\"store.put\",\"kind\":\"") + nul_kind +
                "\",\"key\":\"nul\",\"value\":\"v\"}";
            CHECK(eng.handle_rpc("pat", nul_raw_req).find("\"ok\":false") != std::string::npos);
            CHECK(!eng.store().get(nul_kind, "nul").has_value());
            CHECK(!eng.store().get("user.a", "nul").has_value());

            const char* refused_kinds[] = {
                "driver_session",
                "driver_transcript",
                "driver_transcript_entry",
                "driver_transcript_aside",
                "sprint",
                "fleet_machine",
                "fleet_history",
                "bus.msg",
                "bus.meta",
                "bus.wake",
                "bus.board",
                "bus.quarantine",
                "bus.aside_owed",
                "bus_state",
                "client.ui_layer",
                "engine_grant",
                "roster",
                "session_create_outbox",
                "kv",
                "",
                "user.",
                "user..escape",
                "user.Notes",
                "user.bad/slash",
                "user.bad:colon",
                "user.-dash",
                "USER.notes",
            };
            const std::string sentinel = "h1-sentinel-payload";
            const std::vector<std::uint8_t> sentinel_bytes(sentinel.begin(), sentinel.end());
            for (const char* bad_kind : refused_kinds) {
                const std::string put_bad = eng.handle_rpc(
                    "pat",
                    std::string("{\"op\":\"store.put\",\"kind\":\"") + bad_kind +
                        "\",\"key\":\"h1-probe\",\"value\":\"hijack\"}");
                CHECK(put_bad.find("\"ok\":false") != std::string::npos);
                CHECK(put_bad.find("REFUSED: store.put only accepts allow-listed user.* kinds") != std::string::npos);
                if (bad_kind[0] != '\0') {
                    CHECK(!eng.store().get(bad_kind, "h1-probe").has_value());
                    CHECK(eng.store().transact([&](nexus::app::store::Transaction& tx) {
                        return tx.put(bad_kind, "h1-read-probe", sentinel_bytes);
                    }).is_ok());
                }
                const std::string get_bad = eng.handle_rpc(
                    "pat",
                    std::string("{\"op\":\"store.get\",\"kind\":\"") + bad_kind +
                        "\",\"key\":\"h1-read-probe\"}");
                CHECK(get_bad.find("\"ok\":false") != std::string::npos);
                CHECK(get_bad.find("REFUSED: store.get only accepts allow-listed user.* kinds") != std::string::npos);
                CHECK(get_bad.find("\"found\"") == std::string::npos);
                CHECK(get_bad.find(sentinel) == std::string::npos);
            }
            const std::string fleet_get_bad = eng.handle_rpc(
                "pat",
                R"({"op":"store.get","kind":"fleet_machine","key":"ada-box"})");
            CHECK(fleet_get_bad.find("REFUSED: store.get only accepts allow-listed user.* kinds") != std::string::npos);
            CHECK(fleet_get_bad.find("\"found\"") == std::string::npos);
            CHECK(fleet_get_bad.find("ada") == std::string::npos);

            // Configured roster AI seats ("ada" member, "quinn" admin) pass transport/roster authentication and
            // are refused at the store.put / store.get owner gate.
            for (const char* roster_seat : {"ada", "quinn"}) {
                const std::string put_no = eng.handle_rpc(
                    roster_seat,
                    R"({"op":"store.put","kind":"user.notes","key":"forged","value":"by-ai"})");
                CHECK(put_no.find("\"ok\":false") != std::string::npos);
                CHECK(put_no.find("REFUSED: store.put requires the configured owner principal") != std::string::npos);
                const std::string get_no = eng.handle_rpc(
                    roster_seat,
                    R"({"op":"store.get","kind":"user.notes","key":"memo"})");
                CHECK(get_no.find("\"ok\":false") != std::string::npos);
                CHECK(get_no.find("REFUSED: store.get requires the configured owner principal") != std::string::npos);
                CHECK(get_no.find("hello-owner") == std::string::npos);
            }

            // Empty caller is stopped earlier at the transport identity gate; unconfigured principals
            // ("mallory", "server") are stopped earlier at the roster seat gate.
            CHECK(eng.handle_rpc("", R"({"op":"store.put","kind":"user.notes","key":"forged","value":"by-empty"})")
                      .find("REFUSED: missing caller identity") != std::string::npos);
            CHECK(eng.handle_rpc("", R"({"op":"store.get","kind":"user.notes","key":"memo"})")
                      .find("REFUSED: missing caller identity") != std::string::npos);
            for (const char* unconfigured : {"mallory", "server"}) {
                const std::string put_unconf = eng.handle_rpc(
                    unconfigured,
                    R"({"op":"store.put","kind":"user.notes","key":"forged","value":"by-unconf"})");
                CHECK(put_unconf.find("REFUSED: caller is not a configured seat") != std::string::npos);
                const std::string get_unconf = eng.handle_rpc(
                    unconfigured,
                    R"({"op":"store.get","kind":"user.notes","key":"memo"})");
                CHECK(get_unconf.find("REFUSED: caller is not a configured seat") != std::string::npos);
                CHECK(get_unconf.find("hello-owner") == std::string::npos);
            }
            CHECK(!eng.store().get("user.notes", "forged").has_value());

            // Driver credentials resolve to configured AI seats ("ada", "quinn") and also hit the owner gate.
            std::string quinn_cred;
            CHECK(eng.issue_driver_credential("quinn", quinn_cred).ok());
            for (const std::string& dcred : {cred, quinn_cred}) {
                CHECK(eng.handle_driver_rpc(
                             dcred, R"({"op":"store.put","kind":"user.notes","key":"forged","value":"by-driver"})")
                          .find("REFUSED: store.put requires the configured owner principal") != std::string::npos);
                const std::string dget = eng.handle_driver_rpc(
                    dcred, R"({"op":"store.get","kind":"user.notes","key":"memo"})");
                CHECK(dget.find("REFUSED: store.get requires the configured owner principal") != std::string::npos);
                CHECK(dget.find("hello-owner") == std::string::npos);
                CHECK(eng.handle_driver_rpc(
                             dcred, R"json({"op":"store.put","kind":"driver_session","key":"quinn","value":"{\"ai_name\":\"quinn\",\"binary\":\"/bin/sh\"}"})json")
                          .find("REFUSED: store.put requires the configured owner principal") != std::string::npos);
            }
            CHECK(!eng.store().get("driver_session", "quinn").has_value());
        }

        eng.close();
        (void)platform::remove_tree(roster_dir);
    }


    auto write_str = [](const std::string& path, const std::string& data) {
        return platform::durable_replace(path, data.data(), data.size());
    };

    // L2 (0)+(a)+(d): Admin demotion re-walls the AI (vault is_admin follows roster on restart),
    // removed admin is demoted, and seat_account comes from the seat registry (never payload).
    {
        const std::string demote_dir = "host-grant-demote-state";
        (void)platform::remove_tree(demote_dir);
        CHECK(platform::durable_make_directory(demote_dir).ok());
        CHECK(platform::durable_make_directory(demote_dir + "/nexus-config").ok());
        const std::string accounts_json =
            R"({"version":2,"owner":"pat","accounts":[{"name":"ada-acct","provider":"claude"},{"name":"bobby-acct","provider":"codex"}]})";
        CHECK(write_str(demote_dir + "/nexus-config/accounts.json", accounts_json).ok());
        const std::string ais_v1 =
            R"({"version":2,"ais":[{"name":"ada","admin":true,"accounts":["ada-acct"]},{"name":"bobby","admin":false,"accounts":["bobby-acct"]}]})";
        CHECK(write_str(demote_dir + "/nexus-config/ais.json", ais_v1).ok());

        {
            engine::EngineConfig cfg;
            cfg.state_dir = demote_dir;
            cfg.repo_root = NEXUS_REPO_ROOT;
            engine::UnifiedServerEngine eng(cfg);
            CHECK(eng.open().ok());
            CHECK(eng.seat_is_admin("ada"));
            CHECK(!eng.seat_is_admin("bobby"));
            CHECK(eng.vault().find_seat("ada") != nullptr && eng.vault().find_seat("ada")->is_admin);
            CHECK(eng.vault().find_seat("bobby") != nullptr && !eng.vault().find_seat("bobby")->is_admin);
            CHECK(eng.seat_account("ada") == "ada-acct");
            CHECK(eng.seat_account("bobby") == "bobby-acct");
            eng.close();
        }

        // Demote `ada` to non-admin, promote `bobby` to admin -> reopen MUST update vault is_admin so `ada` is re-walled!
        const std::string ais_v2 =
            R"({"version":2,"ais":[{"name":"ada","admin":false,"accounts":["ada-acct"]},{"name":"bobby","admin":true,"accounts":["bobby-acct"]}]})";
        CHECK(write_str(demote_dir + "/nexus-config/ais.json", ais_v2).ok());
        {
            engine::EngineConfig cfg;
            cfg.state_dir = demote_dir;
            cfg.repo_root = NEXUS_REPO_ROOT;
            engine::UnifiedServerEngine eng(cfg);
            CHECK(eng.open().ok());
            CHECK(!eng.seat_is_admin("ada"));
            CHECK(eng.seat_is_admin("bobby"));
            CHECK(eng.vault().find_seat("ada") != nullptr && !eng.vault().find_seat("ada")->is_admin);
            CHECK(eng.vault().find_seat("bobby") != nullptr && eng.vault().find_seat("bobby")->is_admin);
            eng.close();
        }

        // Remove `bobby` (former admin) from roster -> reopen MUST demote removed vault seat so it cannot stay unwalled!
        const std::string ais_v3 =
            R"({"version":2,"ais":[{"name":"ada","admin":true,"accounts":["ada-acct"]}]})";
        CHECK(write_str(demote_dir + "/nexus-config/ais.json", ais_v3).ok());
        {
            engine::EngineConfig cfg;
            cfg.state_dir = demote_dir;
            cfg.repo_root = NEXUS_REPO_ROOT;
            engine::UnifiedServerEngine eng(cfg);
            CHECK(eng.open().ok());
            CHECK(eng.seat_is_admin("ada"));
            CHECK(!eng.seat_is_admin("bobby"));
            CHECK(eng.vault().find_seat("bobby") != nullptr && !eng.vault().find_seat("bobby")->is_admin);
            eng.close();
        }
        (void)platform::remove_tree(demote_dir);
    }

    // L2 (b): Owner/AI name collision refused at roster load.
    {
        const std::string col_dir = "host-grant-owner-collision";
        (void)platform::remove_tree(col_dir);
        CHECK(platform::durable_make_directory(col_dir).ok());
        CHECK(platform::durable_make_directory(col_dir + "/nexus-config").ok());
        CHECK(write_str(
                  col_dir + "/nexus-config/accounts.json",
                  R"({"version":2,"owner":"Ada.","accounts":[{"name":"a1","provider":"claude"}]})")
                  .ok());
        CHECK(write_str(
                  col_dir + "/nexus-config/ais.json",
                  R"({"version":2,"ais":[{"name":"ada","admin":true,"accounts":["a1"]}]})")
                  .ok());
        engine::ConfiguredRoster r;
        const auto said = [&r](const std::string& what) {
            for (const auto& line : r.notices) if (line.find(what) != std::string::npos) return true;
            return false;
        };
        CHECK(engine::load_configured_roster(col_dir, r).ok());
        CHECK(r.ais.empty() && r.admin_name.empty() && r.incomplete);
        CHECK(said("collides with owner"));

        CHECK(write_str(
                  col_dir + "/nexus-config/accounts.json",
                  R"({"version":2,"owner":"pat","accounts":[{"name":"a1","provider":"claude"},{"name":"a2","provider":"codex"}]})")
                  .ok());
        for (const char* roster : {
                 R"({"version":2,"ais":[{"name":"ada","admin":false,"accounts":["a1"]},{"name":"Ada","admin":true,"accounts":["a2"]}]})",
                 R"({"version":2,"ais":[{"name":"Ada","admin":true,"accounts":["a2"]},{"name":"ada","admin":false,"accounts":["a1"]}]})"}) {
            CHECK(write_str(col_dir + "/nexus-config/ais.json", roster).ok());
            // The first keeps the name, with its own right and no other's.
            CHECK(engine::load_configured_roster(col_dir, r).ok());
            CHECK(r.ais.size() == 1 && r.is_admin.size() == 1 && r.is_admin[0] == (r.ais[0] == "Ada"));
            CHECK(said("duplicate of"));
        }

        CHECK(write_str(
                  col_dir + "/nexus-config/ais.json",
                  R"({"version":2,"ais":[{"name":"ada.1","admin":true,"accounts":["a1"]}]})")
                  .ok());
        CHECK(engine::load_configured_roster(col_dir, r).ok());
        CHECK(r.ais.empty() && r.admin_name.empty());
        CHECK(said("the AI \"ada.1\" is set aside"));
        (void)platform::remove_tree(col_dir);
    }

    // L2 (e): Unnamed roster (claude, codex) accepted cleanly.
    {
        const std::string unnamed_dir = "host-grant-unnamed-roster";
        (void)platform::remove_tree(unnamed_dir);
        CHECK(platform::durable_make_directory(unnamed_dir).ok());
        CHECK(platform::durable_make_directory(unnamed_dir + "/nexus-config").ok());
        CHECK(write_str(
                  unnamed_dir + "/nexus-config/accounts.json",
                  R"({"version":2,"owner":"pat","accounts":[{"name":"a1","provider":"claude"},{"name":"a2","provider":"codex"}]})")
                  .ok());
        CHECK(write_str(
                  unnamed_dir + "/nexus-config/ais.json",
                  R"({"version":2,"ais":[{"name":"claude","admin":true,"accounts":["a1"]},{"name":"codex","admin":false,"accounts":["a2"]}]})")
                  .ok());
        engine::EngineConfig cfg;
        cfg.state_dir = unnamed_dir;
        cfg.repo_root = NEXUS_REPO_ROOT;
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(eng.seat_is_admin("claude"));
        CHECK(!eng.seat_is_admin("codex"));
        CHECK(eng.seat_account("claude") == "a1");
        CHECK(eng.seat_account("codex") == "a2");
        eng.close();
        (void)platform::remove_tree(unnamed_dir);
    }

    // L2 (f): Mixed named/harness roster collision refused cleanly.
    {
        const std::string mixed_dir = "host-grant-mixed-roster";
        (void)platform::remove_tree(mixed_dir);
        CHECK(platform::durable_make_directory(mixed_dir).ok());
        CHECK(platform::durable_make_directory(mixed_dir + "/nexus-config").ok());
        CHECK(write_str(
                  mixed_dir + "/nexus-config/accounts.json",
                  R"({"version":2,"owner":"pat","accounts":[{"name":"a1","provider":"claude"},{"name":"a2","provider":"codex"}]})")
                  .ok());
        CHECK(write_str(
                  mixed_dir + "/nexus-config/ais.json",
                  R"({"version":2,"ais":[{"name":"ada","admin":true,"accounts":["a1"]},{"name":"claude","admin":false,"accounts":["a2"]}]})")
                  .ok());
        engine::ConfiguredRoster r;
        CHECK(engine::load_configured_roster(mixed_dir, r).ok());
        CHECK(r.ais == std::vector<std::string>{"ada"} && r.admin_name == "ada");
        CHECK(!r.notices.empty() && r.notices[0].find("harness") != std::string::npos);
        (void)platform::remove_tree(mixed_dir);
    }

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_host_grant_test");
}
