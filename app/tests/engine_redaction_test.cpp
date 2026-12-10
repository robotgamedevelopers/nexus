// Regression test for UnifiedServerEngine shared vault::Redactor:
//  (a) loads EVERY seat's secrets and minted key seeds on open() (not only "server")
//  (b) live VaultStore observer feeds secrets accepted/minted/rekeyed AFTER open()
//  (c) corrupt seat key fails open() loudly rather than running with an empty redactor
//  (d) short (< 6 byte) secrets keep the 6-byte floor without crashing
#include "app/engine/engine.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace jobs = nexus::app::jobs;
namespace vault = nexus::app::vault;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

vault::SecretBytes to_secret(std::string_view s) {
    vault::SecretBytes b(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) b.data()[i] = static_cast<std::uint8_t>(s[i]);
    return b;
}

std::string read_file(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

class AllowUnwalledCaps final : public jobs::CapabilityChecker {
public:
    bool granted(const std::string&, const std::string& cap) const override {
        return cap == "jobs.unwalled";
    }
};

class StepClock final : public jobs::Clock {
public:
    std::int64_t now_seconds() override { return 1796000000LL; }
};

std::string run_echo_job(const vault::Redactor* redactor, const fs::path& work_dir,
                         const std::string& log_name, const std::string& payload) {
    nexus::core::held::Manager held;
    CHECK(held.open().ok());
    std::uint64_t ep = 0;
    CHECK(held.begin_app(ep).ok());
    StepClock clk;
    jobs::MemoryAuditSink sink;
    jobs::AuditLog audit(clk, &sink);
    AllowUnwalledCaps caps;
    jobs::JobManager mgr(held, clk, audit, nullptr, &caps, nullptr, nullptr, redactor);
    jobs::JobSpec spec;
    spec.principal = "glenn";
    spec.name = log_name;
    spec.session_id = "s-redact";
    spec.argv = {"/bin/sh", "-c", "printf '%s\\n' \"$1\"", "sh", payload};
    spec.directory = work_dir.string();
    spec.wall.admin_unwalled = true;
    spec.log_file_path = (work_dir / log_name).string();
    jobs::JobRecord rec;
    auto st = mgr.submit(spec, rec);
    CHECK(st.ok());
    if (!st.ok()) {
        std::fprintf(stderr, "submit failed: %s\n", st.what.c_str());
        (void)held.shutdown();
        return {};
    }
    for (int i = 0; i < 400; ++i) {
        (void)mgr.poll(rec.id, rec);
        if (rec.state != jobs::JobState::running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(rec.state == jobs::JobState::exited);
    std::string out = mgr.tail_log(rec.id);
    (void)held.shutdown();
    return out;
}

void test_all_seats_and_live_observer() {
    const fs::path base = fs::temp_directory_path() / "nexus_engine_redaction_test_1";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "work", ec);

    const std::string non_server_secret = "mk_non_server_seat_secret_776655";
    const std::string live_secret = "mk_live_post_open_secret_443322";
    const std::string short_secret = "tiny";

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner::glenn, emma_id, true, true).ok());
        CHECK(pre.accept_secret("emma", "EMMA_TOKEN", to_secret(non_server_secret), emma_id).ok());
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    engine::UnifiedServerEngine eng(cfg);
    auto open_st = eng.open();
    CHECK(open_st.ok());
    if (!open_st.ok()) {
        std::fprintf(stderr, "open failed: %s\n", open_st.what.c_str());
        return;
    }

    // (a) Non-server seat secret loaded at open() must be redacted from job LogRing and disk log.
    const std::string tail_a = run_echo_job(eng.shared_redactor(), base / "work", "non_server.log",
                                            "before " + non_server_secret + " after");
    const std::string disk_a = read_file(base / "work/non_server.log");
    CHECK(tail_a.find(non_server_secret) == std::string::npos);
    CHECK(disk_a.find(non_server_secret) == std::string::npos);
    CHECK(tail_a.find("before ") != std::string::npos);
    CHECK(disk_a.find("after") != std::string::npos);

    // (b) Secret accepted AFTER open() must immediately be fed via VaultStore observer.
    CHECK(eng.vault().accept_secret("emma", "LIVE_TOKEN", to_secret(live_secret), emma_id).ok());
    const std::string tail_b = run_echo_job(eng.shared_redactor(), base / "work", "live_secret.log",
                                            "live " + live_secret + " done");
    const std::string disk_b = read_file(base / "work/live_secret.log");
    CHECK(tail_b.find(live_secret) == std::string::npos);
    CHECK(disk_b.find(live_secret) == std::string::npos);
    CHECK(tail_b.find("done") != std::string::npos);

    // (c) Minted keys and rekeyed identity seeds after open() must feed shared_redactor_.
    CHECK(eng.vault().mint_identity_keys("emma", emma_id).ok());
    vault::PqIdentity new_emma_id;
    CHECK(vault::generate_pq_identity(new_emma_id).ok());
    CHECK(eng.vault().rekey_seat("emma", emma_id, new_emma_id.pub.bech32, true, &new_emma_id).ok());
    std::string seed_bytes(reinterpret_cast<const char*>(new_emma_id.seed.data()), new_emma_id.seed.size());
    const std::string scrubbed_seed = eng.shared_redactor()->scrub("prefix-" + seed_bytes + "-suffix");
    CHECK(scrubbed_seed.find(seed_bytes) == std::string::npos);

    // (d) Short (< 6 byte) secret keeps 6-byte floor without crashing.
    CHECK(eng.vault().accept_secret("emma", "SHORT_PIN", to_secret(short_secret), new_emma_id).ok());
    CHECK(eng.shared_redactor()->scrub("pin=" + short_secret).find(short_secret) != std::string::npos);

    eng.close();
    fs::remove_all(base, ec);
}

