// Functional tests for PR A1 ("The engine can answer later"):
//   1. Real L6 server loop (run_unified_l6_side) over core::platform::local_pair with real worker threads:
//      - Fast synchronous RPC interleaving while an off-loop tool blocks.
//      - nexus.runtime.drain refusal naming (AI, tool, elapsed_s) while running.
//      - nexus.runtime.drain refusal with "(stopping)" while a timed-out worker is still unwinding (MERGE AFTER #4).
//      - nexus.runtime.drain flushing a just-completed reply BEFORE emitting handover (MERGE AFTER #3).
//   2. UnifiedServerEngine::close() while a real off-loop worker thread is mid-flight.
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

class FakeBusClock final : public bus::Clock {
public:
    explicit FakeBusClock(std::uint64_t initial_ms = 1000) : now_(initial_ms) {}
    std::uint64_t now_ms() const override { return now_.load(std::memory_order_acquire); }
    void set_ms(std::uint64_t ms) { now_.store(ms, std::memory_order_release); }

private:
    std::atomic<std::uint64_t> now_;
};

void write_file(const fs::path& p, std::string_view text) {
    std::ofstream out(p, std::ios::binary);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    CHECK(static_cast<bool>(out));
}

void setup_roster_dir(const std::string& dir) {
    (void)cp::remove_tree(dir);
    CHECK(cp::durable_make_directory(dir).ok());
    const fs::path cfg = fs::path(dir) / "nexus-config";
    fs::create_directories(cfg);
    write_file(cfg / "accounts.json",
               R"({"version":3,"owner":"glenn","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_file(cfg / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"emma","accounts":["fixture"],"admin":false},)"
               R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
}

