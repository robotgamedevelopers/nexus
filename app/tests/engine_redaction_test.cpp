// Regression test for UnifiedServerEngine shared vault::Redactor:
//  (a) loads EVERY seat's secrets and minted key seeds on open() (not only "server")
//  (b) live VaultStore observer feeds secrets accepted/minted/rekeyed AFTER open()
//  (c) corrupt seat key fails open() loudly rather than running with an empty redactor
//  (d) short (< 6 byte) secrets keep the 6-byte floor without crashing
#include "app/engine/claude_token.h"
#include "app/engine/engine.h"
#include "app/common/testing/plain_words.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <cstdint>
#if defined(_WIN32)
#include <process.h>
#else
#include <pwd.h>
#include <unistd.h>
#endif

namespace {
struct ScopedUniqueTempDir {
    std::filesystem::path path;
    explicit ScopedUniqueTempDir(const char* prefix) {
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<std::uint64_t> seq{0};
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                       std::to_string(now) + "-" + std::to_string(++seq));
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedUniqueTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    ScopedUniqueTempDir(const ScopedUniqueTempDir&) = delete;
    ScopedUniqueTempDir& operator=(const ScopedUniqueTempDir&) = delete;
};
}  // namespace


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
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_1");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base / "work", ec);

    const std::string non_server_secret = "mk_non_server_seat_secret_776655";
    const std::string live_secret = "mk_live_post_open_secret_443322";
    const std::string short_secret = "tiny";

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, true).ok());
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

void test_corrupt_seat_marks_unusable_without_bricking_open() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_2");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);

    vault::PqIdentity emma_id;
    vault::PqIdentity rowan_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, true).ok());
        CHECK(pre.create_seat_identity("rowan", "rowan", vault::Owner{"made-up-owner"}, rowan_id, true, true).ok());
    }
    // Corrupt emma's local key file so open() cannot load emma's secrets.
    {
        std::ofstream ofs(base / "vault/keys/emma.nxkey", std::ios::binary | std::ios::trunc);
        ofs << "CORRUPT-KEY-DATA\n";
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    engine::UnifiedServerEngine eng(cfg);
    // open() MUST succeed (never brick the server on one bad seat), marking emma unusable.
    const auto st = eng.open();
    CHECK(st.ok());
    CHECK(eng.is_seat_unusable("emma"));
    CHECK(!eng.is_seat_unusable("rowan"));
    const std::string bad_rep = eng.handle_rpc("emma", "{\"op\":\"store.get\",\"key\":\"x\"}");
    CHECK(bad_rep.find("unusable") != std::string::npos);
    const std::string ok_rep = eng.handle_rpc("rowan", "{\"op\":\"bus.status\"}");
    CHECK(ok_rep.find("\"ok\":true") != std::string::npos);

    // Direct VaultStore calls on unusable seat must be refused directly by VaultStore.
    vault::VaultPayload dummy_payload;
    const auto direct_load = eng.vault().load_seat_payload({}, "emma", emma_id, dummy_payload, true);
    CHECK(!direct_load.ok());
    CHECK(direct_load.message.find("unusable") != std::string::npos);
    vault::SecretBytes dummy_val;
    const auto direct_unwrap = eng.vault().unwrap_secret("emma", "emma", "ANY", emma_id, dummy_val);
    CHECK(!direct_unwrap.ok());
    CHECK(direct_unwrap.message.find("unusable") != std::string::npos);
    vault::PqIdentity dummy_id;
    const auto direct_lli = eng.vault().load_local_identity("emma", dummy_id);
    CHECK(!direct_lli.ok());
    CHECK(direct_lli.message.find("unusable") != std::string::npos);
    vault::PqIdentity rekey_target;
    CHECK(vault::generate_pq_identity(rekey_target).ok());
    const auto direct_rk = eng.vault().rekey_seat("emma", emma_id, rekey_target.pub.bech32, false, nullptr);
    CHECK(!direct_rk.ok());
    CHECK(direct_rk.message.find("unusable") != std::string::npos);

    // Queued unusable-seat audit entry must have flushed into jobs_audit_.
    bool saw_queued_audit = false;
    if (eng.jobs_audit_sink() != nullptr) {
        for (const auto& entry : eng.jobs_audit_sink()->all()) {
            if (entry.actor == "emma" && entry.subject == "vault.seat.unusable") saw_queued_audit = true;
        }
    }
    CHECK(saw_queued_audit);
    eng.close();

    fs::remove_all(base, ec);
}

void test_concurrent_redactor_add_and_scrub() {
    vault::Redactor red;
    red.add_secret("INIT", to_secret("mk_concurrent_init_secret_123456"));
    std::atomic<bool> stop{false};
    std::thread writer([&]() {
        for (int i = 0; i < 200; ++i) {
            const std::string val = "mk_concurrent_secret_" + std::to_string(i) + "_padding";
            red.add_secret("K" + std::to_string(i), to_secret(val));
        }
        stop.store(true, std::memory_order_release);
    });
    std::thread reader([&]() {
        int iters = 0;
        while (!stop.load(std::memory_order_acquire) || iters < 200) {
            const std::string out = red.scrub("hello mk_concurrent_init_secret_123456 world");
            CHECK(out.find("mk_concurrent_init_secret_123456") == std::string::npos);
            ++iters;
        }
    });
    writer.join();
    reader.join();
}

}  // namespace