void test_corrupt_seat_key_refuses_open() {
    const fs::path base = fs::temp_directory_path() / "nexus_engine_redaction_test_2";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner::glenn, emma_id, true, true).ok());
    }
    // Corrupt emma's local key file so open() cannot load emma's secrets.
    {
        std::ofstream ofs(base / "vault/keys/emma.nxkey", std::ios::binary | std::ios::trunc);
        ofs << "CORRUPT-KEY-DATA\n";
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    engine::UnifiedServerEngine eng(cfg);
    const auto st = eng.open();
    CHECK(!st.ok());

    fs::remove_all(base, ec);
}

}  // namespace


void test_rpc_and_mcp_exit_redaction() {
    const fs::path base = fs::temp_directory_path() / "nexus_engine_redaction_test_3";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);

    const std::string rpc_secret = "mk_rpc_registered_secret_554433";
    const std::string fake_jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ0ZXN0In0.fakesig_rpc_99887766";
    const std::string fake_pem_body = "MIIFAKEKEYBODYLINE998877665544332211";
    const std::string fake_pem =
        "-----BEGIN PRIVATE KEY-----\\n" + fake_pem_body + "\\n-----END PRIVATE KEY-----";

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner::glenn, emma_id, true, true).ok());
        CHECK(pre.accept_secret("emma", "RPC_TOKEN", to_secret(rpc_secret), emma_id).ok());
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    // 1. Direct handle_rpc (store.put -> store.get) returning registered VaultStore secret + structural JWT & PEM.
    const std::string put_req =
        "{\"op\":\"store.put\",\"kind\":\"kv\",\"key\":\"leak\",\"value\":\"tok=" + rpc_secret +
        " Authorization: Bearer " + fake_jwt + " " + fake_pem + "\"}";
    const std::string put_rep = eng.handle_rpc("emma", put_req);
    CHECK(put_rep.find("\"ok\":true") != std::string::npos);

    const std::string get_rep = eng.handle_rpc("emma", "{\"op\":\"store.get\",\"kind\":\"kv\",\"key\":\"leak\"}");
    CHECK(get_rep.find("\"found\":true") != std::string::npos);
    CHECK(get_rep.find(rpc_secret) == std::string::npos);
    CHECK(get_rep.find("fakesig_rpc_99887766") == std::string::npos);
    CHECK(get_rep.find(fake_pem_body) == std::string::npos);

    // 2. McpServer (direct broker() call, not relying on outer handle_rpc scrub):
    //    MCP error response + broker audit record must scrub registered VaultStore secret & structural PEM!
    nexus::app::broker::CallerContext caller;
    caller.ai_name = "emma";
    caller.owner = "glenn";
    caller.workspace_org = "robotgamedevelopers";
    caller.session_id = "sess-mcp-redact";
    const std::string mcp_err_req =
        "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"unknown_" +
        rpc_secret + "_-----BEGIN PRIVATE KEY----- " + fake_pem_body +
        " -----END PRIVATE KEY-----\",\"arguments\":{}}}";
    const std::string mcp_err_rep = eng.broker().handle_json(caller, mcp_err_req);
    CHECK(mcp_err_rep.find(rpc_secret) == std::string::npos);
    CHECK(mcp_err_rep.find(fake_pem_body) == std::string::npos);

    bool saw_audit = false;
    for (const auto& rec : eng.broker().default_audit().snapshot()) {
        if (rec.action == "call" && rec.capability == "mcp.tool.unknown") {
            saw_audit = true;
            CHECK(rec.reason.find(rpc_secret) == std::string::npos);
            CHECK(rec.reason.find(fake_pem_body) == std::string::npos);
        }
    }
    CHECK(saw_audit);

    // 3. McpServer tool result (nexus_health returning ok result text containing registered secret + PEM).
    caller.health.bus_status = "error";
    caller.health.bus_detail = "diag " + rpc_secret + " -----BEGIN PRIVATE KEY----- " + fake_pem_body +
                               " -----END PRIVATE KEY-----";
    const std::string mcp_health_req =
        "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_health\",\"arguments\":{}}}";
    const std::string mcp_health_rep = eng.broker().handle_json(caller, mcp_health_req);
    CHECK(mcp_health_rep.find("\"isError\":false") != std::string::npos);
    CHECK(mcp_health_rep.find(rpc_secret) == std::string::npos);
    CHECK(mcp_health_rep.find(fake_pem_body) == std::string::npos);

    eng.close();
    fs::remove_all(base, ec);
}

int main() {
    test_all_seats_and_live_observer();
    test_corrupt_seat_key_refuses_open();
    test_rpc_and_mcp_exit_redaction();
    std::printf("app_engine_redaction_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