void test_l6_server_loop_drain_refusal_unwind_and_flush_before_handover() {
    const std::string dir = fs::absolute("async-jobs-l6-func-state").string();
    setup_roster_dir(dir);
    FakeBusClock clock(2000);

    std::mutex latch_mu;
    std::condition_variable latch_cv;
    int workers_entered = 0;
    bool release_first_worker = false;
    bool release_stopping_unwind = false;
    bool second_worker_exited = false;
    bool release_third_worker = false;
    bool third_worker_done = false;

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.async_jobs_manual_executor = false;
    cfg.async_mcp_planner =
        [&](const broker::CallerContext& caller,
            const std::string& tool_name,
            const broker::JsonValue& args) -> std::optional<engine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            std::string action;
            args.get_string("action", action);
            engine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 10000;
            plan.work = [&, ai = caller.ai_name, action](const std::atomic<bool>& cancel_req) {
                std::unique_lock<std::mutex> lk(latch_mu);
                const int idx = ++workers_entered;
                latch_cv.notify_all();
                if (idx == 1) {
                    latch_cv.wait(lk, [&] { return release_first_worker || cancel_req.load(); });
                } else if (idx == 2) {
                    // Hold after timeout/cancel until test verifies "(stopping)" drain refusal!
                    latch_cv.wait(lk, [&] { return release_stopping_unwind; });
                    second_worker_exited = true;
                    latch_cv.notify_all();
                } else {
                    latch_cv.wait(lk, [&] { return release_third_worker; });
                    third_worker_done = true;
                    latch_cv.notify_all();
                }
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "l6-deferred-ok-" + ai + "-" + std::to_string(idx);
                r.capability = "fleet.status";
                return r;
            };
            return plan;
        };

    cp::Handle core_end, app_end;
    CHECK(cp::local_pair(core_end, app_end).ok());

    NexusAppRunOptions opts{};
    opts.struct_size = sizeof(NexusAppRunOptions);
    opts.abi_version = NEXUS_APP_ABI_VERSION;
    opts.connection_handle = app_end.get();

    int server_rc = -1;
    std::thread srv([&]() {
        server_rc = engine::run_unified_l6_side(ci::Side::server, &opts, cfg);
        app_end.reset();
    });

    ci::Session core_sess(ci::Role::core);
    ci::Hello hello{};
    CHECK(core_sess.accept_hello(core_end, hello).ok());
    // The next message but for two that come when they will: the server opens its store (before it is ready), and its greeting on
    // the channel for secrets and sign-ins (app/signin/private_link.h).
    const auto next = [&](ci::Message& out) {
        do {
            if (const auto st = core_sess.recv(core_end, out); !st.ok()) return st;
        } while (out.kind == ci::MessageKind::channel &&
                 (out.channel.name == ci::kOpeningChannel || out.channel.name == "app.pair.sync.private"));
        return cp::Status{};
    };
    ci::Message ready{};
    CHECK(next(ready).ok());
    CHECK(ready.kind == ci::MessageKind::ready);

    // 1. Open channel 55 and launch job #1.
    ci::Message open55{};
    open55.kind = ci::MessageKind::channel;
    open55.channel = {ci::ChannelOp::open, 55, "nexus.mcp", {}, {}};
    CHECK(core_sess.send(core_end, open55).ok());

    const std::string req1 =
        R"({"jsonrpc":"2.0","id":71,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})";
    ci::Message msg1{};
    msg1.kind = ci::MessageKind::channel;
    msg1.channel = {ci::ChannelOp::data, 55, "nexus.mcp", {}, {req1.begin(), req1.end()}};
    CHECK(core_sess.send(core_end, msg1).ok());

    {
        std::unique_lock<std::mutex> lk(latch_mu);
        latch_cv.wait(lk, [&] { return workers_entered == 1; });
    }

    // 2. Fast RPC on channel 56 answers immediately while job #1 blocks off-loop.
    const std::string fast_req = R"({"jsonrpc":"2.0","id":72,"method":"tools/list","params":{}})";
    ci::Message fast_msg{};
    fast_msg.kind = ci::MessageKind::channel;
    fast_msg.channel = {ci::ChannelOp::data, 56, "nexus.mcp", {}, {fast_req.begin(), fast_req.end()}};
    CHECK(core_sess.send(core_end, fast_msg).ok());

    ci::Message fast_rep{};
    CHECK(next(fast_rep).ok());
    CHECK(fast_rep.kind == ci::MessageKind::channel && fast_rep.channel.id == 56);

    // 3. Advance clock 5s -> drain is refused naming (glenn nexus_fleet 5s).
    clock.set_ms(7000);
    ci::Message drain1{};
    drain1.kind = ci::MessageKind::channel;
    drain1.channel = {ci::ChannelOp::data, 1, "nexus.runtime.drain", {}, {}};
    CHECK(core_sess.send(core_end, drain1).ok());

    ci::Message ref1{};
    CHECK(next(ref1).ok());
    CHECK(ref1.kind == ci::MessageKind::channel && ref1.channel.op == ci::ChannelOp::close);
    CHECK(ref1.channel.reason == "async jobs in flight: glenn nexus_fleet 5s");

    // Release job #1 and receive its deferred reply.
    {
        std::lock_guard<std::mutex> lk(latch_mu);
        release_first_worker = true;
    }
    latch_cv.notify_all();
    ci::Message rep1{};
    CHECK(next(rep1).ok());
    CHECK(rep1.kind == ci::MessageKind::channel && rep1.channel.id == 55);
    const std::string rep1_text(rep1.channel.payload.begin(), rep1.channel.payload.end());
    CHECK(rep1_text.find("l6-deferred-ok-glenn-1") != std::string::npos);

    // 4. MERGE AFTER #4: Job #2 times out at 10s, while worker #2 is still unwinding inside work() ->
    //    drain MUST refuse with "(stopping)" rather than hanging inside shutdown() worker.join()!
    clock.set_ms(20000);
    const std::string req2 =
        R"({"jsonrpc":"2.0","id":73,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})";
    ci::Message msg2{};
    msg2.kind = ci::MessageKind::channel;
    msg2.channel = {ci::ChannelOp::data, 55, "nexus.mcp", {}, {req2.begin(), req2.end()}};
    CHECK(core_sess.send(core_end, msg2).ok());
    {
        std::unique_lock<std::mutex> lk(latch_mu);
        latch_cv.wait(lk, [&] { return workers_entered == 2; });
    }
    // Advance clock past 10s timeout -> receive TIMEOUT reply on channel 55 while worker #2 stays in work()!
    clock.set_ms(31000);
    ci::Message rep2{};
    CHECK(next(rep2).ok());
    const std::string rep2_text(rep2.channel.payload.begin(), rep2.channel.payload.end());
    CHECK(rep2_text.find("TIMEOUT:") != std::string::npos);

    // Request drain while worker #2 is still unwinding -> refused with "(stopping)"!
    ci::Message drain_stopping{};
    drain_stopping.kind = ci::MessageKind::channel;
    drain_stopping.channel = {ci::ChannelOp::data, 1, "nexus.runtime.drain", {}, {}};
    CHECK(core_sess.send(core_end, drain_stopping).ok());

    ci::Message ref_stopping{};
    CHECK(next(ref_stopping).ok());
    CHECK(ref_stopping.kind == ci::MessageKind::channel && ref_stopping.channel.op == ci::ChannelOp::close);
    CHECK(ref_stopping.channel.reason == "async jobs in flight: glenn nexus_fleet 11s (stopping)");

    // Let worker #2 finish unwinding.
    {
        std::unique_lock<std::mutex> lk(latch_mu);
        release_stopping_unwind = true;
        latch_cv.notify_all();
        latch_cv.wait(lk, [&] { return second_worker_exited; });
    }

    // 5. MERGE AFTER #3: Launch job #3, release worker #3, and immediately send nexus.runtime.drain:
    //    Channel 55's finished reply MUST arrive BEFORE MessageKind::handover, never dropped!
    clock.set_ms(40000);
    const std::string req3 =
        R"({"jsonrpc":"2.0","id":74,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})";
    ci::Message msg3{};
    msg3.kind = ci::MessageKind::channel;
    msg3.channel = {ci::ChannelOp::data, 55, "nexus.mcp", {}, {req3.begin(), req3.end()}};
    CHECK(core_sess.send(core_end, msg3).ok());
    {
        std::unique_lock<std::mutex> lk(latch_mu);
        latch_cv.wait(lk, [&] { return workers_entered == 3; });
        release_third_worker = true;
        latch_cv.notify_all();
        latch_cv.wait(lk, [&] { return third_worker_done; });
    }

    // Retry drain until worker #3's post-work complete() + clear_worker_active() has committed:
    bool got_rep3 = false;
    bool got_handover = false;
    for (int attempt = 0; attempt < 20 && !got_handover; ++attempt) {
        ci::Message drain_final{};
        drain_final.kind = ci::MessageKind::channel;
        drain_final.channel = {ci::ChannelOp::data, 1, "nexus.runtime.drain", {}, {}};
        CHECK(core_sess.send(core_end, drain_final).ok());

        for (;;) {
            ci::Message m{};
            CHECK(next(m).ok());
            if (m.kind == ci::MessageKind::channel && m.channel.id == 55 && m.channel.op == ci::ChannelOp::data) {
                const std::string t(m.channel.payload.begin(), m.channel.payload.end());
                CHECK(t.find("l6-deferred-ok-glenn-3") != std::string::npos);
                got_rep3 = true;
                continue;
            }
            if (m.kind == ci::MessageKind::channel && m.channel.id == 1 && m.channel.op == ci::ChannelOp::close) {
                break;  // Worker #3 was still retiring; loop retries drain cleanly.
            }
            if (m.kind == ci::MessageKind::handover) {
                got_handover = true;
                break;
            }
        }
    }
    CHECK(got_rep3);
    CHECK(got_handover);

    core_end.reset();
    srv.join();
    CHECK(server_rc == 0);
    (void)cp::remove_tree(dir);
}