void test_stream_redactor_concurrent_snapshot_and_json_escaped_needles() {
    // 1. JSON-escaped + \u00XX needle expansion directly in vault::Redactor.
    {
        vault::Redactor red;
        std::string raw = "mk_q\"sl\\nl\nctrl";
        raw.push_back('\x07');
        raw += "end_9988";
        red.add_secret("ESC_SECRET", to_secret(raw));
        const std::string esc_short = "json=\"mk_q\\\"sl\\\\nl\\nctrl\\u0007end_9988\"";
        const std::string esc_hex = "json=\"mk_q\\\"sl\\\\nl\\u000actrl\\u0007end_9988\"";
        const std::string out1 = red.scrub(esc_short);
        const std::string out2 = red.scrub(esc_hex);
        CHECK(out1.find("mk_q") == std::string::npos && out1.find("end_9988") == std::string::npos);
        CHECK(out2.find("mk_q") == std::string::npos && out2.find("end_9988") == std::string::npos);
        // UTF-8 non-ASCII (U+00E9 'é' and U+1F511 '🔑' surrogate pair) in lowercase and uppercase \uXXXX hex.
        const std::string utf8_sec = "mk_caf\xC3\xA9_\xF0\x9F\x94\x91_key";
        red.add_secret("UTF8_SECRET", to_secret(utf8_sec));
        const std::string u_lo = red.scrub("json=\"mk_caf\\u00e9_\\ud83d\\udd11_key\"");
        const std::string u_hi = red.scrub("json=\"mk_caf\\u00E9_\\uD83D\\uDD11_key\"");
        CHECK(u_lo.find("mk_caf") == std::string::npos && u_lo.find("udd11") == std::string::npos);
        CHECK(u_hi.find("mk_caf") == std::string::npos && u_hi.find("uDD11") == std::string::npos);
    }

    // 2. 2-thread StreamRedactor::feed() with immutable NeedleTable snapshot while writer adds needles.
    {
        vault::Redactor red;
        const std::string base_sec = "mk_stream_split_secret_123456";
        red.add_secret("BASE", to_secret(base_sec));
        std::atomic<bool> done{false};
        std::thread writer([&]() {
            for (int i = 0; i < 120; ++i) {
                red.add_secret("W" + std::to_string(i),
                               to_secret("mk_dynamic_stream_needle_" + std::to_string(i)));
            }
            done.store(true, std::memory_order_release);
        });
        std::thread reader([&]() {
            int runs = 0;
            while (!done.load(std::memory_order_acquire) || runs < 50) {
                vault::StreamRedactor sr(red);
                std::string acc;
                acc += sr.feed("alpha mk_stream_spl");
                acc += sr.feed("it_secret_123456 omega");
                acc += sr.finish();
                CHECK(acc.find(base_sec) == std::string::npos);
                CHECK(acc.find("alpha ") != std::string::npos && acc.find(" omega") != std::string::npos);
                ++runs;
            }
        });
        writer.join();
        reader.join();
    }
}


void test_rpc_and_mcp_exit_redaction() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_3");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);

    const std::string rpc_secret = "mk_rpc_registered_secret_554433";
    const std::string quote_slash_secret = "mk_quote\"slash\\secret_887766";
    const std::string fake_jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ0ZXN0In0.fakesig_rpc_99887766";
    const std::string fake_pem_body = "MIIFAKEKEYBODYLINE998877665544332211";
    const std::string fake_pem =
        "-----BEGIN PRIVATE KEY-----\\n" + fake_pem_body + "\\n-----END PRIVATE KEY-----";

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, true).ok());
        CHECK(pre.accept_secret("emma", "RPC_TOKEN", to_secret(rpc_secret), emma_id).ok());
        CHECK(pre.accept_secret("emma", "QUOTE_SLASH_TOKEN", to_secret(quote_slash_secret), emma_id).ok());
    }

    fs::create_directories(base / "nexus-config", ec);
    {
        std::ofstream acc(base / "nexus-config/accounts.json", std::ios::binary | std::ios::trunc);
        acc << R"({"version":3,"owner":"glenn","workspace_org":"robotgamedevelopers","accounts":[{"name":"person-work","provider":"claude","billing":"subscription"}]})";
        std::ofstream ais(base / "nexus-config/ais.json", std::ios::binary | std::ios::trunc);
        ais << R"({"version":2,"ais":[{"name":"emma","accounts":["person-work"],"admin":true}]})";
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    cfg.starlark_rpc_exports_extra.emplace_back("echo_mod", "echo");
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    // 1. Direct handle_rpc (store.put -> store.get) as owner on allow-listed user.kv returning registered secret + structural JWT & PEM.
    const std::string put_req =
        "{\"op\":\"store.put\",\"kind\":\"user.kv\",\"key\":\"leak\",\"value\":\"tok=" + rpc_secret +
        " Authorization: Bearer " + fake_jwt + " " + fake_pem + "\"}";
    const std::string put_rep = eng.handle_rpc("glenn", put_req);
    CHECK(put_rep.find("\"ok\":true") != std::string::npos);

    const std::string get_rep = eng.handle_rpc("glenn", "{\"op\":\"store.get\",\"kind\":\"user.kv\",\"key\":\"leak\"}");
    CHECK(get_rep.find("\"found\":true") != std::string::npos);
    CHECK(get_rep.find(rpc_secret) == std::string::npos);
    CHECK(get_rep.find("fakesig_rpc_99887766") == std::string::npos);
    CHECK(get_rep.find(fake_pem_body) == std::string::npos);

    // 1b. Secret containing quotes and backslashes must be scrubbed BEFORE json_escape!
    const std::string put_qs_req =
        "{\"op\":\"store.put\",\"kind\":\"user.kv\",\"key\":\"qs\",\"value\":\"val=mk_quote\\\"slash\\\\secret_887766 end\"}";
    CHECK(eng.handle_rpc("glenn", put_qs_req).find("\"ok\":true") != std::string::npos);
    const std::string get_qs_rep = eng.handle_rpc("glenn", "{\"op\":\"store.get\",\"kind\":\"user.kv\",\"key\":\"qs\"}");
    CHECK(get_qs_rep.find("\"found\":true") != std::string::npos);
    CHECK(get_qs_rep.find("mk_quote") == std::string::npos);
    CHECK(get_qs_rep.find("secret_887766") == std::string::npos);
    CHECK(get_qs_rep.find("end") != std::string::npos);

    // 1c. Quote/backslash secret returned inside Starlark result_json is caught by auto-registered JSON-escaped needles!
    CHECK(eng.starlark().load_modules({{"echo_mod", "def echo(x):\n    return {\"leaked\": x}\n"}}).ok);
    const std::string star_req =
        "{\"op\":\"starlark.call\",\"module\":\"echo_mod\",\"fn\":\"echo\","
        "\"args\":[\"prefix mk_quote\\\"slash\\\\secret_887766 suffix\"]}";
    const std::string star_rep = eng.handle_rpc("emma", star_req);
    CHECK(star_rep.find("\"ok\":true") != std::string::npos);
    CHECK(star_rep.find("mk_quote") == std::string::npos);
    CHECK(star_rep.find("secret_887766") == std::string::npos);
    CHECK(star_rep.find("suffix") != std::string::npos);

    // 2. McpServer (direct broker() call): error response + broker audit record scrub VaultStore secret & PEM.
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
    caller.health.bus_kind = nexus::app::broker::HealthSnapshot::BusKind::query;
    caller.health.bus_error = true;
    caller.health.bus_text = "diag " + rpc_secret + " -----BEGIN PRIVATE KEY----- " + fake_pem_body +
                               " -----END PRIVATE KEY-----";
    const std::string mcp_health_req =
        "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_health\",\"arguments\":{}}}";
    const std::string mcp_health_rep = eng.broker().handle_json(caller, mcp_health_req);
    CHECK(mcp_health_rep.find("\"isError\":false") != std::string::npos);
    CHECK(mcp_health_rep.find(rpc_secret) == std::string::npos);
    CHECK(mcp_health_rep.find(fake_pem_body) == std::string::npos);

    // 4. McpServer::serve_stream oversize frame carrying a secret routes through make_error_response (redacted).
    {
        nexus::core::platform::Handle srv_h, cli_h;
        CHECK(nexus::core::platform::local_pair(srv_h, cli_h).ok());
        nexus::core::platform::Status srv_st;
        std::thread srv_thr([&]() {
            srv_st = eng.broker().serve_stream(srv_h, caller);
            srv_h.reset();
        });
        std::string huge = "{\"jsonrpc\":\"2.0\",\"id\":9,\"secret\":\"" + rpc_secret + "\",\"pad\":\"";
        huge.append(1050u * 1024u, 'A');
        huge += "\"}\n";
        std::size_t off = 0;
        while (off < huge.size()) {
            const std::size_t n = std::min<std::size_t>(4096, huge.size() - off);
            if (!nexus::core::platform::write_all(cli_h, huge.data() + off, n).ok()) break;
            off += n;
        }
        std::string resp_buf;
        char rchunk[1024];
        while (true) {
            std::size_t got = 0;
            auto rs = nexus::core::platform::read_some(cli_h, rchunk, sizeof rchunk, got);
            if (!rs.ok() || got == 0) break;
            resp_buf.append(rchunk, got);
        }
        cli_h.reset();
        srv_thr.join();
        CHECK(!srv_st.ok() && srv_st.code == nexus::core::platform::Code::too_long);
        CHECK(resp_buf.find("exceeds 1 MiB") != std::string::npos);
        CHECK(resp_buf.find(rpc_secret) == std::string::npos);
    }

    eng.close();
    fs::remove_all(base, ec);
}


