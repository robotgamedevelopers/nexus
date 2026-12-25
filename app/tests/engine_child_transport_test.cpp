// Engine JSON-RPC binds is_child from the accepted connection or the driver
// credential. The request body cannot set it. An admin's child is given what the admin is (v1),
// nexus_secrets exec and nexus_fleet secrets too, and the audit says whose call it was.
#include "app/engine/engine.h"
#include "app/store/fs.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <string>
#include <utility>

namespace engine = nexus::app::engine;
namespace drivers = nexus::app::drivers;
namespace platform = nexus::core::platform;

namespace {

int next_id = 1;

std::string rpc(const std::string& tool, const std::string& arguments, const std::string& extra_root = {}) {
    const int id = next_id++;
    return std::string("{\"jsonrpc\":\"2.0\",\"id\":") + std::to_string(id) + extra_root +
           ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
           "\",\"arguments\":" + arguments + "}}";
}

// The call that gave `reply`, the last one, is in the broker's audit as a sub-agent's. A sub-agent is answered as its AI
// is, so the record is what shows the mark.
bool marked_child(const engine::UnifiedServerEngine& eng, const std::string& reply) {
    const auto calls = eng.tool_audit();
    return !reply.empty() && !calls.empty() && calls.back().is_child;
}

bool reached_runner(const std::string& reply) {
    if (reply.find("v2-secrets-exec-scope") != std::string::npos) return false;
    return reply.find("SECRETS EXEC ERROR") != std::string::npos ||
           reply.find("NOVA BRIDGE ERROR") != std::string::npos ||
           reply.find("helper bridge requires async transport") != std::string::npos;
}

void write_roster(const std::string& dir) {
    CHECK(platform::durable_make_directory(dir + "/nexus-config").ok());
    const std::string accounts =
        "{\"version\":3,\"owner\":\"pat\",\"workspace_org\":\"pat-org\","
        "\"accounts\":[{\"name\":\"pat-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
    const std::string ais =
        "{\"version\":2,\"ais\":["
        "{\"name\":\"ada\",\"accounts\":[\"pat-work\"],\"admin\":false},"
        "{\"name\":\"quinn\",\"accounts\":[\"pat-work\"],\"admin\":true}]}";
    CHECK(platform::durable_replace(dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok());
    CHECK(platform::durable_replace(dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok());
}

// Fail stop (row 3.8, ENG-4) on a seat's own connection: once a commit failed, its harness is sent nothing, and a direct
// caller by driver credential gets the store's code in place of an answer. Catches a call that still runs, or an answer
// of an uncommitted effect, on the seats' path beside handle_rpc's.
void check_failed_store_answers_no_seat() {
    const std::string dir = "child-transport-failstop";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());
    write_roster(dir);
    nexus::app::store::MemFs mem;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.async_jobs_manual_executor = true;
    cfg.driver_process_host_override = &host;
    cfg.store_fs_override = &mem;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    std::string cred;
    CHECK(eng.issue_seat_credential("ada", "3", false, cred).ok());
    drivers::SessionConfig sc;
    sc.session_id = "3";
    sc.ai_name = "ada";
    sc.harness = drivers::Harness::Mock;
    sc.binary = "/bin/mock";
    sc.project_dir = dir;
    drivers::DriverSessionManager::SeatMcpBinding ep;
    CHECK(eng.seat_endpoints()->acquire(sc, /*admin=*/false, /*is_child=*/false, ep).is_ok());
    const std::string ping = "{\"jsonrpc\":\"2.0\",\"id\":71,\"method\":\"ping\"}";
    const std::string ping2 = "{\"jsonrpc\":\"2.0\",\"id\":72,\"method\":\"ping\"}";
    CHECK(eng.seat_endpoints()->send_virtual_request("3", false, ping).find("\"id\":71") != std::string::npos);
    CHECK(eng.fail_stop().ok());

    mem.fail_next_write(4);
    const auto lost = eng.store().transact([](nexus::app::store::Transaction& tx) {
        return tx.put("fail_stop_test", "row", nexus::app::store::Bytes{1}, nexus::app::store::SchemaVersion{1, 1, 1});
    });
    CHECK(!lost.is_ok());
    CHECK(!eng.fail_stop().ok());
    CHECK(eng.seat_endpoints()->send_virtual_request("3", false, ping2).empty());
    CHECK(eng.pump_seat_endpoints() == 0);
    const std::string direct = eng.handle_driver_rpc(cred, ping2);
    CHECK(direct.find("\"store_health\":\"store_") != std::string::npos);
    CHECK(direct.find("\"id\":72") == std::string::npos);
}

}  // namespace

int main() {
    const std::string dir = "child-transport-state";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());
    write_roster(dir);

    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.async_jobs_manual_executor = true;
    cfg.driver_process_host_override = &host;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    CHECK(eng.seat_is_admin("quinn"));
    CHECK(!eng.seat_is_admin("ada"));