void test_engine_close_joins_running_real_worker_cleanly() {
    const std::string dir = fs::absolute("async-jobs-close-func-state").string();
    setup_roster_dir(dir);

    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool cancelled = false;
    bool exited = false;

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.async_jobs_manual_executor = false;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    eng.set_async_mcp_tool_planner(
        [&](const broker::CallerContext&,
            const std::string& tool_name,
            const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.work = [&](const std::atomic<bool>& cancel_req) {
                std::unique_lock<std::mutex> lk(mu);
                entered = true;
                cv.notify_all();
                cv.wait(lk, [&] { return cancelled || cancel_req.load(); });
                exited = true;
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "done";
                return r;
            };
            plan.on_cancel = [&]() {
                std::lock_guard<std::mutex> lk(mu);
                cancelled = true;
                cv.notify_all();
            };
            return plan;
        });

    const auto conn = eng.open_async_connection(1);
    std::vector<std::string> replies;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn,
        [&replies](std::string r) { replies.push_back(std::move(r)); }).empty());
    {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return entered; });
    }

    // Close engine while real worker thread is mid-flight -> cancels, joins worker, drops undelivered reply!
    eng.close();
    CHECK(cancelled);
    CHECK(exited);
    CHECK(replies.empty());
    (void)cp::remove_tree(dir);
}

}  // namespace

int main() {
    test_l6_server_loop_drain_refusal_unwind_and_flush_before_handover();
    test_engine_close_joins_running_real_worker_cleanly();
    return check::finish("app_engine_async_jobs_functional_test");
}