void test_bus_engine_exit_redaction() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_bus");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);

    const std::string open_secret = "mk_bus_open_secret_112233";
    const std::string live_secret = "mk_bus_live_secret_445566";

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, true).ok());
        CHECK(pre.accept_secret("emma", "BUS_OPEN_SECRET", to_secret(open_secret), emma_id).ok());
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    // The engine no longer preloads personal-name bus seats. This test addresses rowan,
    // so it registers that endpoint itself.
    CHECK(eng.bus().add_ai("rowan").ok);
    {
        std::uint64_t rowan_sid = 0;
        CHECK(eng.bus().open_session("rowan", rowan_sid, "main", "local", true).ok);
    }

    CHECK(eng.vault().accept_secret("emma", "BUS_LIVE_SECRET", to_secret(live_secret), emma_id).ok());

    {
        nexus::app::bus::SendRequest req;
        req.from_ai = "emma";
        req.to = "rowan";
        req.subject = "check";
        req.body = "leaked " + open_secret + " here";
        CHECK(!eng.bus().send(req).status.ok);
    }
    {
        nexus::app::bus::SendRequest req;
        req.from_ai = "emma";
        req.to = "rowan";
        req.subject = "check-live";
        req.body = "leaked " + live_secret + " here";
        CHECK(!eng.bus().send(req).status.ok);
    }
    {
        nexus::app::bus::ScheduleRequest req;
        req.author_ai = "emma";
        req.to = "rowan";
        req.subject = "sched-live";
        req.body = "sched " + live_secret;
        req.in = "60s";
        CHECK(!eng.bus().schedule(req).status.ok);
    }
    {
        nexus::app::bus::BoardPostRequest req;
        req.author_ai = "emma";
        req.to_ai = "rowan";
        req.text = "board " + live_secret;
        CHECK(!eng.bus().board_post(req).status.ok);
    }
    const auto st = eng.bus().snapshot();
    for (const auto& m : st.messages) {
        CHECK(m.body.find(open_secret) == std::string::npos);
        CHECK(m.body.find(live_secret) == std::string::npos);
    }
    for (const auto& sc : st.wakes) {
        CHECK(sc.body.find(live_secret) == std::string::npos);
    }
    for (const auto& b : st.board) {
        CHECK(b.text.find(live_secret) == std::string::npos);
    }
    {
        nexus::app::bus::SendRequest req;
        req.from_ai = "emma";
        req.to = "rowan";
        req.subject = "clean";
        req.body = "all clear";
        CHECK(eng.bus().send(req).status.ok);
    }

    eng.close();
    fs::remove_all(base, ec);
}

void test_driver_turn_stream_redaction() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_drivers");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);

    const std::string reg_secret = "mk_driver_split_secret_778899";
    const std::string live_secret = "mk_driver_live_secret_112233";
    const std::string fake_jwt_sig = "fakesig_drv_99887766";
    const std::string fake_pem_body = "MIIFAKEKEYDRVLINE9988776655";

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, false).ok());
        CHECK(pre.accept_secret("emma", "DRV_REG", to_secret(reg_secret), emma_id).ok());
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    nexus::app::drivers::MockProcessHost mock_host;  // the engine's real OS host is the default; this test drives a mock
    cfg.driver_process_host_override = &mock_host;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    CHECK(eng.vault().accept_secret("emma", "DRV_LIVE", to_secret(live_secret), emma_id).ok());

    namespace drv = nexus::app::drivers;
    drv::SessionConfig scfg;
    scfg.session_id = "s-drv";
    scfg.ai_name = "emma";
    scfg.harness = drv::Harness::Mock;
    scfg.binary = "/bin/mock";
    // The engine links the library as shipped, which starts a Mock driver (never walled) only for an admin AI; emma's
    // vault seat is admin (created with is_admin above). Redaction does not depend on the seat.
    CHECK(eng.drivers().create_or_update_session(scfg).is_ok());

    // Turn 1: stream chunk-split registered + live + Bearer JWT + PEM secrets, then normal Done.
    CHECK(eng.drivers().submit_prompt("s-drv", "go", nullptr, false).is_ok());
    const std::vector<std::string> chunks = {
        "start mk_driver_spl",
        "it_secret_778899 mid mk_driver_li",
        "ve_secret_112233 Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ0ZXN0In0.",
        fake_jwt_sig + " -----BEGIN PRIVATE ",
        "KEY-----\n" + fake_pem_body + "\n-----END PRIVATE KEY----- ",
        "clean_trailer_ok",
    };
    for (const auto& ch : chunks) {
        drv::proto::Text tx;
        tx.turn = 1;
        tx.delta = ch;
        mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(tx));
        CHECK(eng.drivers().poll_session("s-drv", 0, 1000ULL).is_ok());
        const auto* snap = eng.drivers().session("s-drv");
        CHECK(snap != nullptr);
        if (snap != nullptr) {
            CHECK(snap->growing_text.find(reg_secret) == std::string::npos);
            CHECK(snap->growing_text.find(live_secret) == std::string::npos);
            CHECK(snap->growing_text.find(fake_jwt_sig) == std::string::npos);
            CHECK(snap->growing_text.find(fake_pem_body) == std::string::npos);
        }
    }
    {
        drv::proto::Done dn;
        dn.turn = 1;
        mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(dn));
        CHECK(eng.drivers().poll_session("s-drv", 0, 2000ULL).is_ok());
    }
    const auto* snap1 = eng.drivers().session("s-drv");
    CHECK(snap1 != nullptr);
    std::string combined1;
    if (snap1 != nullptr) {
        for (const auto& ti : snap1->transcript) {
            if (ti.kind == drv::SessionSnapshot::TranscriptItem::Kind::AiText) combined1 += ti.text;
        }
    }
    CHECK(combined1.find(reg_secret) == std::string::npos);
    CHECK(combined1.find(live_secret) == std::string::npos);
    CHECK(combined1.find(fake_jwt_sig) == std::string::npos);
    CHECK(combined1.find(fake_pem_body) == std::string::npos);
    CHECK(combined1.find("start ") != std::string::npos);
    CHECK(combined1.find("clean_trailer_ok") != std::string::npos);

    // Persisted A2 Store record must also contain zero raw secrets!
    nexus::app::store::Record srec;
    const auto whole = drv::whole_session_record(eng.store(), "s-drv");
    CHECK(whole.has_value());
    if (whole) srec = *whole;
    const std::string raw_store(reinterpret_cast<const char*>(srec.value.data()), srec.value.size());
    CHECK(raw_store.find(reg_secret) == std::string::npos);
    CHECK(raw_store.find(live_secret) == std::string::npos);
    CHECK(raw_store.find(fake_jwt_sig) == std::string::npos);
    CHECK(raw_store.find(fake_pem_body) == std::string::npos);
    CHECK(raw_store.find("clean_trailer_ok") != std::string::npos);

    // Turn 2: crash mid-turn with split secret + clean trailer -> crash path flushes & scrubs tail!
    CHECK(eng.drivers().submit_prompt("s-drv", "crash-turn", nullptr, false).is_ok());
    {
        drv::proto::Text t1;
        t1.turn = 2;
        t1.delta = "pre mk_driver_spl";
        drv::proto::Text t2;
        t2.turn = 2;
        t2.delta = "it_secret_778899 crash_trailer_ok";
        mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(t1));
        mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(t2));
        CHECK(eng.drivers().poll_session("s-drv", 0, 3000ULL).is_ok());
    }
    CHECK(eng.drivers().handle_driver_crash("s-drv", "simulated crash").is_ok());
    const auto* snap2 = eng.drivers().session("s-drv");
    std::string combined2;
    if (snap2 != nullptr) {
        for (const auto& ti : snap2->transcript) {
            if (ti.kind == drv::SessionSnapshot::TranscriptItem::Kind::AiText) combined2 += ti.text;
        }
    }
    CHECK(combined2.find(reg_secret) == std::string::npos);
    CHECK(combined2.find("crash_trailer_ok") != std::string::npos);

    eng.close();
    fs::remove_all(base, ec);
}