    const std::string exec_args =
        R"({"action":"exec","only":["API_KEY_DEMO"],"command":["/bin/echo","x"]})";
    const std::string fleet_args = R"({"action":"help","secrets":["API_KEY_DEMO"]})";
    const std::string grant_args = R"({"action":"grant","seat":"ada","names":["API_KEY_DEMO"]})";
    const std::string fleet_plain = R"({"action":"help"})";

    const auto child = eng.open_async_connection(11, true);
    const auto plain = eng.open_async_connection(12, false);

    const std::string child_exec = eng.handle_rpc_async("quinn", rpc("nexus_secrets", exec_args), child, {});
    const std::string child_fleet = eng.handle_rpc_async("quinn", rpc("nexus_fleet", fleet_args), child, {});
    CHECK(reached_runner(child_exec));
    CHECK(child_fleet.find("a sub-agent's play is handed no secrets") != std::string::npos);
    CHECK(marked_child(eng, eng.handle_rpc_async("quinn", rpc("nexus_secrets", grant_args), child, {})));
    CHECK(!marked_child(eng, eng.handle_rpc_async("quinn", rpc("nexus_secrets", grant_args), plain, {})));

    // A fleet call that names no secrets is not the secrets.exec gate.
    const std::string child_plain = eng.handle_rpc_async("quinn", rpc("nexus_fleet", fleet_plain), child, {});
    CHECK(reached_runner(child_plain));

    // A false is_child in the JSON body does not clear the accepted connection.
    const std::string child_json =
        eng.handle_rpc_async("quinn", rpc("nexus_secrets", grant_args, ",\"is_child\":false"), child, {});
    CHECK(marked_child(eng, child_json));

    const std::string spoof_args =
        R"({"action":"exec","only":["API_KEY_DEMO"],"command":["/bin/echo","x"],"is_child":false})";
    const std::string spoof = eng.handle_rpc_async("quinn", rpc("nexus_secrets", spoof_args), child, {});
    CHECK(spoof.find("SEC REFUSED") != std::string::npos);
    CHECK(!reached_runner(spoof));

    const std::string admin_exec = eng.handle_rpc_async("quinn", rpc("nexus_secrets", exec_args), plain, {});
    const std::string admin_fleet = eng.handle_rpc_async("quinn", rpc("nexus_fleet", fleet_args), plain, {});
    CHECK(reached_runner(admin_exec));
    CHECK(admin_fleet.find("not in the store") != std::string::npos);
    CHECK(!reached_runner(admin_fleet));

    // A true is_child in the JSON body does not mark the connection.
    const std::string admin_json =
        eng.handle_rpc_async("quinn", rpc("nexus_secrets", grant_args, ",\"is_child\":true"), plain, {});
    CHECK(admin_json.find("\"result\"") != std::string::npos && !marked_child(eng, admin_json));

    const std::string params_spoof =
        std::string(R"({"jsonrpc":"2.0","id":)") + std::to_string(next_id++) +
        R"(,"method":"tools/call","params":{"name":"nexus_secrets","is_child":true,"arguments":)" +
        exec_args + "}}";
    const std::string params_reply = eng.handle_rpc_async("quinn", params_spoof, plain, {});
    CHECK(params_reply.find("SEC REFUSED") != std::string::npos);
    CHECK(!reached_runner(params_reply));
    CHECK(reached_runner(eng.handle_rpc_async("quinn", rpc("nexus_secrets", exec_args), plain, {})));

    eng.on_async_connection_closed(11);
    CHECK(reached_runner(eng.handle_rpc_async("quinn", rpc("nexus_secrets", exec_args), child, {})));

    const auto reopened = eng.open_async_connection(11, false);
    CHECK(eng.handle_rpc_async("quinn", rpc("nexus_fleet", fleet_args), reopened, {}).find("not in the store") !=
          std::string::npos);

    // The default connection is the non-child engine path.
    CHECK(reached_runner(eng.handle_rpc("quinn", rpc("nexus_secrets", exec_args))));

    std::string child_cred;
    CHECK(eng.issue_seat_credential("quinn", "7", true, child_cred).ok());
    CHECK(marked_child(eng, eng.handle_driver_rpc(child_cred, rpc("nexus_secrets", grant_args))));
    CHECK(marked_child(eng, eng.handle_driver_rpc(child_cred, rpc("nexus_secrets", grant_args, ",\"is_child\":false"))));
    CHECK(reached_runner(eng.handle_driver_rpc(child_cred, rpc("nexus_secrets", exec_args))));
    CHECK(eng.handle_driver_rpc(child_cred, rpc("nexus_fleet", fleet_args)).find("a sub-agent's play is handed no secrets") !=
          std::string::npos);

