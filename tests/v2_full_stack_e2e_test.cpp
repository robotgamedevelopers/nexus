// True Whole-Stack 3-Tier Integration Test (tests/v2_full_stack_e2e_test):
// Exercises REAL Kernel (core/ L1-L9) + REAL Engine (app/ A1-A13 + nexus-engine + application.{dylib,so})
// + REAL Game (scripts/ S1-S9 .star modules) together in one end-to-end runtime.

#include "app/engine/engine.h"
#include "core/boot/boot.h"
#include "core/held/held.h"
#include "core/interface/interface.h"
#include "core/link/link.h"
#include "core/platform/platform.h"
#include "core/record/record.h"
#include "core/rescue/rescue.h"
#include "core/supervisor/supervisor.h"
#include "core/window/window.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#define E2E_CHECK(cond)                                                                         \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "E2E CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                                       \
        }                                                                                       \
    } while (0)

namespace {

namespace cp = nexus::core::platform;
namespace cb = nexus::core::boot;
namespace ch = nexus::core::held;
namespace ci = nexus::core::interface;
namespace cs = nexus::core::supervisor;
namespace cw = nexus::core::window;
namespace cr = nexus::core::rescue;
namespace cl = nexus::core::link;
namespace ae = nexus::app::engine;

class Day1BridgeCaps final : public nexus::app::jobs::CapabilityChecker {
public:
    bool granted(const std::string& principal, const std::string& capability) const override {
        return principal == "pat-ai-1" && capability == "nova.cli.bridge";
    }
};


struct SpawnedEnginePeer {
    cp::Process proc;
    cp::Handle core_conn;
    ci::Session core_sess{ci::Role::core};
};

void receive_engine_reply(SpawnedEnginePeer& peer, ci::Message& reply) {
    do {
        E2E_CHECK(peer.core_sess.recv(peer.core_conn, reply).ok());
    } while (reply.kind == ci::MessageKind::channel && reply.channel.name == "app.pair.sync.private");
}

SpawnedEnginePeer spawn_supervised_engine(
    const std::string& engine_exe,
    const std::string& module_path,
    const std::string& state_dir,
    const std::string& repo_root,
    bool expect_handover,
    const std::vector<std::uint8_t>& handover_bytes,
    bool send_lent_descriptor) {
    SpawnedEnginePeer peer;
    cp::Handle child_conn;
    E2E_CHECK(cp::local_pair(peer.core_conn, child_conn).ok());

    cp::SpawnOptions sopts;
    sopts.argv = {
        engine_exe,
        "server",
        "--state-dir", state_dir,
        "--repo-root", repo_root,
        "--connection-fd", "3",
    };
    if (!module_path.empty()) {
        sopts.argv.push_back("--module");
        sopts.argv.push_back(module_path);
    }
    if (expect_handover) {
        sopts.argv.push_back("--expect-handover");
    }
    if (send_lent_descriptor) {
        sopts.argv.push_back("--expected-held");
        sopts.argv.push_back("1");
    }
    sopts.inherit_environment = false;
    sopts.environment = {
        "PATH=/usr/local/bin:/usr/bin:/bin",
        "NEXUS_ENGINE_STATE_DIR=" + state_dir,
        "NEXUS_REPO_ROOT=" + repo_root,
        "NEXUS_NOVA_BIN_DIR=" + state_dir + "/mock-nova-bin",
    };
    sopts.handles = {
        {1, 1},
        {2, 2},
        {3, child_conn.get()},
    };

    E2E_CHECK(cp::Process::spawn(sopts, peer.proc).ok());
    child_conn.reset();

    ci::Hello hello{};
    E2E_CHECK(peer.core_sess.accept_hello(peer.core_conn, hello).ok());
    E2E_CHECK(hello.side == ci::Side::server);
    E2E_CHECK(hello.major == ci::kInterfaceMajor);

    if (expect_handover) {
        ci::Message hmsg;
        hmsg.kind = ci::MessageKind::handover;
        hmsg.handover.side = ci::Side::server;
        hmsg.handover.generation = 1;
        hmsg.handover.payload = handover_bytes;
        E2E_CHECK(peer.core_sess.send(peer.core_conn, hmsg).ok());
    }

    if (send_lent_descriptor) {
        cp::Handle lent_a, lent_b;
        E2E_CHECK(cp::local_pair(lent_a, lent_b).ok());
        const char held_beacon[] = "HELD_DESCRIPTOR_ALIVE\n";
        E2E_CHECK(cp::write_all(lent_b, held_beacon, sizeof(held_beacon) - 1).ok());

        ci::Message lmsg;
        lmsg.kind = ci::MessageKind::process_notice;
        lmsg.process_notice.op = ci::ProcessNoticeOp::lent;
        lmsg.process_notice.process_id = 42;
        lmsg.process_notice.descriptor_slot = 0;
        lmsg.handle = std::move(lent_a);
        E2E_CHECK(peer.core_sess.send(peer.core_conn, lmsg).ok());
    }

    ci::Message rmsg{};
    bool opening = false;
    do {
        receive_engine_reply(peer, rmsg);
        if (rmsg.kind != ci::MessageKind::channel || rmsg.channel.name != ci::kOpeningChannel) break;
        opening = true;
    } while (true);
    E2E_CHECK(opening);
    E2E_CHECK(rmsg.kind == ci::MessageKind::ready);
    E2E_CHECK(rmsg.ready.side == ci::Side::server);
    return peer;
}

std::string l6_rpc(SpawnedEnginePeer& peer, std::uint64_t chan_id, const std::string& json_req) {
    ci::Message msg;
    msg.kind = ci::MessageKind::channel;
    msg.channel.op = ci::ChannelOp::data;
    msg.channel.id = chan_id;
    msg.channel.name = "nexus.mcp";
    msg.channel.payload.assign(json_req.begin(), json_req.end());
    E2E_CHECK(peer.core_sess.send(peer.core_conn, msg).ok());

    ci::Message reply{};
    receive_engine_reply(peer, reply);
    E2E_CHECK(reply.kind == ci::MessageKind::channel);
    E2E_CHECK(reply.channel.id == chan_id && reply.channel.name == "nexus.mcp");
    return std::string(reinterpret_cast<const char*>(reply.channel.payload.data()),
                       reply.channel.payload.size());
}


void seed_engine_grant(const std::string& state_dir, const std::string& actor, const std::string& grant) {
    namespace fs = std::filesystem;
    fs::create_directories(state_dir + "/store");
    auto gfs = nexus::app::store::make_os_fs();
    std::unique_ptr<nexus::app::store::Store> gstore;
    nexus::app::store::OpenOptions gopts;
    gopts.create_if_missing = true;
    E2E_CHECK(nexus::app::store::Store::open(*gfs, state_dir + "/store", gopts, gstore).is_ok());
    const std::string key = actor + ":" + grant;
    E2E_CHECK(gstore->transact([&](nexus::app::store::Transaction& tx) {
        return tx.put("engine_grant", key, nexus::app::store::Bytes{'1'});
    }).is_ok());
}

void write_pat_roster(const std::string& state_dir) {
    namespace fs = std::filesystem;
    fs::create_directories(state_dir + "/nexus-config");
    {
        std::ofstream out(state_dir + "/nexus-config/accounts.json", std::ios::binary);
        out << "{\"version\":3,\"owner\":\"pat\",\"accounts\":[{\"name\":\"pat-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
    }
    {
        std::ofstream out(state_dir + "/nexus-config/ais.json", std::ios::binary);
        out << "{\"version\":2,\"ais\":[{\"name\":\"pat-ai-1\",\"accounts\":[\"pat-work\"],\"default\":\"pat-work\",\"admin\":false},{\"name\":\"pat-ai-2\",\"accounts\":[\"pat-work\"],\"admin\":true}]}";
    }
}

// Phase 6b: Unified v1 -> v2 cutover supervision guard (#1120):
//   1. Non-dry-run cutover REFUSES DryRunServiceController (unit files & launchd/systemd never diverge)
//   2. Non-dry-run cutover defaults to PosixSubprocessServiceController (tested against hermetic mock binary)
void run_cutover_guard(const std::string& base_dir, const std::string& repo_root) {
    namespace fs = std::filesystem;
    namespace mig = nexus::app::migration;
    const std::string cut_dir = base_dir + "/cutover-guard";
    const std::string home_d = cut_dir + "/home";
    const std::string srv_d = home_d + "/.nexus/server";
    const std::string cli_d = home_d + "/.nexus/client";
    const std::string svc_d = cut_dir + "/svc";
    auto mk0700 = [](const std::string& d) {
        fs::create_directories(d);
        fs::permissions(d, fs::perms::owner_all, fs::perm_options::replace);
    };
    auto wr0600 = [](const std::string& f, const std::string& body, bool exec_ok = false) {
        fs::create_directories(fs::path(f).parent_path());
        { std::ofstream o(f, std::ios::binary | std::ios::trunc); o << body; }
        fs::permissions(f, exec_ok ? fs::perms::owner_all : (fs::perms::owner_read | fs::perms::owner_write),
                        fs::perm_options::replace);
    };
    mk0700(home_d + "/.nexus");
    mk0700(srv_d + "/nexus-config");
    mk0700(srv_d + "/store");
    mk0700(srv_d + "/supervise");
    mk0700(srv_d + "/notes");
    mk0700(srv_d + "/sprint");
    mk0700(cli_d);
    mk0700(svc_d);
    wr0600(srv_d + "/nexus-config/accounts.json", R"({"version":3,"accounts":[{"name":"emma-agy","provider":"antigravity","billing":"subscription"}]})");
    wr0600(srv_d + "/config", "machine studio\n");
    wr0600(srv_d + "/drivers", "driver antigravity /usr/local/bin/nexus-rpc-driver\n");
    mig::V1StoreState vst; vst.next_session = 1;
    const auto snap_bytes = mig::encode_v1_snapshot_file(1, mig::encode_v1_snapshot_payload(vst));
    wr0600(srv_d + "/store/snapshot", std::string(reinterpret_cast<const char*>(snap_bytes.data()), snap_bytes.size()));
    mig::V1NotesState vnotes; vnotes.next_id = 1; vnotes.epoch = "a1b2c3d4e5f60718";
    wr0600(srv_d + "/notes/notes", mig::encode_v1_notes(vnotes));
    wr0600(cli_d + "/config", "server studio.local\n");

    ae::UnifiedCutoverConfig ucfg;
    ucfg.repo_root = repo_root;
#if defined(__APPLE__)
    ucfg.handover.v1.host = mig::HostKind::MacOs;
    const std::string orig_srv_u = "<plist version=\"1.0\"><dict><key>Label</key><string>com.robotgamedevelopers.nexus-server</string></dict></plist>\n";
    const std::string orig_cli_u = "<plist version=\"1.0\"><dict><key>Label</key><string>com.robotgamedevelopers.nexus-client</string></dict></plist>\n";
    ucfg.handover.v1.server_service_unit_path = svc_d + "/com.robotgamedevelopers.nexus-server.plist";
    ucfg.handover.v1.macos_client_plist_path = svc_d + "/com.robotgamedevelopers.nexus-client.plist";
    wr0600(ucfg.handover.v1.server_service_unit_path, orig_srv_u);
    wr0600(ucfg.handover.v1.macos_client_plist_path, orig_cli_u);
#else
    ucfg.handover.v1.host = mig::HostKind::Linux;
    const std::string orig_srv_u = "[Unit]\nDescription=Nexus v1\n[Service]\nExecStart=/usr/bin/true\n";
    ucfg.handover.v1.server_service_unit_path = svc_d + "/nexus-server.service";
    wr0600(ucfg.handover.v1.server_service_unit_path, orig_srv_u);
#endif
    ucfg.handover.v1.home_dir = home_d;
    ucfg.handover.v1.v1_server_dir = srv_d;
    ucfg.handover.v1.v1_client_dir = cli_d;
    ucfg.handover.v2_root_dir = cut_dir + "/v2-root";

    // 0. A roster the v2 server would refuse (no AI marked admin) is refused by the dry run, before anything moves:
    const std::string ais_path = srv_d + "/nexus-config/ais.json";
    const std::string ais_good = R"({"version":2,"ais":[{"name":"emma","admin":true,"accounts":["emma-agy"],"default":"emma-agy"}]})";
    wr0600(ais_path, R"({"version":2,"ais":[{"name":"emma","limit":true,"accounts":["emma-agy"],"default":"emma-agy"}]})");
    ucfg.dry_run = true;
    mig::HandoverReport no_admin_rep;
    E2E_CHECK(!ae::run_unified_cutover(ucfg, no_admin_rep).ok());
    E2E_CHECK(no_admin_rep.status.code == mig::StatusCode::Refused && !fs::exists(ucfg.handover.v2_root_dir));
    wr0600(ais_path, ais_good);

    // 1. Dry-run succeeds with zero on-disk changes:
    ucfg.dry_run = true;
    mig::HandoverReport dry_rep;
    E2E_CHECK(ae::run_unified_cutover(ucfg, dry_rep).ok());
    E2E_CHECK(dry_rep.dry_run && !fs::exists(ucfg.handover.v2_root_dir));

    // 2. Live mode MUST refuse DryRunServiceController before touching unit files:
    mig::DryRunServiceController forbidden_dry_ctrl;
    ucfg.dry_run = false;
    ucfg.handover.service_controller = &forbidden_dry_ctrl;
    mig::HandoverReport refused_rep;
    E2E_CHECK(!ae::run_unified_cutover(ucfg, refused_rep).ok());
    E2E_CHECK(!fs::exists(ucfg.handover.v2_root_dir));

    // 3. Live mode with default (nullptr) controller automatically wires PosixSubprocessServiceController:
    const std::string svc_log = cut_dir + "/svc.log";
    const std::string mock_ctl = cut_dir + "/mock-svc-ctl";
    wr0600(mock_ctl, "#!/bin/sh\necho \"$*\" >> \"" + svc_log + "\"\nexit 0\n", true);
    ucfg.handover.service_controller = nullptr;
    ucfg.subprocess_service_cfg.launchctl_executable = mock_ctl;
    ucfg.subprocess_service_cfg.systemctl_executable = mock_ctl;
    ucfg.subprocess_service_cfg.launchd_domain = "gui/501";
    mig::HandoverReport live_rep;
    if (mig::HandoverEngine::cutover_enabled_in_build()) {
        // The live cutover refuses until v2's boot and core are installed under <v2_root>/core.
        const std::string l3 = ucfg.handover.v2_root_dir + "/core";
        const std::string build_id = "0123456789abcdef";
        mk0700(ucfg.handover.v2_root_dir);
        wr0600(l3 + "/boot", "#!/bin/sh\nexit 0\n", true);
        wr0600(l3 + "/cores/" + build_id + "/core", "#!/bin/sh\nexit 0\n", true);
        wr0600(l3 + "/current", build_id + "\n");
        ucfg.handover.v2_boot_executable = l3 + "/boot";
        const auto live = ae::run_unified_cutover(ucfg, live_rep);
        if (!live.ok()) std::fprintf(stderr, "live cutover: %s\n", live.what.c_str());
        E2E_CHECK(live.ok());
        E2E_CHECK(live_rep.phase == mig::HandoverPhase::V2Committed);
        E2E_CHECK(live_rep.service_owner == mig::ServiceOwner::V2);
        E2E_CHECK(live_rep.v1_byte_identical);
        E2E_CHECK(fs::exists(svc_log));
        E2E_CHECK(ae::run_unified_rollback(ucfg, "rehearsal-complete").ok());
    } else {
        // Not configured with NEXUS_ENABLE_CUTOVER: the live cutover refuses before any unit or file is touched.
        E2E_CHECK(!ae::run_unified_cutover(ucfg, live_rep).ok());
        E2E_CHECK(live_rep.status.code == mig::StatusCode::Refused);
        E2E_CHECK(live_rep.status.message.find("NEXUS_ENABLE_CUTOVER") != std::string::npos);
        E2E_CHECK(!fs::exists(ucfg.handover.v2_root_dir));
        E2E_CHECK(!fs::exists(svc_log));
    }
}

void run_whole_stack_3tier_e2e(
    const std::string& engine_exe,
    const std::string& app_module_path,
    const std::string& repo_root) {
    namespace fs = std::filesystem;
    const std::string base_dir =
        (fs::temp_directory_path() / ("nexus-v2-3tier-e2e-" + std::to_string(::getpid()))).string();
    fs::remove_all(base_dir);
    fs::create_directories(base_dir + "/core-root");
    fs::create_directories(base_dir + "/engine-state/mock-nova-bin");
    // Stage executable mock nova-sprint & nova-cairn CLIs to verify Day-1 host CLI bridge!
    {
        const std::string sprint_sh = "#!/bin/sh\necho \"nova-sprint-day1-bridge:$*\"\n";
        const std::string cairn_sh = "#!/bin/sh\necho \"nova-cairn-day1-bridge:$*\"\n";
        E2E_CHECK(cp::durable_replace(
            base_dir + "/engine-state/mock-nova-bin/nova-sprint",
            sprint_sh.data(), sprint_sh.size(), true).ok());
        E2E_CHECK(cp::durable_replace(
            base_dir + "/engine-state/mock-nova-bin/nova-cairn",
            cairn_sh.data(), cairn_sh.size(), true).ok());
    }

    // -------------------------------------------------------------------------
    // Phase 1: Kernel Boot (L1/L2/L3) + L5 Held Child & Descriptor Lending + L7/L6
    // -------------------------------------------------------------------------
    const std::int64_t boot_now = cb::system_clock().now_ms();
    E2E_CHECK(boot_now > 0);

    cs::FileRecordStore core_store(base_dir + "/core-root", nexus::core::record::SurvivalOptions{65536, 65536}, true);
    E2E_CHECK(core_store.init_survival().ok());
    cs::SupervisorRecord sup_rec;
    sup_rec.last_good = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    sup_rec.good_ring = {sup_rec.last_good};
    E2E_CHECK(core_store.save(sup_rec).ok());

    ch::Manager held_mgr;
    E2E_CHECK(held_mgr.open().ok());

    // Spawn a real L5 held background process ("/bin/sleep 30") in its own process group
    cp::Process held_bg_proc;
    {
        cp::SpawnOptions bg_opts;
        bg_opts.argv = {"/bin/sleep", "30"};
        E2E_CHECK(cp::Process::spawn(bg_opts, held_bg_proc).ok());
    }

    // Spawn supervised `nexus-engine` (loading `application.dylib` / `application.so`) over L6 IPC,
    // lending a real descriptor across L6 SCM_RIGHTS!
    write_pat_roster(base_dir + "/engine-state");
    // api_write names the transport owner. The grant is that principal, not a payload seat.
    seed_engine_grant(base_dir + "/engine-state", "pat", "registry.machine.add");
    seed_engine_grant(base_dir + "/engine-state", "pat", "sprint.coordinate");
    SpawnedEnginePeer eng1 = spawn_supervised_engine(
        engine_exe, app_module_path, base_dir + "/engine-state", repo_root, false, {}, true);

    // Verify L6 Heartbeat roundtrip
    {
        ci::Message hb;
        hb.kind = ci::MessageKind::heartbeat;
        hb.heartbeat.side = ci::Side::server;
        hb.heartbeat.round = 7;
        E2E_CHECK(eng1.core_sess.send(eng1.core_conn, hb).ok());
        ci::Message hbr{};
        receive_engine_reply(eng1, hbr);
        E2E_CHECK(hbr.kind == ci::MessageKind::heartbeat && hbr.heartbeat.round == 7);
    }
    std::printf("[PASS] Phase 1: Kernel L1/L2/L3 boot + L5 held descriptor lent + L7/L6 nexus-engine ready\n");

    // -------------------------------------------------------------------------
    // Phase 2: A7 MCP Broker -> A13 Starlark -> S2/S4/S5/S7 -> A2 Store + A9 Bus
    // -------------------------------------------------------------------------
    const std::string mcp_tools = l6_rpc(
        eng1, 1, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\",\"params\":{}}");
    E2E_CHECK(mcp_tools.find("\"tools\"") != std::string::npos);

    const std::string s2_pol = l6_rpc(
        eng1, 2,
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{"
        "\"name\":\"nexus_game_call\",\"arguments\":{"
        "\"module\":\"scripts/policy/credentials.star\",\"fn\":\"classify_domain\","
        "\"args\":[\"github.com/robotgamedevelopers/nexus\"]}}}");
    E2E_CHECK(s2_pol.find("\"result\"") != std::string::npos);

    const std::string s4_tools = l6_rpc(
        eng1, 3,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/tools/bus_routing.star\","
        "\"fn\":\"finish_turn_visibility\",\"args\":[{\"text\":\"done\"},\"fold\"]}");
    E2E_CHECK(s4_tools.find("\"ok\":true") != std::string::npos);

    const std::string s5_fleet_1 = l6_rpc(
        eng1, 4,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
        "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"vision\","
        "\"actor\":\"pat\",\"reason\":\"cutover\",\"fields\":{\"user\":\"glenn\",\"os\":\"linux\",\"arch\":\"x86_64\",\"cores\":64,\"roles\":[\"bench\"]}}]}");
    E2E_CHECK(s5_fleet_1.find("\"ok\":true") != std::string::npos);

    const std::string s5_fleet_2 = l6_rpc(
        eng1, 5,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
        "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"mini-m5\","
        "\"actor\":\"pat\",\"reason\":\"cutover\",\"fields\":{\"user\":\"glenn\",\"os\":\"macos\",\"arch\":\"arm64\",\"cores\":18,\"roles\":[\"bench\"]}}]}");
    E2E_CHECK(s5_fleet_2.find("\"ok\":true") != std::string::npos);

    const auto sprint_rpc_ok = [](const std::string& resp) {
        return resp.find("\"ok\":true") != std::string::npos &&
               resp.find("\"ok\":false") == std::string::npos;
    };
    const std::string s7_ident = l6_rpc(
        eng1, 6,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\",\"fn\":\"dispatch\","
        "\"args\":[\"identity\",{\"name\":\"Emma Antigravity\",\"email\":\"emma@mas-bandwidth.com\",\"reason\":\"cutover\"}]}");
    E2E_CHECK(sprint_rpc_ok(s7_ident));
    const std::string s7_hook = l6_rpc(
        eng1, 7,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\",\"fn\":\"dispatch\","
        "\"args\":[\"hook\",{\"role\":\"worker\",\"session\":\"live-pat\"}]}");
    // This connection is the owner, who is not an AI of the bus: bus_who calls no such name live (d245773a4), so the
    // owner takes no worker seat. An AI with an open session hooks in phase 6.
    E2E_CHECK(!sprint_rpc_ok(s7_hook));
    E2E_CHECK(s7_hook.find("not_on_bus") != std::string::npos);
    const std::string s7_stream = l6_rpc(
        eng1, 8,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\",\"fn\":\"dispatch\","
        "\"args\":[\"stream add\",{\"stream\":\"v2-unified\",\"repo\":\"robotgamedevelopers/nexus\",\"base\":\"v2\","
        "\"base_sha\":\"4c76c609ddb335520242f03306f0fbd9bcf654c7\"}]}");
    E2E_CHECK(sprint_rpc_ok(s7_stream));
    const std::string s7_add = l6_rpc(
        eng1, 9,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\",\"fn\":\"dispatch\","
        "\"args\":[\"add\",{\"stream\":\"v2-unified\",\"card\":\"card-31-layers\",\"paths\":[\"app/\",\"core/\",\"scripts/\"],"
        "\"done_when\":[\"ctest --output-on-failure\"]}]}");
    E2E_CHECK(sprint_rpc_ok(s7_add));

    const std::string s8_tick = l6_rpc(
        eng1, 10,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/run.star\",\"fn\":\"run_tick\",\"args\":[1000]}");
    E2E_CHECK(s8_tick.find("card-31-layers") != std::string::npos || s8_tick.find("\"dealt_work\"") != std::string::npos);

    E2E_CHECK(l6_rpc(
        eng1, 11,
        "{\"op\":\"store.put\",\"kind\":\"user.cutover\",\"key\":\"milestone\",\"value\":\"macos-client-linux-server-v2\"}")
                  .find("\"ok\":true") != std::string::npos);
    const std::string bus_rcpt = l6_rpc(
        eng1, 12,
        "{\"op\":\"bus.send\",\"to\":\"pat-ai-2\",\"subject\":\"v2-cutover\",\"body\":\"all 31 layers live\"}");
    E2E_CHECK(bus_rcpt.find("\"ok\":true") != std::string::npos);

    // Day-1 host CLI bridge: a spawned engine has no checker and fails closed.
    const std::string day1_sprint = l6_rpc(
        eng1, 13,
        "{\"op\":\"nova.cli.bridge\",\"tool\":\"nova-sprint\",\"args\":[\"status\",\"--json\"]}");
    E2E_CHECK(day1_sprint.find("\"ok\":false") != std::string::npos);
    E2E_CHECK(day1_sprint.find("capability") != std::string::npos);
    const std::string day1_cairn = l6_rpc(
        eng1, 14,
        "{\"op\":\"nova.cli.bridge\",\"tool\":\"nova-cairn\",\"args\":[\"index\"]}");
    E2E_CHECK(day1_cairn.find("\"ok\":false") != std::string::npos);
    E2E_CHECK(day1_cairn.find("capability") != std::string::npos);
    std::printf("[PASS] Phase 2: A7 MCP -> A13 Starlark -> S2/S4/S5/S7/S8 -> A2 Store + A9 Bus committed\n");

    // -------------------------------------------------------------------------
    // Phase 3: Declarative ui.star / S3 / S9 -> A13/ui_kit -> A11 -> L8 Window
    //          Frame-Boundary Handover (IOSurface on macOS, SHM on Linux)
    // -------------------------------------------------------------------------
    cr::DisplayRuntime display;
    cw::WindowOptions wopts;
    wopts.headless = true;
    wopts.overlay = true;
    wopts.initial.width_px = 960;
    wopts.initial.height_px = 600;
    wopts.initial.scale = 1.0f;
    E2E_CHECK(display.open(wopts, 3).ok());
    E2E_CHECK(display.presenter().activate_initial(1).ok());

    ae::EngineConfig win_cfg;
    win_cfg.repo_root = repo_root;
    win_cfg.viewport_w = 960;
    win_cfg.viewport_h = 600;
    ae::UnifiedWindowEngine win_owner1(win_cfg);
    E2E_CHECK(win_owner1.open(nullptr).ok());

    // Render S1 `ui.star` and S9 `dashboard.star` on Owner 1
    std::vector<std::uint8_t> frame1_rgba;
    E2E_CHECK(win_owner1.render_surface_rgba(
        "scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1, 960, 600, frame1_rgba).ok());

    cw::SurfaceDesc sdesc;
    sdesc.frame_number = 1;
    sdesc.width_px = 960;
    sdesc.height_px = 600;
    sdesc.scale = 1.0f;
#if defined(__APPLE__)
    sdesc.kind = ci::SurfaceKind::iosurface;
#else
    sdesc.kind = ci::SurfaceKind::shm;
#endif
    sdesc.stride = 960u * 4u;
    sdesc.format = cw::PixelFormat::rgba8;
    E2E_CHECK(display.presenter().submit_surface(1, sdesc, frame1_rgba.data()).ok());
    ci::FrameTick ftick{};
    E2E_CHECK(display.presenter().tick_frame(ftick).ok());
    E2E_CHECK(display.presenter().snapshot().presented_owner == 1);

    std::vector<std::uint8_t> win_handover;
    E2E_CHECK(win_owner1.save_handover(win_handover).ok());
    E2E_CHECK(!win_handover.empty());
    E2E_CHECK(display.presenter().request_swap(2).ok());
    E2E_CHECK(display.presenter().snapshot().presented_owner == 1);
    E2E_CHECK(!display.presenter().snapshot().blank_on_swap);

    ae::UnifiedWindowEngine win_owner2(win_cfg);
    E2E_CHECK(win_owner2.open(nullptr).ok());
    E2E_CHECK(win_owner2.restore_handover(win_handover).ok());
    std::vector<std::uint8_t> frame2_rgba;
    E2E_CHECK(win_owner2.render_surface_rgba(
        "scripts/views/fleet_app.star", "build_fleet_surface", "", 2, 960, 600, frame2_rgba).ok());
    sdesc.frame_number = 2;
    E2E_CHECK(display.presenter().submit_surface(2, sdesc, frame2_rgba.data()).ok());
    E2E_CHECK(display.presenter().tick_frame(ftick).ok());
    E2E_CHECK(display.presenter().snapshot().presented_owner == 2);
    E2E_CHECK(!display.presenter().snapshot().blank_on_swap);

    std::uint32_t rbw = 0, rbh = 0;
    std::vector<std::uint8_t> rb_pixels;
    E2E_CHECK(display.presenter().readback_presented(rbw, rbh, rb_pixels).ok());
    E2E_CHECK(rbw == 960 && rbh == 600);
    std::printf("[PASS] Phase 3: S3/S9 -> A13/ui_kit -> A11 -> L8 (%s) frame-boundary handover verified\n",
                cw::backend_name(display.presenter().backend()));

    // -------------------------------------------------------------------------
    // Phase 4: Injected `nexus-engine` Crash -> L9 Rescue View Fallback ->
    //          Hot-Restart `nexus-engine` with Zero Lost A2 Store / A9 Bus State
    // -------------------------------------------------------------------------
    // Verify the removed `nexus.debug.crash` channel does NOT kill the production engine,
    // then simulate a real hard crash via OS kill_group() (SIGKILL).
    {
        ci::Message crash_msg;
        crash_msg.kind = ci::MessageKind::channel;
        crash_msg.channel.op = ci::ChannelOp::data;
        crash_msg.channel.id = 99;
        crash_msg.channel.name = "nexus.debug.crash";
        E2E_CHECK(eng1.core_sess.send(eng1.core_conn, crash_msg).ok());

        ci::Message ping;
        ping.kind = ci::MessageKind::channel;
        ping.channel.op = ci::ChannelOp::data;
        ping.channel.id = 100;
        ping.channel.name = "echo";
        const std::string body = "alive-after-debug-crash";
        ping.channel.payload.assign(body.begin(), body.end());
        E2E_CHECK(eng1.core_sess.send(eng1.core_conn, ping).ok());
        ci::Message pong{};
        receive_engine_reply(eng1, pong);
        E2E_CHECK(pong.kind == ci::MessageKind::channel && pong.channel.name == "echo");
    }
    E2E_CHECK(eng1.proc.kill_group().ok());
    cp::ExitStatus crash_exit{};
    E2E_CHECK(eng1.proc.wait(crash_exit).ok());
    eng1.core_conn.reset();
    E2E_CHECK(crash_exit.code == 137 || crash_exit.signaled);

    bool bg_ended = false;
    cp::ExitStatus bg_status{};
    E2E_CHECK(held_bg_proc.poll(bg_ended, bg_status).ok());
    E2E_CHECK(!bg_ended);

    const char vt_diag[] = "\x1b[1;31m[L9 RESCUE] nexus-engine exited 137; restarting from durable A2 Store...\x1b[0m\r\n";
    display.feed_pty(reinterpret_cast<const std::uint8_t*>(vt_diag), sizeof(vt_diag) - 1);
    E2E_CHECK(display.presenter().notify_owner_fault(2, false).ok());
    E2E_CHECK(display.presenter().snapshot().presented_owner == 2);
    E2E_CHECK(display.presenter().enter_rescue().ok());
    E2E_CHECK(display.presenter().snapshot().rescue_active);

    std::vector<std::uint8_t> rescue_rgba(640u * 360u * 4u, 0);
    cr::RenderTarget rtarget;
    rtarget.pixels = rescue_rgba.data();
    rtarget.width_px = 640;
    rtarget.height_px = 360;
    rtarget.stride_bytes = 640u * 4u;
    rtarget.scale = 1;
    rtarget.format = cr::RenderTarget::PixelFormat::rgba8;
    E2E_CHECK(display.rescue().render(rtarget).ok());
    E2E_CHECK(display.presenter().submit_rescue_rgba(640, 360, 640u * 4u, rescue_rgba.data()).ok());
    E2E_CHECK(display.presenter().tick_frame(ftick).ok());

    SpawnedEnginePeer eng2 = spawn_supervised_engine(
        engine_exe, app_module_path, base_dir + "/engine-state", repo_root, true, {}, true);

    const std::string after_store = l6_rpc(
        eng2, 20, "{\"op\":\"store.get\",\"kind\":\"user.cutover\",\"key\":\"milestone\"}");
    E2E_CHECK(after_store.find("\"found\":true") != std::string::npos);
    E2E_CHECK(after_store.find("macos-client-linux-server-v2") != std::string::npos);

    const std::string after_bus = l6_rpc(eng2, 21, "{\"op\":\"bus.status\",\"message_id\":\"\"}");
    E2E_CHECK(after_bus.find("pat-ai-1") != std::string::npos);
    E2E_CHECK(after_bus.find("pat-ai-2") != std::string::npos);

    const std::string after_fleet = l6_rpc(
        eng2, 22,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
        "\"fn\":\"api_list\",\"args\":[\"machine\"]}");
    E2E_CHECK(after_fleet.find("vision") != std::string::npos);
    E2E_CHECK(after_fleet.find("mini-m5") != std::string::npos);

    const std::string after_sprint = l6_rpc(
        eng2, 23,
        "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\","
        "\"fn\":\"verb_show\",\"args\":[\"card-31-layers\",true]}");
    E2E_CHECK(after_sprint.find("v2-unified") != std::string::npos);
    E2E_CHECK(after_sprint.find("card-31-layers") != std::string::npos);

    sdesc.frame_number = 3;
    E2E_CHECK(display.presenter().submit_surface(1, sdesc, frame1_rgba.data()).ok());
    E2E_CHECK(display.presenter().exit_rescue(1).ok());
    E2E_CHECK(!display.presenter().snapshot().rescue_active);
    E2E_CHECK(display.presenter().snapshot().presented_owner == 1);

    {
        ci::Message drain_msg;
        drain_msg.kind = ci::MessageKind::channel;
        drain_msg.channel.op = ci::ChannelOp::data;
        drain_msg.channel.id = 24;
        drain_msg.channel.name = "nexus.runtime.drain";
        E2E_CHECK(eng2.core_sess.send(eng2.core_conn, drain_msg).ok());
        ci::Message ho_reply{};
        receive_engine_reply(eng2, ho_reply);
        E2E_CHECK(ho_reply.kind == ci::MessageKind::handover);
    }
    eng2.core_conn.reset();
    cp::ExitStatus eng2_exit{};
    E2E_CHECK(eng2.proc.wait(eng2_exit).ok());
    (void)held_bg_proc.kill_group();
    (void)held_bg_proc.wait(bg_status);
    (void)held_mgr.shutdown();
    display.close();
    std::printf("[PASS] Phase 4: Crash -> L9 Rescue View -> Hot-Restart with ZERO lost A2/A9/S5/S7 state\n");

    // -------------------------------------------------------------------------
    // Phase 5: Real Core Layer 4 SSP (AES-256-OCB3 UDP) Client <-> Server E2E
    // -------------------------------------------------------------------------
    const std::string ssp_state = base_dir + "/ssp-server-state";
    write_pat_roster(ssp_state);
    // The SSP server transport is the human owner. The client payload actor is that owner.
    seed_engine_grant(ssp_state, "pat", "registry.machine.add");
    seed_engine_grant(ssp_state, "pat", "sprint.coordinate");
    const std::string ready_file = base_dir + "/ssp.ready";
    cp::Process ssp_srv;
    {
        cp::SpawnOptions sopts;
        sopts.argv = {
            engine_exe,
            "ssp-server",
            "--state-dir", ssp_state,
            "--repo-root", repo_root,
            "--bind", "127.0.0.1",
            "--port", "0",
            "--ready-file", ready_file,
            "--max-ms", "15000",
        };
        sopts.handles = {{1, 1}, {2, 2}};
        E2E_CHECK(cp::Process::spawn(sopts, ssp_srv).ok());
    }

    cl::ConnectInfo cinfo;
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (fs::exists(ready_file)) {
            std::ifstream ifs(ready_file);
            std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            if (!content.empty() && cl::parse_connect(content, cinfo).ok() && cinfo.port != 0) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    E2E_CHECK(cinfo.port != 0);

    ae::EngineConfig client_cfg;
    client_cfg.repo_root = repo_root;
    client_cfg.state_dir = base_dir + "/ssp-client-state";
    client_cfg.viewport_w = 800;
    client_cfg.viewport_h = 500;
    ae::SspClientReport ssp_rep;
    E2E_CHECK(ae::run_ssp_client_e2e(client_cfg, "127.0.0.1", cinfo.port, cinfo.key, true, ssp_rep).ok());
    E2E_CHECK(ssp_rep.connected);
    E2E_CHECK(ssp_rep.policy_ok);
    E2E_CHECK(ssp_rep.sprint_landed);
    E2E_CHECK(ssp_rep.sync_replicated);
    E2E_CHECK(ssp_rep.iosurface_or_shm_presented);

    cp::ExitStatus ssp_exit{};
    E2E_CHECK(ssp_srv.wait(ssp_exit).ok());
    E2E_CHECK(ssp_exit.code == 0);
    std::printf("[PASS] Phase 5: Core L4 SSP encrypted UDP + A10 ServerSync/WindowSync + L8 %s (%ux%u, non_bg=%zu)\n",
                ssp_rep.window_backend.c_str(), ssp_rep.rendered_w, ssp_rep.rendered_h, ssp_rep.non_bg_pixels);

    // -------------------------------------------------------------------------
    // Phase 6: Day-1 Cutover Host CLI Bridge (nova-tools & nova-sprint passthrough,
    //          zero forced Postgres/Redis migration -> instant lossless 1.0.x rollback)
    // -------------------------------------------------------------------------
    const std::string nova_bin = base_dir + "/nova-bin";
    fs::create_directories(nova_bin);
    fs::permissions(nova_bin,
                    fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec |
                        fs::perms::group_read | fs::perms::group_exec |
                        fs::perms::others_read | fs::perms::others_exec);
    for (const char* tool : {"nova-sprint", "nova-cairn"}) {
        const std::string script_path = nova_bin + "/" + tool;
        {
            std::ofstream ofs(script_path);
            ofs << "#!/bin/sh\n"
                << "printf '{\"bridged_tool\":\"" << tool << "\",\"arg1\":\"%s\",\"day1_lossless\":true}\\n' \"$1\"\n";
        }
        fs::permissions(
            script_path,
            fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec |
                fs::perms::group_read | fs::perms::group_exec |
                fs::perms::others_read | fs::perms::others_exec);
    }
    {
        auto call_e2e_bridge_async = [](ae::UnifiedServerEngine& eng,
                                        ae::AsyncConnectionTag conn,
                                        const std::string& caller,
                                        std::string_view req_json) -> std::string {
            std::optional<std::string> got;
            const std::string imm = eng.handle_rpc_async(
                caller, req_json, conn, [&](std::string r) { got = std::move(r); });
            if (!imm.empty()) return imm;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!got.has_value() && std::chrono::steady_clock::now() < deadline) {
                eng.wait_for_async_wakeup(10);
                (void)eng.check_async_deadlines();
                (void)eng.drain_async_completions();
            }
            return got.value_or(std::string{});
        };

        write_pat_roster(base_dir + "/bridge-state");
        seed_engine_grant(base_dir + "/bridge-state", "pat", "sprint.coordinate");
        ae::EngineConfig bridge_cfg;
        bridge_cfg.state_dir = base_dir + "/bridge-state";
        bridge_cfg.repo_root = repo_root;
        bridge_cfg.day1_bridge_nova_clis = true;
        bridge_cfg.nova_bin_dir = nova_bin;
        ae::UnifiedServerEngine bridge_eng(bridge_cfg);
        E2E_CHECK(bridge_eng.open(false).ok());
        const auto bconn1 = bridge_eng.open_async_connection(1);
        const std::string unset = call_e2e_bridge_async(
            bridge_eng, bconn1, "pat-ai-1", R"({"op":"nova.cli.bridge","tool":"nova-sprint","args":["status"]})");
        E2E_CHECK(unset.find(R"("ok":false)") != std::string::npos);
        E2E_CHECK(unset.find("capability") != std::string::npos);
        bridge_eng.close();

        Day1BridgeCaps caps;
        bridge_cfg.bridge_caps = &caps;
        ae::UnifiedServerEngine granted_eng(bridge_cfg);
        E2E_CHECK(granted_eng.open(false).ok());
        const auto bconn2 = granted_eng.open_async_connection(2);

        // S7 hook by an AI of the bus: its own live session is taken, any other is refused.
        const auto sprint_dispatch = [&](const std::string& caller, const std::string& args) {
            return granted_eng.handle_rpc(
                caller,
                "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\",\"fn\":\"dispatch\",\"args\":" +
                    args + "}");
        };
        const auto answered_ok = [](const std::string& resp) {
            return resp.find("\"ok\":true") != std::string::npos && resp.find("\"ok\":false") == std::string::npos;
        };
        E2E_CHECK(answered_ok(sprint_dispatch(
            "pat", R"(["identity",{"name":"Pat Operator","email":"pat@example.com","reason":"cutover"}])")));
        const std::string forged_hook =
            sprint_dispatch("pat-ai-1", R"(["hook",{"role":"worker","session":"live-pat-ai-2"}])");
        E2E_CHECK(!answered_ok(forged_hook));
        E2E_CHECK(forged_hook.find("bound by the server bus") != std::string::npos);
        E2E_CHECK(answered_ok(
            sprint_dispatch("pat-ai-1", R"(["hook",{"role":"worker","session":"live-pat-ai-1"}])")));

        const std::string sync_refused = granted_eng.handle_rpc(
            "pat-ai-1", R"({"op":"nova.cli.bridge","tool":"nova-sprint","args":["status"]})");
        E2E_CHECK(sync_refused.find(R"("ok":false)") != std::string::npos);
        E2E_CHECK(sync_refused.find("requires async transport") != std::string::npos);

        const std::string sprint_out = call_e2e_bridge_async(
            granted_eng, bconn2, "pat-ai-1", R"({"op":"nova.cli.bridge","tool":"nova-sprint","args":["status"]})");
        E2E_CHECK(sprint_out.find(R"("ok":true)") != std::string::npos);
        E2E_CHECK(sprint_out.find("nova-sprint") != std::string::npos);
        E2E_CHECK(sprint_out.find("status") != std::string::npos);

        const std::string cairn_out = call_e2e_bridge_async(
            granted_eng, bconn2, "pat-ai-1", R"({"op":"nova.cli.bridge","tool":"nova-cairn","args":["index"]})");
        E2E_CHECK(cairn_out.find(R"("ok":true)") != std::string::npos);
        E2E_CHECK(cairn_out.find("nova-cairn") != std::string::npos);

        const std::string denied_out = call_e2e_bridge_async(
            granted_eng, bconn2, "pat-ai-1", R"({"op":"nova.cli.bridge","tool":"sh","args":["-c","id"]})");
        E2E_CHECK(denied_out.find(R"("ok":false)") != std::string::npos);
        granted_eng.close();
    }
    run_cutover_guard(base_dir, repo_root);
    std::printf("[PASS] Phase 6: Day-1 nova-tools & nova-sprint host CLI bridge + PosixSubprocessServiceController cutover guard verified\n");

    fs::remove_all(base_dir);
}


}  // namespace

int main() {
#if defined(NEXUS_E2E_LIVE_CUTOVER)
    namespace fs = std::filesystem;
    // v2_live_cutover_test: this file linked with the live cutover built in, running that phase alone.
    E2E_CHECK(nexus::app::migration::HandoverEngine::cutover_enabled_in_build());
    const std::string cutover_dir = (fs::current_path() / "live-cutover").string();
    fs::remove_all(cutover_dir);
    fs::create_directories(cutover_dir);
    run_cutover_guard(cutover_dir, NEXUS_E2E_REPO_ROOT);
    fs::remove_all(cutover_dir);
    std::printf("LIVE CUTOVER AND ROLLBACK THROUGH THE ENGINE PASSED\n");
    return 0;
#endif
    run_whole_stack_3tier_e2e(NEXUS_E2E_ENGINE_BIN, NEXUS_E2E_APP_MODULE, NEXUS_E2E_REPO_ROOT);
    std::printf("ALL 31 LAYERS (KERNEL L1-L9 + ENGINE A1-A13 + GAME S1-S9) WHOLE-STACK E2E PASSED\n");
    return 0;
}