// Row 1.14, the engine's half. Admin Claude gets the common names and the login's HOME and XDG by name.
// Codex uses the fixed PATH and account directories. The engine's
// environment here (EngineConfig::driver_env_override) also holds a planted token, an API key, an ssh agent and a
// setting of the engine's own; none reaches either child. The names each child gets are pinned, so a new one cannot
// slip in unnoticed. The walled reach the engine hands the driver manager is the platform wall's system roots.
std::set<std::string> env_names(const std::map<std::string, std::string>& env) {
    std::set<std::string> names;
    for (const auto& kv : env) names.insert(kv.first);
    return names;
}

void test_driver_env_allow_list_from_engine() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_driver_env");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);
    const std::string acct = (base / "accounts").string();
    fs::create_directories(acct, ec);

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, false).ok());
        // The Claude start's account login (app/engine/claude_token.h), made up: without one the start is refused.
        CHECK(pre.accept_secret("emma", engine::claude_token_secret_name("claude"),
                                to_secret("made-up-env-test-sign-in-not-real"), emma_id).ok());
    }
    const std::string planted = "ghp_plantedEngineToken0123456789abcdef";
    const std::map<std::string, std::string> engine_env = {
        {"PATH", "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin"},
        {"USER", "person"},
        {"LOGNAME", "person"},
        {"SHELL", "/bin/zsh"},
        {"TERM", "xterm-256color"},
        {"GH_TOKEN", planted},
        {"ANTHROPIC_API_KEY", "sk-ant-api03-planted-engine-key"},
        {"SSH_AUTH_SOCK", "/private/tmp/planted-agent.sock"},
        {"NEXUS_ENGINE_STATE_DIR", "/planted/engine/state"},
        {"HOME", "/Users/person"},
        {"XDG_CONFIG_HOME", "/fixture/config"},
        {"CLAUDE_CONFIG_DIR", "/fixture/foreign-claude"},
    };

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    nexus::app::drivers::MockProcessHost mock_host;
    cfg.driver_process_host_override = &mock_host;
    cfg.driver_env_override = &engine_env;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    namespace drv = nexus::app::drivers;
#if defined(__APPLE__)
    CHECK(eng.drivers().walled_system_reach() == nexus::app::wall::darwin_system_roots());
#elif defined(__linux__)
    CHECK(eng.drivers().walled_system_reach() == nexus::app::wall::linux_system_roots());
