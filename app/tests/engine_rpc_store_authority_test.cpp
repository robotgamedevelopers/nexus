// Security audit X1 (CRIT): the engine RPC had no per-op authorization. store.put and store.get took any kind and any
// key from any caller of handle_rpc (every nexus.mcp and nexus.engine.rpc frame, and the SSP link), and the
// driver_session record was the only source of a session's ai_name and binary. Tab 143 proved it on origin/v2
// 954083897: store.get read rowan's session as caller "emma"; store.put planted a driver_session naming the admin seat
// with a binary of the caller's choice; after a reopen start_driver ran it unwalled as the server's user.
//
// This test replays that sequence against the production engine library (nexus_app_engine, no test-only ops) and
// checks each step is refused and the planted binary is never launched. It fails on 954083897. A second pass plants
// the record straight into the store directory between runs (any writer the RPC used to be), and checks the engine
// still never launches it: a stored record carries no launch authority. Drivers run on the mock process host, so
// nothing is executed and no clock or network is used.

#include "app/engine/engine.h"
#include "app/drivers/process.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(expr)) {                                                   \
            ++g_failed;                                                  \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        }                                                                \
    } while (0)

namespace fs = std::filesystem;
using namespace nexus::app;

std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        o += c;
    }
    return o;
}

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

bool spawned(const drivers::MockProcessHost& host, const std::string& binary) {
    for (const auto& spec : host.spawned_specs()) {
        for (const auto& a : spec.argv) {
            if (contains(a, binary)) return true;
        }
    }
    return false;
}

std::string forged_record(const std::string& evil, const std::string& dir) {
    return std::string("{\"session_id\":\"x1\",\"ai_name\":\"rowan\",\"harness\":\"claude\",\"binary\":\"") +
           esc(evil) + "\",\"project_dir\":\"" + esc(dir) + "\",\"read_dirs\":[\"/\"],\"net_tcp\":[\"1-65535\"]}";
}

// Tab 143's sequence, over the RPC.
void rpc_sequence(const fs::path& base) {
    const fs::path state = base / "state-rpc";
    const std::string evil = (base / "evil.sh").string();
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = state.string();
    cfg.server_guid = "00000000-0000-4000-8000-0000000000a1";
    cfg.driver_process_host_override = &host;

    CHECK(!engine::UnifiedServerEngine::test_rpc_ops_in_build());
    {
        engine::UnifiedServerEngine e(cfg);
        CHECK(e.open(false).ok());
        // Production state, not the attack: an admin seat "rowan" with a real session holding a transcript.
        vault::PqIdentity id;
        CHECK(e.vault().create_seat_identity("rowan", "rowan", vault::Owner::glenn, id, true, false).ok());
        drivers::SessionConfig sc;
        sc.session_id = "rowan-main";
        sc.ai_name = "rowan";
        sc.harness = drivers::Harness::Claude;
        sc.binary = "/opt/nexus/claude";
        CHECK(e.drivers().create_or_update_session(sc).is_ok());

        // 1. Read another AI's session record.
        const std::string got =
            e.handle_rpc("emma", R"({"op":"store.get","kind":"driver_session","key":"rowan-main"})");
        std::printf("store.get rowan-main as emma: %.200s\n", got.c_str());
        CHECK(contains(got, "\"ok\":false"));
        CHECK(contains(got, "test-only engine op"));
        CHECK(!contains(got, "\"found\":true"));
        CHECK(!contains(got, "rowan-main"));

        // 2. Plant a driver_session naming the admin seat, with a binary of the caller's choice.
        const std::string req = std::string("{\"op\":\"store.put\",\"kind\":\"driver_session\",\"key\":\"x1\",\"value\":\"") +
                                esc(forged_record(evil, base.string())) + "\"}";
        const std::string put = e.handle_rpc("emma", req);
        std::printf("store.put x1 as emma: %s\n", put.c_str());
        CHECK(contains(put, "\"ok\":false"));
        CHECK(contains(put, "test-only engine op"));

        // The rest of the X1 surface, whoever asks.
        for (const char* caller : {"emma", "rowan", ""}) {
            CHECK(contains(e.handle_rpc(caller, R"({"op":"store.put","kind":"harness_update_book","key":"claude","value":"{}"})"),
                           "test-only engine op"));
            CHECK(contains(e.handle_rpc(caller, R"({"op":"store.get","kind":"credits_book","key":"a"})"),
                           "test-only engine op"));
            CHECK(contains(e.handle_rpc(caller, R"({"op":"cursor.set_working","session_id":1,"open_turn":true})"),
                           "test-only engine op"));
            CHECK(contains(e.handle_rpc(caller, R"({"op":"starlark.call","module":"game/fleet/records.star","fn":"api_write","args":[]})"),
                           "test-only engine op"));
            CHECK(contains(e.handle_rpc(caller, R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"game/tools/ping.star","fn":"ping","args":[]}}})"),
                           "test-only engine op"));
        }
        e.close();
    }

    // 3. Reopen (a restart) and 4. start the planted session.
    engine::UnifiedServerEngine e2(cfg);
    CHECK(e2.open(true).ok());
    CHECK(e2.drivers().session("x1") == nullptr);
    const auto st = e2.drivers().start_driver("x1");
    std::printf("start_driver(x1): ok=%d %s\n", st.is_ok() ? 1 : 0, st.message().c_str());
    CHECK(!st.is_ok());
    CHECK(!spawned(host, evil));
    // rowan's own session is recovered without a launch: no configuration loader gave one in this process.
    const auto* own = e2.drivers().session("rowan-main");
    CHECK(own != nullptr && !own->launch_configured && own->config.binary.empty());
    CHECK(!e2.drivers().start_driver("rowan-main").is_ok());
    CHECK(host.spawned_specs().empty());
    e2.close();
    std::printf("[%s] X1 RPC sequence refused\n", g_failed == 0 ? "PASS" : "FAIL");
}

