#include "engine/engine.h"
#include "engine/jobs_store.h"
#include <limits>

#include <cstdio>
#include <filesystem>
#include <string>
#if !defined(_WIN32)
#include <unistd.h>
#endif

int main() {
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "nexus_h20_corrupt_session_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = tmp.string();
    cfg.server_guid = "00000000-0000-4000-8000-000000000020";

    const std::string planted_secret = "sk-ant-api03-fictional-test-secret-0123456789abcdefghij";
    const std::string corrupt_key = "s-corrupt:" + planted_secret;

    // Seed 1 healthy session ("s-good") and 1 corrupt session whose key embeds a planted secret.
    {
        nexus::app::engine::UnifiedServerEngine seed(cfg);
        if (const auto st = seed.open(false); !st.ok()) {
            std::fprintf(stderr, "seed open failed: %s\n", st.what.c_str());
            return 1;
        }
        nexus::app::drivers::SessionConfig sc;
        sc.session_id = "s-good";
        sc.ai_name = "emma";
        sc.harness = nexus::app::drivers::Harness::Mock;
        sc.memory_dir = tmp.string();
        if (const auto cs = seed.drivers().create_or_update_session(sc); !cs.is_ok()) {
            std::fprintf(stderr, "create_or_update_session failed: %s\n", cs.message().c_str());
            return 2;
        }
        const std::string bad = "{{{not json " + planted_secret;
        const auto ps = seed.store().transact([&](nexus::app::store::Transaction& tx) {
            return tx.put(std::string(nexus::app::drivers::DriverSessionManager::kSessionKind), corrupt_key,
                          nexus::app::store::Bytes(bad.begin(), bad.end()),
                          nexus::app::store::SchemaVersion{1, 0, 1});
        });
        if (!ps.is_ok()) {
            std::fprintf(stderr, "plant corrupt session failed: %s\n", ps.message().c_str());
            return 3;
        }
        seed.close();
    }

    // Reopen while capturing stderr to verify redaction across stderr, jobs_audit_sink, and engine.status.
    std::string captured_stderr;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
#if !defined(_WIN32)
    int pipefd[2] = {-1, -1};
    if (::pipe(pipefd) != 0) {
        std::fprintf(stderr, "pipe failed\n");
        return 10;
    }
    std::fflush(stderr);
    const int saved_stderr = ::dup(STDERR_FILENO);
    ::dup2(pipefd[1], STDERR_FILENO);
    ::close(pipefd[1]);
#endif
    const auto open_st = eng.open(false);
#if !defined(_WIN32)
    std::fflush(stderr);
    ::dup2(saved_stderr, STDERR_FILENO);
    ::close(saved_stderr);
    char buf[512];
    for (;;) {
        const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
        if (n <= 0) break;
        captured_stderr.append(buf, static_cast<std::size_t>(n));
    }
    ::close(pipefd[0]);
#endif

    if (!open_st.ok()) {
        std::fprintf(stderr, "H20 FAIL: engine open bricked by corrupt session: %s\n", open_st.what.c_str());
        return 4;
    }
    if (eng.drivers().session("s-good") == nullptr) {
        std::fprintf(stderr, "H20 FAIL: healthy session s-good not recovered\n");
        return 5;
    }
    if (eng.drivers().session(corrupt_key) != nullptr) {
        std::fprintf(stderr, "H20 FAIL: corrupt session should not be active\n");
        return 6;
    }

    // 1. Redaction check on captured stderr
    if (captured_stderr.find(planted_secret) != std::string::npos) {
        std::fprintf(stderr, "H20 REDACTION FAIL: raw secret leaked to stderr: %s\n", captured_stderr.c_str());
        return 7;
    }
    // 2. Redaction check on jobs_audit_sink
    if (eng.jobs_audit_sink() == nullptr) {
        std::fprintf(stderr, "H20 FAIL: jobs_audit_sink is null\n");
        return 8;
    }
    bool saw_quarantine_audit = false;
    for (const auto& rec : eng.jobs_audit_sink()->all()) {
        if (rec.outcome == "quarantined") saw_quarantine_audit = true;
        if (rec.subject.find(planted_secret) != std::string::npos ||
            rec.detail.find(planted_secret) != std::string::npos) {
            std::fprintf(stderr, "H20 REDACTION FAIL: raw secret leaked to audit sink: subject=%s detail=%s\n",
                         rec.subject.c_str(), rec.detail.c_str());
            return 9;
        }
    }
    if (!saw_quarantine_audit) {
        std::fprintf(stderr, "H20 FAIL: expected quarantined audit record\n");
        return 11;
    }
    // 3. Redaction check on engine.status & starlark.status
    const std::string status = eng.handle_rpc("emma", "{\"op\":\"engine.status\"}");
    if (status.find("\"corrupt_sessions_count\":1") == std::string::npos) {
        std::fprintf(stderr, "H20 FAIL: engine.status missing corrupt_sessions_count: %s\n", status.c_str());
        return 12;
    }
    if (status.find(planted_secret) != std::string::npos) {
        std::fprintf(stderr, "H20 REDACTION FAIL: raw secret leaked to engine.status: %s\n", status.c_str());
        return 13;
    }
    const std::string star_status = eng.handle_rpc("emma", "{\"op\":\"starlark.status\"}");
    if (star_status.find(planted_secret) != std::string::npos) {
        std::fprintf(stderr, "H20 REDACTION FAIL: raw secret leaked to starlark.status: %s\n", star_status.c_str());
        return 14;
    }

    // 4. Atomic quarantine: corrupt_key moved out of driver_session into driver_session_quarantined,
    //    and writing a healthy session with the same id does not clobber the quarantined copy across reopen.
    if (eng.store().get(std::string(nexus::app::drivers::DriverSessionManager::kSessionKind), corrupt_key).has_value()) {
        std::fprintf(stderr, "H20 QUARANTINE FAIL: corrupt record still present in driver_session\n");
        return 15;
    }
    if (eng.store().list("driver_session_quarantined").size() != 1) {
        std::fprintf(stderr, "H20 QUARANTINE FAIL: expected 1 record in driver_session_quarantined\n");
        return 16;
    }
    {
        nexus::app::drivers::SessionConfig fresh;
        fresh.session_id = corrupt_key;
        fresh.ai_name = "emma";
        fresh.harness = nexus::app::drivers::Harness::Mock;
        fresh.memory_dir = tmp.string();
        if (const auto cs = eng.drivers().create_or_update_session(fresh); !cs.is_ok()) {
            std::fprintf(stderr, "recreate healthy session failed: %s\n", cs.message().c_str());
            return 17;
        }
    }
    eng.close();

    nexus::app::engine::UnifiedServerEngine eng2(cfg);
    if (const auto st2 = eng2.open(false); !st2.ok()) {
        std::fprintf(stderr, "reopen after same-id healthy session failed: %s\n", st2.what.c_str());
        return 18;
    }
    if (eng2.drivers().session(corrupt_key) == nullptr) {
        std::fprintf(stderr, "H20 FAIL: healthy replacement session not loaded on reopen\n");
        return 19;
    }
    const std::string status2 = eng2.handle_rpc("emma", "{\"op\":\"engine.status\"}");
    if (status2.find("\"corrupt_sessions_count\":1") == std::string::npos ||
        status2.find(planted_secret) != std::string::npos) {
        std::fprintf(stderr, "H20 FAIL: quarantined record lost or unredacted on reopen: %s\n", status2.c_str());
        return 20;
    }
    // 5. Status listing cap: 25 quarantined records -> corrupt_sessions_count == 25,
    //    and corrupt_sessions lists at most the 20 newest entries (newest first).
    {
        // Clear existing 1 quarantined record and seed 25 deterministic ones with timestamps 1001..1025.
        const auto existing = eng2.store().list("driver_session_quarantined");
        if (!eng2.store().transact([&](nexus::app::store::Transaction& tx) {
                for (const auto& rec : existing) {
                    auto es = tx.erase("driver_session_quarantined", rec.key);
                    if (!es.is_ok()) return es;
                }
                for (int i = 1; i <= 25; ++i) {
                    char kbuf[32];
                    std::snprintf(kbuf, sizeof(kbuf), "bad-cap-%02d", i);
                    const std::uint64_t ts = 1000ULL + static_cast<std::uint64_t>(i);
                    const std::string qkey = std::string(kbuf) + "@" + std::to_string(ts) + "#1";
                    const std::string qjson = std::string("{\"orig_key\":\"") + kbuf +
                                              "\",\"error\":\"corrupt json\",\"quarantined_at_ms\":" +
                                              std::to_string(ts) + ",\"raw_hex\":\"7b\"}";
                    auto ps = tx.put("driver_session_quarantined", qkey,
                                     nexus::app::store::Bytes(qjson.begin(), qjson.end()),
                                     nexus::app::store::SchemaVersion{1, 0, 1});
                    if (!ps.is_ok()) return ps;
                }
                return nexus::app::store::Status::ok();
            }).is_ok()) {
            std::fprintf(stderr, "H20 CAP FAIL: seeding 25 quarantined records failed\n");
            return 22;
        }
    }
    eng2.close();
    {
        nexus::app::engine::UnifiedServerEngine eng3(cfg);
        if (const auto st3 = eng3.open(false); !st3.ok()) {
            std::fprintf(stderr, "H20 CAP FAIL: reopen with 25 quarantined records failed: %s\n", st3.what.c_str());
            return 23;
        }
        for (const char* op : {"engine.status", "starlark.status"}) {
            const std::string resp = eng3.handle_rpc("emma", std::string("{\"op\":\"") + op + "\"}");
            if (resp.find("\"corrupt_sessions_count\":25") == std::string::npos) {
                std::fprintf(stderr, "H20 CAP FAIL (%s): expected corrupt_sessions_count=25: %s\n", op, resp.c_str());
                return 24;
            }
            // Count listed entries by counting "quarantined_key" occurrences inside corrupt_sessions.
            std::size_t listed = 0;
            std::size_t pos = 0;
            while ((pos = resp.find("\"quarantined_key\":", pos)) != std::string::npos) {
                ++listed;
                pos += 18;
            }
            if (listed != 20) {
                std::fprintf(stderr, "H20 CAP FAIL (%s): expected 20 listed entries, got %zu\n", op, listed);
                return 25;
            }
            // Newest 20 (bad-cap-25..bad-cap-06) must be present; oldest 5 (bad-cap-01..bad-cap-05) omitted.
            if (resp.find("\"bad-cap-25\"") == std::string::npos ||
                resp.find("\"bad-cap-06\"") == std::string::npos ||
                resp.find("\"bad-cap-05\"") != std::string::npos ||
                resp.find("\"bad-cap-01\"") != std::string::npos) {
                std::fprintf(stderr, "H20 CAP FAIL (%s): newest-20 selection mismatch: %s\n", op, resp.c_str());
                return 26;
            }
        }
        eng3.close();
    }
    // Hardening regression test: A2ReserveStore / A2JobStore extreme JSON inputs must not UB or wrap.
    {
        nexus::app::engine::EngineConfig hcfg;
        hcfg.state_dir = (tmp / "hardening_state").string();
        nexus::app::engine::UnifiedServerEngine heng(hcfg);
        if (!heng.open(false).ok()) {
            std::fprintf(stderr, "HARDENING FAIL: heng.open failed\n");
            return 30;
        }
        const auto put_raw = heng.store().transact([&](nexus::app::store::Transaction& tx) {
            const std::string rjson = R"({"capacity":4294967296,"leases":[{"owner":"emma","slots":4294967296}]})";
            auto s1 = tx.put("jobs_reserve", "state", nexus::app::store::Bytes(rjson.begin(), rjson.end()));
            if (!s1.is_ok()) return s1;
            const std::string jjson = R"({"id":18446744073709551615,"pid":1e30,"state":1})";
            return tx.put("jobs_record", "j/max", nexus::app::store::Bytes(jjson.begin(), jjson.end()));
        });
        if (!put_raw.is_ok()) {
            std::fprintf(stderr, "HARDENING FAIL: seed store failed\n");
            return 31;
        }
        nexus::app::engine::A2ReserveStore rstore(heng.store());
        int cap = 0;
        std::vector<nexus::app::jobs::ReserveLease> leases;
        if (!rstore.load(cap, leases).ok() || cap != std::numeric_limits<int>::max() ||
            leases.size() != 1u || leases[0].slots != std::numeric_limits<int>::max()) {
            std::fprintf(stderr, "HARDENING FAIL: capacity/slots clamping mismatch (cap=%d)\n", cap);
            return 32;
        }
        nexus::app::engine::A2JobStore jstore(heng.store());
        std::uint64_t next_id = 0;
        std::vector<nexus::app::jobs::JobRecord> jrecs;
        if (!jstore.load(next_id, jrecs).ok() || next_id == 0) {
            std::fprintf(stderr, "HARDENING FAIL: A2JobStore next_id wrapped to 0\n");
            return 33;
        }
        heng.close();
    }
    fs::remove_all(tmp, ec);
    std::printf("PASS app_engine_corrupt_session_test\n");
    return 0;
}