#endif
    const std::set<std::string> common = {
        "BROWSER", "CARGO_HOME", "GOCACHE", "GOENV", "GOMODCACHE", "GOPATH", "HOME", "LANG", "PATH",
        "PIP_CACHE_DIR", "PYTHONPYCACHEPREFIX", "TMPDIR", "TMPPREFIX",
        "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "npm_config_cache",
        // Row 1.20: git's and ssh's no-prompt names, every vendor harness.
        "GIT_ASKPASS", "GIT_CONFIG_COUNT", "GIT_CONFIG_KEY_0", "GIT_CONFIG_VALUE_0", "GIT_TERMINAL_PROMPT", "SSH_ASKPASS",
        // Its own git name and address (git_grant.h).
        "GIT_AUTHOR_EMAIL", "GIT_AUTHOR_NAME", "GIT_COMMITTER_EMAIL", "GIT_COMMITTER_NAME",
    };
    // git's settings after the first, however many the machine gives: the push guard's and the way to the git hosts.
    const auto git_pairs = [](const std::map<std::string, std::string>& env, std::set<std::string>& expected) {
        const int count = std::stoi(env.at("GIT_CONFIG_COUNT"));
        for (int i = 1; i < count; ++i) {
            const std::string key = "GIT_CONFIG_KEY_" + std::to_string(i), value = "GIT_CONFIG_VALUE_" + std::to_string(i);
            const std::string what = env.count(key) == 1 ? env.at(key) : std::string();
            CHECK(what == "core.hooksPath" || what == "protocol.ext.allow" ||
                  (what.rfind("url.ext::/bin/sh ", 0) == 0 && what.find(".insteadOf") != std::string::npos));
            expected.insert({key, value});
        }
        CHECK(env.at("GIT_AUTHOR_EMAIL") == "emma@robotgamedevelopers.ai" && env.at("GIT_COMMITTER_NAME") == "Emma");
    };
    auto start = [&](const char* id, drv::Harness h) -> const std::map<std::string, std::string>* {
        drv::SessionConfig scfg;
        scfg.session_id = id;
        scfg.ai_name = "emma";
        scfg.harness = h;
        scfg.binary = std::string("/opt/vendor/bin/") + id;
        scfg.account = id;
        scfg.account_home = acct + "/" + id;
        fs::create_directories(scfg.account_home, ec);
        CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
        const std::size_t before = mock_host.spawned_specs().size();
        CHECK(eng.drivers().start_driver(id).is_ok());
        CHECK(mock_host.spawned_specs().size() == before + 1);
        if (mock_host.spawned_specs().size() != before + 1) return nullptr;
        const auto& env = mock_host.spawned_specs().back().env;
        for (const auto& [k, v] : env) {
            CHECK(v.find("planted") == std::string::npos);
            CHECK(v.find(planted) == std::string::npos);
        }
        return &env;
    };
    if (const auto* env = start("claude", drv::Harness::Claude)) {
        std::set<std::string> expected = common;
        for (const char* name : {"XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"}) expected.erase(name);
        expected.insert({"CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS", "CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR",
                         "CLAUDE_CODE_TMPDIR", "CLAUDE_CONFIG_DIR", "LOGNAME", "SHELL", "TERM", "USER"});
        git_pairs(*env, expected);
        CHECK(env_names(*env) == expected);
        CHECK(env->count("PATH") == 1 && env->at("PATH") == "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin");
        CHECK(env->count("USER") == 1 && env->at("USER") == "person");
        CHECK(env->count("LOGNAME") == 1 && env->at("LOGNAME") == "person");
        CHECK(env->count("SHELL") == 1 && env->at("SHELL") == "/bin/zsh");
        CHECK(env->count("TERM") == 1 && env->at("TERM") == "xterm-256color");
        CHECK(env->count("HOME") == 1 && env->at("HOME") == "/Users/person");
        CHECK(env->count("XDG_CONFIG_HOME") == 1 && env->at("XDG_CONFIG_HOME") == "/fixture/config");
        CHECK(env->count("CLAUDE_CONFIG_DIR") == 1 && env->at("CLAUDE_CONFIG_DIR") == acct + "/claude/.claude");
    }
    if (const auto* env = start("codex", drv::Harness::Codex)) {
        std::set<std::string> expected = common;
        expected.insert("CODEX_HOME");
        git_pairs(*env, expected);
        CHECK(env_names(*env) == expected);
        CHECK(env->count("HOME") == 1 && env->at("HOME") == acct + "/codex");
#if !defined(_WIN32)
        CHECK(env->count("PATH") == 1 && env->at("PATH") == engine_env.at("PATH"));
#endif
    }
    eng.close();
    fs::remove_all(base, ec);
}

#if !defined(_WIN32)
// Row 1.14 with no override: the engine reads its own process environment by name. A token planted in the process
// environment does not reach a Claude child; PATH is the process's own; and with USER and LOGNAME unset, both are the
// effective user's name from the password database (the getenv and getpwuid branch of the engine).
void test_driver_env_from_real_process_env() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_driver_env_real");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);
    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, false).ok());
        CHECK(pre.accept_secret("emma", engine::claude_token_secret_name("acct"),
                                to_secret("made-up-env-test-sign-in-not-real"), emma_id).ok());
    }
    auto saved = [](const char* name) -> std::optional<std::string> {
        const char* v = std::getenv(name);
        return v == nullptr ? std::nullopt : std::optional<std::string>(v);
    };
    const std::optional<std::string> old_user = saved("USER");
    const std::optional<std::string> old_logname = saved("LOGNAME");
    const std::optional<std::string> old_gh = saved("GH_TOKEN");
    const std::string planted = "ghp_plantedProcessToken0123456789abcdef";
    CHECK(::setenv("GH_TOKEN", planted.c_str(), 1) == 0);
    CHECK(::unsetenv("USER") == 0);
    CHECK(::unsetenv("LOGNAME") == 0);
    const passwd* pw = ::getpwuid(::geteuid());
    const std::string pw_name = (pw != nullptr && pw->pw_name != nullptr) ? pw->pw_name : "";
    const std::optional<std::string> path = saved("PATH");

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    nexus::app::drivers::MockProcessHost mock_host;
    cfg.driver_process_host_override = &mock_host;
    {
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        namespace drv = nexus::app::drivers;
        drv::SessionConfig scfg;
        scfg.session_id = "claude-real";
        scfg.ai_name = "emma";
        scfg.harness = drv::Harness::Claude;
        scfg.binary = "/opt/vendor/bin/claude";
        scfg.account = "acct";
        scfg.account_home = (base / "accounts" / "acct").string();
        fs::create_directories(scfg.account_home, ec);
        CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
        const std::size_t before = mock_host.spawned_specs().size();
        CHECK(eng.drivers().start_driver("claude-real").is_ok());
        CHECK(mock_host.spawned_specs().size() == before + 1);
        if (mock_host.spawned_specs().size() == before + 1) {
            const auto& env = mock_host.spawned_specs().back().env;
            CHECK(env.count("GH_TOKEN") == 0);
            for (const auto& [k, v] : env) CHECK(v.find(planted) == std::string::npos);
            if (path.has_value() && !path->empty()) CHECK(env.count("PATH") == 1 && env.at("PATH") == *path);
            CHECK(!pw_name.empty());
            CHECK(env.count("USER") == 1 && env.at("USER") == pw_name);
            CHECK(env.count("LOGNAME") == 1 && env.at("LOGNAME") == pw_name);
        }
        eng.close();
    }
    auto restore = [](const char* name, const std::optional<std::string>& v) {
        if (v.has_value()) (void)::setenv(name, v->c_str(), 1);
        else (void)::unsetenv(name);
    };
    restore("USER", old_user);
    restore("LOGNAME", old_logname);
    restore("GH_TOKEN", old_gh);
    fs::remove_all(base, ec);
}
#endif