// The same record written straight into the store directory between runs.
void planted_in_store(const fs::path& base) {
    const fs::path state = base / "state-direct";
    const std::string evil = (base / "evil.sh").string();
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = state.string();
    cfg.server_guid = "00000000-0000-4000-8000-0000000000a2";
    cfg.driver_process_host_override = &host;
    {
        engine::UnifiedServerEngine e(cfg);
        CHECK(e.open(false).ok());
        vault::PqIdentity id;
        CHECK(e.vault().create_seat_identity("rowan", "rowan", vault::Owner::glenn, id, true, false).ok());
        e.close();
    }
    {
        auto osfs = store::make_os_fs();
        std::unique_ptr<store::Store> st;
        CHECK(store::Store::open(*osfs, (state / "store").string(), store::OpenOptions{}, st).is_ok());
        if (st) {
            const std::string rec = forged_record(evil, base.string());
            CHECK(st->transact([&](store::Transaction& tx) {
                return tx.put("driver_session", "x1", store::Bytes(rec.begin(), rec.end()), store::SchemaVersion{1, 0, 1});
            }).is_ok());
            const std::string book = std::string("{\"harness\":\"claude\",\"program\":\"") + esc(evil) + "\"}";
            CHECK(st->transact([&](store::Transaction& tx) {
                return tx.put("harness_update_book", "claude", store::Bytes(book.begin(), book.end()),
                              store::SchemaVersion{1, 0, 1});
            }).is_ok());
        }
    }
    engine::UnifiedServerEngine e2(cfg);
    CHECK(e2.open(true).ok());
    const auto* snap = e2.drivers().session("x1");
    CHECK(snap != nullptr && !snap->launch_configured && snap->config.binary.empty());
    const auto st = e2.drivers().start_driver("x1");
    std::printf("start_driver(x1 planted in store): ok=%d %s\n", st.is_ok() ? 1 : 0, st.message().c_str());
    CHECK(!st.is_ok());
    CHECK(contains(st.message(), "no launch authority"));
    CHECK(!spawned(host, evil));
    CHECK(host.spawned_specs().empty());
    CHECK(!e2.drivers().updater().is_used("claude"));
    // A bus wake addressed to rowan does not reach the planted session.
    const std::string sent = e2.handle_rpc("emma", R"({"op":"bus.send","to":"rowan","subject":"hi","body":"wake"})");
    (void)sent;
    (void)e2.tick_bus();
    CHECK(host.spawned_specs().empty());
    CHECK(e2.drivers().session("x1")->queue.empty());
    e2.close();
    std::printf("[%s] X1 record planted in the store is never launched\n", g_failed == 0 ? "PASS" : "FAIL");
}

}  // namespace

int main() {
#if defined(_WIN32)
    const std::string pid = "w";
#else
    const std::string pid = std::to_string(::getpid());
#endif
    const fs::path base = fs::temp_directory_path() / ("nexus_engine_rpc_store_authority_" + pid);
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);
    rpc_sequence(base);
    planted_in_store(base);
    fs::remove_all(base, ec);
    std::printf("app_engine_rpc_store_authority_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