    // A parent credential for the same seat and session does not erase the child credential.
    std::string admin_cred;
    CHECK(eng.issue_seat_credential("quinn", "7", false, admin_cred).ok());
    CHECK(marked_child(eng, eng.handle_driver_rpc(child_cred, rpc("nexus_secrets", grant_args))));
    CHECK(!marked_child(eng, eng.handle_driver_rpc(admin_cred, rpc("nexus_secrets", grant_args))));
    CHECK(reached_runner(eng.handle_driver_rpc(admin_cred, rpc("nexus_secrets", exec_args))));
    CHECK(eng.handle_driver_rpc(admin_cred, rpc("nexus_fleet", fleet_args)).find("not in the store") !=
          std::string::npos);
    CHECK(eng.handle_driver_rpc(admin_cred, rpc("nexus_fleet", fleet_args, ",\"is_child\":true")).find("not in the store") !=
          std::string::npos);

    // synthetic_transport_only: the mock host makes seat endpoints skip real sockets.
    // send_virtual_request uses the tag opened with that endpoint's child flag.
    drivers::SessionConfig sc;
    sc.session_id = "9";
    sc.ai_name = "quinn";
    sc.harness = drivers::Harness::Mock;
    sc.binary = "/bin/mock";
    sc.project_dir = dir;
    drivers::DriverSessionManager::SeatMcpBinding parent_ep;
    drivers::DriverSessionManager::SeatMcpBinding child_ep;
    CHECK(eng.seat_endpoints()->acquire(sc, /*admin=*/true, /*is_child=*/false, parent_ep).is_ok());
    CHECK(eng.seat_endpoints()->acquire(sc, /*admin=*/true, /*is_child=*/true, child_ep).is_ok());
    const std::string seat_child_exec =
        eng.seat_endpoints()->send_virtual_request("9", true, rpc("nexus_secrets", exec_args));
    const std::string seat_child_fleet =
        eng.seat_endpoints()->send_virtual_request("9", true, rpc("nexus_fleet", fleet_args));
    CHECK(reached_runner(seat_child_exec));
    CHECK(seat_child_fleet.find("a sub-agent's play is handed no secrets") != std::string::npos);
    CHECK(marked_child(eng, eng.seat_endpoints()->send_virtual_request("9", true, rpc("nexus_secrets", grant_args))));
    CHECK(!marked_child(eng, eng.seat_endpoints()->send_virtual_request("9", false, rpc("nexus_secrets", grant_args))));
    const std::string seat_parent_exec =
        eng.seat_endpoints()->send_virtual_request("9", false, rpc("nexus_secrets", exec_args));
    CHECK(reached_runner(seat_parent_exec));
    const std::string seat_parent_fleet =
        eng.seat_endpoints()->send_virtual_request("9", false, rpc("nexus_fleet", fleet_args));
    CHECK(seat_parent_fleet.find("not in the store") != std::string::npos);
    CHECK(!reached_runner(seat_parent_fleet));
    const std::string seat_parent_plain =
        eng.seat_endpoints()->send_virtual_request("9", false, rpc("nexus_fleet", fleet_plain));
    CHECK(reached_runner(seat_parent_plain));

    // Each endpoint's connection is bound to its own tab, so a walled run for an AI with several tabs open takes the
    // calling tab's roots. Released with the endpoint.
    drivers::SessionConfig sc2 = sc;
    sc2.session_id = "10";
    drivers::DriverSessionManager::SeatMcpBinding second_ep;
    CHECK(eng.seat_endpoints()->acquire(sc2, /*admin=*/true, /*is_child=*/false, second_ep).is_ok());
    const std::uint64_t base = engine::SeatEndpointManager::kSeatConnIdBase;
    using Bound = std::pair<std::string, std::string>;
    CHECK(eng.async_connection_session(base + 1) == Bound("quinn", "9"));
    CHECK(eng.async_connection_session(base + 2) == Bound("quinn", "9"));
    CHECK(eng.async_connection_session(base + 3) == Bound("quinn", "10"));
    eng.seat_endpoints()->release("10", false);
    CHECK(!eng.async_connection_session(base + 3).has_value());
    CHECK(eng.async_connection_session(base + 1) == Bound("quinn", "9"));

    engine::AsyncConnectionTag missing{engine::SeatEndpointManager::kSeatConnIdBase, 1};
    CHECK(marked_child(eng, eng.handle_rpc_async("quinn", rpc("nexus_secrets", grant_args), missing, {})));

    check_failed_store_answers_no_seat();
    return check::finish("engine_child_transport");
}