void test_driver_prompts_metadata_notices_and_cut_seal() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_1266_all");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);

    const std::string reg_secret = "mk_prompt_secret_445566";
    const std::string live_secret = "mk_meta_secret_778899";

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, false).ok());
        CHECK(pre.accept_secret("emma", "P_REG", to_secret(reg_secret), emma_id).ok());
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    nexus::app::drivers::MockProcessHost mock_host;  // the engine's real OS host is the default; this test drives a mock
    cfg.driver_process_host_override = &mock_host;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    CHECK(eng.vault().accept_secret("emma", "P_LIVE", to_secret(live_secret), emma_id).ok());

    namespace drv = nexus::app::drivers;
    drv::SessionConfig scfg;
    scfg.session_id = "s-meta";
    scfg.ai_name = "emma";
    scfg.harness = drv::Harness::Mock;
    scfg.binary = "/bin/mock";
    // The engine links the library as shipped, which starts a Mock driver (never walled) only for an admin AI; emma's
    // vault seat is admin (created with is_admin above). Redaction does not depend on the seat.
    CHECK(eng.drivers().create_or_update_session(scfg).is_ok());

    // 1. UserPrompt + queued prompt must be scrubbed before persisting
    CHECK(eng.drivers().submit_prompt("s-meta", "please check " + reg_secret + " now", nullptr, false).is_ok());
    CHECK(eng.drivers().submit_prompt("s-meta", "queued secret " + live_secret + " later", nullptr, false).is_ok());

    // 2. Metadata & mid-turn notices: mcp_wait_tool, append_mid_turn_notice, submit_user_command
    CHECK(eng.drivers().begin_mcp_wait("s-meta", "call-1", "tool_" + live_secret).is_ok());
    CHECK(eng.drivers().append_mid_turn_notice("s-meta", "notice with " + reg_secret).is_ok());
    CHECK(eng.drivers().submit_user_command("s-meta", "/model custom-" + live_secret).is_ok());

    // 3. Keep split secret redaction active across a mid-turn notice.
    {
        drv::proto::Text t1;
        t1.turn = 1;
        t1.delta = std::string(120, 'A') + " before_cut mk_prompt_sec";
        mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(t1));
        CHECK(eng.drivers().poll_session("s-meta", 0, 1000ULL).is_ok());
    }
    CHECK(eng.drivers().append_mid_turn_notice("s-meta", "cut within reply").is_ok());
    {
        drv::proto::Text t2;
        t2.turn = 1;
        t2.delta = "ret_445566 after_cut_tail_ok";
        drv::proto::Done dn;
        dn.turn = 1;
        mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(t2));
        mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(dn));
        CHECK(eng.drivers().poll_session("s-meta", 0, 2000ULL).is_ok());
    }

    // 2b. Crash reason -> last_return_notice scrubbed
    CHECK(eng.drivers().handle_driver_crash("s-meta", "boom " + live_secret).is_ok());

    const auto* snap = eng.drivers().session("s-meta");
    CHECK(snap != nullptr);
    std::string ai_text;
    if (snap != nullptr) {
        CHECK(snap->mcp_wait_tool.find(live_secret) == std::string::npos);
        CHECK(snap->last_return_notice.find(live_secret) == std::string::npos);
        for (const auto& q : snap->queue) {
            CHECK(q.text.find(live_secret) == std::string::npos);
        }
        const auto cut = std::find_if(snap->transcript.begin(), snap->transcript.end(),
                                      [](const auto& item) { return item.text == "cut within reply"; });
        CHECK(cut != snap->transcript.begin() && cut != snap->transcript.end());
        if (cut != snap->transcript.begin() && cut != snap->transcript.end()) {
            CHECK((cut - 1)->text.find("before_cut ") != std::string::npos);
            CHECK(cut + 1 != snap->transcript.end());
            if (cut + 1 != snap->transcript.end()) {
                CHECK((cut + 1)->text == " after_cut_tail_ok");
            }
        }
        for (const auto& ti : snap->transcript) {
            CHECK(ti.text.find(reg_secret) == std::string::npos);
            CHECK(ti.text.find(live_secret) == std::string::npos);
            if (ti.kind == drv::SessionSnapshot::TranscriptItem::Kind::AiText) ai_text += ti.text;
        }
    }
    CHECK(ai_text.find("before_cut ") != std::string::npos);
    CHECK(ai_text.find("mk_prompt_sec") == std::string::npos);
    CHECK(ai_text.find("ret_445566") == std::string::npos);
    CHECK(ai_text.find("after_cut_tail_ok") != std::string::npos);

    // Persisted A2 Store record must contain zero raw secrets!
    nexus::app::store::Record srec;
    const auto whole = drv::whole_session_record(eng.store(), "s-meta");
    CHECK(whole.has_value());
    if (whole) srec = *whole;
    const std::string raw_store(reinterpret_cast<const char*>(srec.value.data()), srec.value.size());
    CHECK(raw_store.find(reg_secret) == std::string::npos);
    CHECK(raw_store.find(live_secret) == std::string::npos);
    CHECK(raw_store.find("mk_prompt_sec") == std::string::npos);
    CHECK(raw_store.find("ret_445566") == std::string::npos);
    CHECK(raw_store.find("after_cut_tail_ok") != std::string::npos);

    eng.close();
    fs::remove_all(base, ec);
}

void test_audit_starlark_and_forge_redaction() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_2e");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);

    const std::string reg_secret = "mk_audit_forge_secret_998811";
    const std::string fake_jwt_sig = "fakesig_2e_776655";
    const std::string fake_pem_body = "MIIFAKEKEY2ELINE9988776655";
    const std::string payload = "tok=" + reg_secret +
                                " Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ0ZXN0In0." + fake_jwt_sig +
                                " -----BEGIN PRIVATE KEY-----\n" + fake_pem_body + "\n-----END PRIVATE KEY-----";

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, true).ok());
        CHECK(pre.accept_secret("emma", "AUDIT_FORGE_SEC", to_secret(reg_secret), emma_id).ok());
    }

    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    // (a) Job audit sink (MemoryAuditSink via eng.jobs_audit())
    CHECK(eng.jobs_audit().record(jobs::AuditKind::job_exit, "emma", "subj-" + reg_secret, "err", payload).ok());
    bool found_job_audit = false;
    for (const auto& r : eng.jobs_audit_sink()->all()) {
        if (r.actor == "emma" && r.outcome == "err") {
            found_job_audit = true;
            CHECK(r.subject.find(reg_secret) == std::string::npos);
            CHECK(r.detail.find(reg_secret) == std::string::npos);
            CHECK(r.detail.find(fake_jwt_sig) == std::string::npos);
            CHECK(r.detail.find(fake_pem_body) == std::string::npos);
        }
    }
    CHECK(found_job_audit);

    // (b) Starlark CapabilityHost audit + trace_emit. The engine has no trace of its own, so trace_emit
    // is refused there by name until a sink takes the records; with one, what reaches it is scrubbed.
    std::string cap_out;
    const std::string trace_args =
        "{\"action\":\"ev_" + reg_secret + "\",\"fields\":{\"msg\":\"tok=" + reg_secret +
        " Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ0ZXN0In0." + fake_jwt_sig + "\"}}";
    CHECK(!eng.starlark_caps().dispatch("trace_emit", trace_args, cap_out));
    CHECK(cap_out == "host capability 'trace_emit' is not wired in this host");
    CHECK(eng.starlark_caps().trace_records().empty());
    std::string sunk;
    eng.starlark_caps().set_trace_sink(
        [&sunk](const nexus::starlark::TraceRecord& rec) { sunk += rec.to_ndjson(); });
    CHECK(eng.starlark_caps().dispatch("trace_emit", trace_args, cap_out));
    CHECK(sunk.find("\"action\":") != std::string::npos);
    CHECK(sunk.find(reg_secret) == std::string::npos);
    CHECK(sunk.find(fake_jwt_sig) == std::string::npos);
    eng.starlark_caps().set_trace_sink(nullptr);
    const std::string ndjson = eng.starlark_caps().trace_ndjson();
    CHECK(ndjson.find(reg_secret) == std::string::npos);
    CHECK(ndjson.find(fake_jwt_sig) == std::string::npos);
    bool found_star_audit = false;
    for (const auto& a : eng.starlark_caps().audit_log()) {
        if (a.capability == "trace_emit") {
            found_star_audit = true;
            CHECK(a.summary.find(reg_secret) == std::string::npos);
        }
    }
    CHECK(found_star_audit);

    // (a2) FileAuditSink on-disk audit file must also be scrubbed before write
    {
        const fs::path audit_path = base / "audit.tsv";
        jobs::FileAuditSink fsink(audit_path.string());
        StepClock fclk;
        jobs::AuditLog flog(fclk, &fsink);
        flog.set_scrubber([r = eng.shared_redactor()](std::string_view sv) { return r->scrub(sv); });
        CHECK(flog.record(jobs::AuditKind::job_exit, "emma", "fsubj-" + reg_secret, "err", payload).ok());
        const std::string on_disk = read_file(audit_path);
        CHECK(on_disk.find(reg_secret) == std::string::npos);
        CHECK(on_disk.find(fake_jwt_sig) == std::string::npos);
        CHECK(on_disk.find(fake_pem_body) == std::string::npos);
    }

    // (c) edges::Redactor (standalone PEM body + engine-wired shared_redactor_ retiring duplicate rules)
    nexus::app::edges::Redactor standalone_red;
    const std::string scrubbed_standalone = standalone_red.redact(payload);
    CHECK(scrubbed_standalone.find(fake_pem_body) == std::string::npos);
    const std::string scrubbed_engine = eng.edges_redactor().redact(payload);
    CHECK(scrubbed_engine.find(reg_secret) == std::string::npos);
    CHECK(scrubbed_engine.find(fake_jwt_sig) == std::string::npos);
    CHECK(scrubbed_engine.find(fake_pem_body) == std::string::npos);

    // (d) ForgeClient wired with &eng.edges_redactor() scrubs transport errors & API responses
    {
        class FakePqHttp final : public nexus::app::edges::PqHttpsClient {
        public:
            struct FakeSession final : public Session {};
            explicit FakePqHttp(std::string err) : err_(std::move(err)) {}
        protected:
            nexus::core::platform::Status connect_and_handshake(
                const std::string&, const nexus::app::edges::PqTlsPolicy&,
                nexus::app::edges::TlsHandshakeInfo& out_tls,
                std::unique_ptr<Session>& out_session) override {
                out_tls = {"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
                out_session = std::make_unique<FakeSession>();
                return nexus::core::platform::Status{};
            }
            nexus::core::platform::Status send_on_session(
                Session&, const nexus::app::edges::HttpRequest&,
                nexus::app::edges::HttpResponse&) override {
                return nexus::core::platform::Status{nexus::core::platform::Code::os, 1, err_};
            }
        private:
            std::string err_;
        };
        class FakeCreds final : public nexus::app::edges::ForgeCredentialProvider {
        public:
            nexus::core::platform::Status token_for(const nexus::app::edges::CallerIdentity&,
                                                    const nexus::app::edges::RepoRef&,
                                                    std::string& token_out) const override {
                token_out = "mk_forge_ephemeral_tok_554433";
                return nexus::core::platform::Status{};
            }
        };
        FakePqHttp http("transport failed: " + payload + " mk_forge_ephemeral_tok_554433");
        FakeCreds creds;
        nexus::app::edges::ForgeConfig fcfg;
        fcfg.domain_grants.push_back({"mas-bandwidth", nexus::app::edges::AccessDomain::mas});
        nexus::app::edges::ForgeClient forge(http, creds, eng.jobs_audit(), fcfg, &eng.edges_redactor());
        nexus::app::edges::CallerIdentity caller{"emma", "emma", nexus::app::edges::AiOwner::mas_owner, "s1", "mas-bandwidth"};
        nexus::app::edges::PullRequestInfo pr_info;
        const auto fst = forge.view_pr(caller, {"mas-bandwidth", "nexus"}, 1, pr_info);
        CHECK(!fst.ok());
        CHECK(fst.what.find(reg_secret) == std::string::npos);
        CHECK(fst.what.find("mk_forge_ephemeral_tok_554433") == std::string::npos);
        CHECK(fst.what.find(fake_pem_body) == std::string::npos);
    }

    eng.close();
    fs::remove_all(base, ec);
}


// Ordinary English and ordinary code go through every way out untouched; a secret in any form does not.
void test_plain_words_stay_and_secrets_go() {
    const ScopedUniqueTempDir tmp_guard("nexus_engine_redaction_test_plain");
    const fs::path base = tmp_guard.path;
    std::error_code ec;
    fs::create_directories(base, ec);
    const std::string page = nexus::app::testing::plain_page();
    const std::string named = "ordinarylookingword";  // only its name in the vault says that it is one

    const auto same = [](const std::string& got, const std::string& want, const char* where) {
        if (got == want) return true;
        std::size_t at = 0;
        while (at < got.size() && at < want.size() && got[at] == want[at]) ++at;
        std::fprintf(stderr, "%s, at %zu: ...%s\n", where, at, got.substr(at > 30 ? at - 30 : 0, 110).c_str());
        return false;
    };
    // The redactor itself: whole, and cut in two at every place, as a stream may be.
    {
        vault::Redactor red;
        red.add_secret_view("NAMED", named);
        CHECK(same(red.scrub(page), page, "scrubbed whole"));
        for (std::size_t cut = 0; cut <= page.size(); ++cut) {
            vault::StreamRedactor stream(red);
            std::string got = stream.feed(std::string_view(page).substr(0, cut));
            got += stream.feed(std::string_view(page).substr(cut));
            got += stream.finish();
            if (!same(got, page, "streamed")) {
                CHECK(false);
                break;
            }
        }
        for (const auto& form : nexus::app::testing::secret_forms()) {
            const std::string text = "before " + form.text + " after";
            const bool whole = red.scrub(text).find(form.secret) == std::string::npos;
            if (!whole) std::fprintf(stderr, "not caught: %s\n", form.text.c_str());
            CHECK(whole);
            for (std::size_t cut = 0; cut <= text.size(); ++cut) {
                vault::StreamRedactor stream(red);
                std::string got = stream.feed(std::string_view(text).substr(0, cut));
                got += stream.feed(std::string_view(text).substr(cut));
                got += stream.finish();
                const bool gone = got.find(form.secret) == std::string::npos;
                if (!gone) std::fprintf(stderr, "not caught, cut at %zu: %s\n", cut, form.text.c_str());
                CHECK(gone);
            }
            // An AI's own files: as they are, but for what the vault names.
            CHECK(red.scrub_known(text) == text);
            vault::StreamRedactor own(red, false);
            std::string got;
            for (const char c : text + named) got += own.feed(std::string_view(&c, 1));
            got += own.finish();
            CHECK(same(got, text + "<NAMED>", "an AI's own output"));
        }
        CHECK(red.scrub_known(named) == "<NAMED>");
    }

    vault::PqIdentity emma_id;
    {
        vault::VaultStore pre((base / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("emma", "emma", vault::Owner{"made-up-owner"}, emma_id, true, false).ok());
        CHECK(pre.accept_secret("emma", "NAMED", to_secret(named), emma_id).ok());
    }
    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    nexus::app::drivers::MockProcessHost mock_host;
    cfg.driver_process_host_override = &mock_host;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    CHECK(eng.bus().add_ai("rowan").ok && eng.bus().add_ai("emma").ok);
    std::uint64_t sid = 0;
    CHECK(eng.bus().open_session("rowan", sid, "main", "local", true).ok);

    // The bus: a message, a timer and a note on the board.
    const auto told = [&](const std::string& text, const char* what) {
        nexus::app::bus::SendRequest send;
        send.from_ai = "emma";
        send.to = "rowan";
        send.subject = "a word";
        send.body = text;
        nexus::app::bus::ScheduleRequest wake;
        wake.author_ai = "emma";
        wake.to = "rowan";
        wake.subject = "a word";
        wake.body = text;
        wake.in = "60s";
        nexus::app::bus::BoardPostRequest note;
        note.author_ai = "emma";
        note.to_ai = "rowan";
        note.text = text;
        const auto a = eng.bus().send(send).status;
        const auto b = eng.bus().schedule(wake).status;
        const auto c = eng.bus().board_post(note).status;
        if (a.ok != b.ok || b.ok != c.ok || !a.ok) {
            std::fprintf(stderr, "%s: message %d, timer %d, board %d: %s %s: %.80s\n", what, a.ok, b.ok, c.ok, a.message.c_str(),
                         b.message.c_str(), text.c_str());
        }
        return (a.ok ? 1 : 0) + (b.ok ? 1 : 0) + (c.ok ? 1 : 0);
    };
    for (const std::string& line : nexus::app::testing::plain_lines()) CHECK(told(line, "refused, though plain") == 3);
    CHECK(told("the word is " + named, "expected") == 0);
    for (const auto& form : nexus::app::testing::secret_forms()) CHECK(told("see " + form.text, "expected") == 0);
    for (const auto& form : nexus::app::testing::field_forms()) CHECK(told("see " + form.text, "expected") == 0);

    // A reply, as the person reads it and as it is kept.
    namespace drv = nexus::app::drivers;
    drv::SessionConfig scfg;
    scfg.session_id = "s-plain";
    scfg.ai_name = "emma";
    scfg.harness = drv::Harness::Mock;
    scfg.binary = "/bin/mock";
    CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
    std::uint64_t now = 1000;
    const auto reply = [&](const std::string& text) {
        std::uint64_t turn = 0;
        const std::size_t before = eng.drivers().session("s-plain")->transcript.size();
        const auto asked = eng.drivers().submit_prompt("s-plain", "go", nullptr, false);
        for (int i = 0; i < 200 && turn == 0; ++i) {
            CHECK(eng.drivers().poll_session("s-plain", 0, ++now).is_ok());
            turn = eng.drivers().session("s-plain")->open_turn;
        }
        if (!asked.is_ok() || turn == 0) {
            const auto* s = eng.drivers().session("s-plain");
            std::fprintf(stderr, "no turn: %s; queue %zu, down %d, error %s\n", asked.message().c_str(), s->queue.size(), s->driver_down,
                         s->last_error_message.c_str());
        }
        CHECK(asked.is_ok() && turn != 0);
        for (std::size_t at = 0; at < text.size(); at += 7) {
            drv::proto::Text tx;
            tx.turn = turn;
            tx.delta = text.substr(at, 7);
            mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(tx));
            CHECK(eng.drivers().poll_session("s-plain", 0, ++now).is_ok());
        }
        drv::proto::Done done;
        done.turn = turn;
        mock_host.enqueue_stdout_all(drv::proto::encode_driver_message(done));
        CHECK(eng.drivers().poll_session("s-plain", 0, ++now).is_ok());
        std::string shown;
        std::size_t n = 0;
        for (const auto& item : eng.drivers().session("s-plain")->transcript) {
            if (n++ >= before && item.kind == drv::SessionSnapshot::TranscriptItem::Kind::AiText) shown += item.text;
        }
        return shown;
    };
    CHECK(same(reply(page + "end"), page + "end", "a reply"));
    for (const auto& form : nexus::app::testing::secret_forms()) {
        const std::string shown = reply("before " + form.text + " after");
        const bool gone = shown.find(form.secret) == std::string::npos && shown.find("before ") == 0;
        if (!gone) std::fprintf(stderr, "in a reply: %s\n", form.text.c_str());
        CHECK(gone);
    }
    eng.close();
    fs::remove_all(base, ec);
}

int main() {
    test_plain_words_stay_and_secrets_go();
    test_all_seats_and_live_observer();
    test_corrupt_seat_marks_unusable_without_bricking_open();
    test_concurrent_redactor_add_and_scrub();
    test_stream_redactor_concurrent_snapshot_and_json_escaped_needles();
    test_rpc_and_mcp_exit_redaction();
    test_bus_engine_exit_redaction();
    test_driver_turn_stream_redaction();
    test_driver_env_allow_list_from_engine();
#if !defined(_WIN32)
    test_driver_env_from_real_process_env();
#endif
    test_driver_prompts_metadata_notices_and_cut_seal();
    // Parity check: vault::Redactor, edges::Redactor, and drivers' structural fallback must agree on borderline ghp_!
    {
        const std::string sample = "token=ghp_abc123XYZ end";
        vault::Redactor vr;
        const std::string v_out = vr.scrub(sample);
        CHECK(v_out.find("ghp_abc123XYZ") == std::string::npos);
        nexus::app::edges::Redactor er;
        const std::string e_out = er.redact(sample);
        CHECK(e_out.find("ghp_abc123XYZ") == std::string::npos);
    }
    test_audit_starlark_and_forge_redaction();
    std::printf("app_engine_redaction_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
