// Deterministic unit tests for PR A1 ("The engine can answer later"):
//   1. Deferred MCP reply via handle_rpc_async & handle_driver_rpc_async, on_submitted(job_id),
//      fast synchronous RPC interleaving, and worker exception -> ERROR reply (never CANCELLED).
//   2. child_batch_wait deferred reply, connection-close, timeoutSeconds, AI stop (0 leaked slots),
//      submit refusal -> 1 named REFUSED reply, and wait hook returning false -> 1 REFUSED reply (MERGE AFTER #1).
//   3. Connection-ID reuse protection, AI stop isolation, deadline race, worker_active "(stopping)"
//      drain refusal, and pending-completion drain refusal (MERGE AFTER #3 & #4).
//   4. /stop and /restart slash commands via dispatch_window_prompts, including failed /restart
//      still stopping the AI's running async jobs (MERGE AFTER #6).
//   5. SSP deferred outbox framing, channel close, and peer restart cleanup.
// Zero real time, zero real threads, zero real network sockets, and zero OS child processes.
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace sync_layer = nexus::app::sync;
namespace vault = nexus::app::vault;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

class FakeBusClock final : public bus::Clock {
public:
    explicit FakeBusClock(std::uint64_t initial_ms = 1000) : now_(initial_ms) {}
    std::uint64_t now_ms() const override { return now_.load(std::memory_order_acquire); }
    void set_ms(std::uint64_t ms) { now_.store(ms, std::memory_order_release); }
    void advance_ms(std::uint64_t delta) { now_.fetch_add(delta, std::memory_order_acq_rel); }

private:
    std::atomic<std::uint64_t> now_;
};

class FailableMockProcessHost final : public drivers::ProcessHost {
public:
    bool fail_spawn = false;
    drivers::MockProcessHost inner;

    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        if (fail_spawn) return drivers::Status::failed("simulated driver spawn failure");
        return inner.spawn(spec, preserve_fds, out);
    }
    drivers::Status adopt(const drivers::HandoverProcessState& state,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        return inner.adopt(state, out);
    }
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

void test_deferred_mcp_interleaving_on_submitted_and_worker_throw() {
    const std::string dir = "async-jobs-mcp-state";
    setup_roster_dir(dir);
    FakeBusClock clock(1000);

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    int cancel_calls = 0;
    bool throw_mode = false;
    std::uint64_t submitted_jid = 0;
    eng.set_async_mcp_tool_planner(
        [&](const broker::CallerContext& caller,
            const std::string& tool_name,
            const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 60000;
            plan.work = [ai = caller.ai_name, throw_now = throw_mode](const std::atomic<bool>&) {
                if (throw_now) throw std::runtime_error("simulated tool crash");
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "fleet-async-ok-for-" + ai;
                r.capability = "fleet.status";
                return r;
            };
            plan.on_cancel = [&cancel_calls]() { ++cancel_calls; };
            plan.on_submitted = [&submitted_jid](std::uint64_t jid) { submitted_jid = jid; };
            return plan;
        });

    std::string emma_cred;
    CHECK(eng.issue_driver_credential("emma", emma_cred).ok());
    const auto conn1 = eng.open_async_connection(101);

    std::vector<std::string> deferred_replies;
    const std::string immediate = eng.handle_driver_rpc_async(
        emma_cred,
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn1,
        [&deferred_replies](std::string resp) { deferred_replies.push_back(std::move(resp)); });

    CHECK(immediate.empty());
    CHECK(submitted_jid == 1);
    CHECK(deferred_replies.empty());
    CHECK(eng.running_async_job_count() == 1);

    // Fast synchronous RPCs continue answering immediately while the async job is in flight!
    const std::string fast_list = eng.handle_driver_rpc(
        emma_cred, R"({"jsonrpc":"2.0","id":12,"method":"tools/list","params":{}})");
    CHECK(fast_list.find("\"tools\"") != std::string::npos);

    const std::string fast_bus = eng.handle_driver_rpc(
        emma_cred,
        R"({"jsonrpc":"2.0","id":13,"method":"tools/call","params":{"name":"nexus_bus_status","arguments":{"action":"pending"}}})");
    CHECK(fast_bus.find("\"id\":13") != std::string::npos);

    clock.set_ms(43000);
    CHECK(eng.async_drain_refusal() == "async jobs in flight: emma nexus_fleet 42s");

    // Step off-loop manual worker; while completion sits in queue, drain STILL refuses!
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(deferred_replies.empty());
    CHECK(eng.has_pending_async_completions());
    CHECK(eng.async_drain_refusal() == "async completions pending flush: 1");

    CHECK(eng.drain_async_completions() == 1);
    CHECK(deferred_replies.size() == 1);
    CHECK(deferred_replies[0].find("fleet-async-ok-for-emma") != std::string::npos);
    CHECK(deferred_replies[0].find("\"id\":11") != std::string::npos);
    CHECK(cancel_calls == 0);
    CHECK(eng.running_async_job_count() == 0);
    CHECK(eng.async_drain_refusal().empty());

    // Worker throwing exception reports ERROR (never CANCELLED) and invokes on_cancel cleanup once!
    throw_mode = true;
    submitted_jid = 0;
    CHECK(eng.handle_driver_rpc_async(
        emma_cred,
        R"({"jsonrpc":"2.0","id":14,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn1,
        [&deferred_replies](std::string resp) { deferred_replies.push_back(std::move(resp)); }).empty());
    CHECK(submitted_jid == 2);
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(cancel_calls == 1);
    CHECK(eng.drain_async_completions() == 1);
    CHECK(deferred_replies.size() == 2);
    CHECK(deferred_replies[1].find("ERROR: async tool 'nexus_fleet' threw exception: simulated tool crash") != std::string::npos);
    CHECK(deferred_replies[1].find("CANCELLED") == std::string::npos);

    eng.close();
    (void)cp::remove_tree(dir);
}

void test_child_batch_wait_lifecycle_and_single_reply_refusals() {
    const std::string dir = "async-jobs-batch-state";
    setup_roster_dir(dir);
    FakeBusClock clock(5000);

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    std::uint64_t captured_job_id = 0;
    int batch_cancels = 0;
    bool accept_wait_hook = true;
    bool complete_then_false_hook = false;
    eng.set_child_batch_hooks({
        [](const broker::CallerContext& c) { return c.ai_name == "emma"; },
        [](const broker::CallerContext&, const broker::JsonValue&) -> std::optional<broker::BrokerInfraResult> {
            return std::nullopt;
        },
        [&](const broker::CallerContext&, const broker::JsonValue&,
            std::uint64_t jid, engine::AsyncJobSpec::CancelFn& cancel_out) {
            if (complete_then_false_hook) {
                broker::BrokerInfraResult fast_done;
                fast_done.ok = true;
                fast_done.text = "completed-inside-hook";
                fast_done.capability = "child_batch.wait";
                CHECK(eng.complete_child_batch_wait(jid, fast_done));
                return false;
            }
            if (!accept_wait_hook) return false;
            captured_job_id = jid;
            cancel_out = [&batch_cancels]() { ++batch_cancels; };
            return true;
        }});
    CHECK(eng.open().ok());

    const auto conn = eng.open_async_connection(202);
    std::vector<std::string> replies;

    // 1. Normal wait + complete_child_batch_wait
    const std::string imm = eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":21,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})",
        conn,
        [&replies](std::string r) { replies.push_back(std::move(r)); });
    CHECK(imm.empty());
    CHECK(captured_job_id > 0);
    CHECK(eng.pending_batch_wait_count() == 1);
    clock.advance_ms(7000);
    CHECK(eng.async_drain_refusal() == "async jobs in flight: emma nexus_child_batch 7s");

    broker::BrokerInfraResult batch_done;
    batch_done.ok = true;
    batch_done.text = "batch-children-complete";
    batch_done.capability = "child_batch.wait";
    CHECK(eng.complete_child_batch_wait(captured_job_id, batch_done));
    CHECK(eng.pending_batch_wait_count() == 0);
    CHECK(eng.drain_async_completions() == 1);
    CHECK(replies.size() == 1);
    CHECK(replies[0].find("batch-children-complete") != std::string::npos);
    CHECK(batch_cancels == 0);

    // 2. Connection close while waiting -> 0 replies, 0 leaked slots
    captured_job_id = 0;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":22,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})",
        conn,
        [&replies](std::string r) { replies.push_back(std::move(r)); }).empty());
    const std::uint64_t j2 = captured_job_id;
    CHECK(j2 > 0 && eng.pending_batch_wait_count() == 1);
    eng.on_async_connection_closed(202);
    CHECK(eng.pending_batch_wait_count() == 0);
    CHECK(batch_cancels == 1);
    CHECK(!eng.complete_child_batch_wait(j2, batch_done));
    CHECK(eng.drain_async_completions() == 0);
    CHECK(replies.size() == 1);

    // 3. timeoutSeconds deadline -> erases pending slot without complete_child_batch_wait
    const auto conn3 = eng.open_async_connection(203);
    captured_job_id = 0;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":23,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait","timeoutSeconds":5}}})",
        conn3,
        [&replies](std::string r) { replies.push_back(std::move(r)); }).empty());
    CHECK(captured_job_id > 0 && eng.pending_batch_wait_count() == 1);
    clock.advance_ms(5000 + engine::UnifiedServerEngine::kBatchWaitMarginMs - 1);
    CHECK(eng.check_async_deadlines() == 0);  // the runner's own answer, at 5 seconds, comes first
    clock.advance_ms(1);
    CHECK(eng.check_async_deadlines() == 1);
    CHECK(eng.pending_batch_wait_count() == 0);
    CHECK(batch_cancels == 2);
    CHECK(eng.drain_async_completions() == 1);
    CHECK(replies.size() == 2);
    CHECK(replies[1].find("TIMEOUT: child batch wait exceeded deadline") != std::string::npos);

    // 3b. A wait that names no time, or one no clock reaches: the first ends after the default, the second is taken as it is.
    captured_job_id = 0;
    std::string untimed;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":231,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})",
        conn3, [&untimed](std::string r) { untimed = std::move(r); }).empty());
    const auto conn_long = eng.open_async_connection(204);
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":232,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait","timeoutSeconds":1e300}}})",
        conn_long, [](std::string) {}).empty());
    CHECK(eng.pending_batch_wait_count() == 2);
    clock.advance_ms(30000 + engine::UnifiedServerEngine::kBatchWaitMarginMs);
    CHECK(eng.check_async_deadlines() == 1);
    CHECK(eng.drain_async_completions() == 1);
    CHECK(untimed.find("TIMEOUT: child batch wait exceeded deadline") != std::string::npos);
    CHECK(eng.pending_batch_wait_count() == 1);
    eng.on_async_connection_closed(204);
    CHECK(eng.pending_batch_wait_count() == 0);
    batch_cancels = 2;

    // 4. AI seat stop -> erases pending slot AND subsequent submit while stopped gives 1 named REFUSED reply
    //    (MERGE AFTER #1: never "unknown tool: nexus_child_batch"!)
    captured_job_id = 0;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":24,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})",
        conn3,
        [&replies](std::string r) { replies.push_back(std::move(r)); }).empty());
    CHECK(eng.pending_batch_wait_count() == 1);
    eng.stop_ai_async_jobs("emma");
    CHECK(eng.pending_batch_wait_count() == 0);
    CHECK(batch_cancels == 3);
    CHECK(eng.drain_async_completions() == 1);
    CHECK(replies.size() == 3);
    CHECK(replies[2].find("STOPPED: AI seat was stopped") != std::string::npos);

    // Submit refusal while stopped: returns empty immediate string, delivers EXACTLY ONE named refusal reply!
    std::vector<std::string> submit_refused_replies;
    const std::string imm_refused = eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":25,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})",
        conn3,
        [&submit_refused_replies](std::string r) { submit_refused_replies.push_back(std::move(r)); });
    CHECK(imm_refused.empty());
    CHECK(eng.drain_async_completions() == 0);
    CHECK(submit_refused_replies.size() == 1);
    CHECK(submit_refused_replies[0].find("REFUSED: async job submit: AI seat 'emma' is stopped") != std::string::npos);
    CHECK(submit_refused_replies[0].find("unknown tool") == std::string::npos);
    eng.resume_ai_async_jobs("emma");

    // 5. MERGE AFTER #1: child_batch_hooks_.wait returning false sends EXACTLY ONE REFUSED reply
    //    (abort_without_reply prevents a second "CANCELLED" reply and returns true so McpServer never says "unknown tool")!
    accept_wait_hook = false;
    std::vector<std::string> hook_rejected_replies;
    const std::string imm_hook_false = eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":26,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})",
        conn3,
        [&hook_rejected_replies](std::string r) { hook_rejected_replies.push_back(std::move(r)); });
    CHECK(imm_hook_false.empty());
    CHECK(eng.pending_batch_wait_count() == 0);
    CHECK(eng.running_async_job_count() == 0);
    CHECK(eng.drain_async_completions() == 0);
    CHECK(hook_rejected_replies.size() == 1);
    CHECK(hook_rejected_replies[0].find("REFUSED: child batch wait rejected") != std::string::npos);
    CHECK(hook_rejected_replies[0].find("unknown tool") == std::string::npos);
    CHECK(hook_rejected_replies[0].find("CANCELLED") == std::string::npos);

    // If wait hook completes the job and STILL returns false, abort_without_reply returns false so no second
    // REFUSED reply is emitted!
    complete_then_false_hook = true;
    std::vector<std::string> complete_false_replies;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":27,"method":"tools/call","params":{"name":"nexus_child_batch","arguments":{"action":"wait"}}})",
        conn3,
        [&complete_false_replies](std::string r) { complete_false_replies.push_back(std::move(r)); }).empty());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(complete_false_replies.size() == 1);
    CHECK(complete_false_replies[0].find("completed-inside-hook") != std::string::npos);
    CHECK(complete_false_replies[0].find("REFUSED") == std::string::npos);

    eng.close();
    CHECK(eng.shared_async_jobs() != nullptr);
    CHECK(eng.async_jobs().running_job_count() == 0);
    (void)cp::remove_tree(dir);
}

void test_connection_id_reuse_and_ai_stop_and_deadline_unwind() {
    const std::string dir = "async-jobs-races-state";
    setup_roster_dir(dir);
    FakeBusClock clock(10000);

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    int emma_kills = 0;
    int rowan_kills = 0;
    std::uint64_t last_jid = 0;
    eng.set_async_mcp_tool_planner(
        [&](const broker::CallerContext& caller,
            const std::string& tool_name,
            const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 15000;
            plan.work = [ai = caller.ai_name](const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "work-from-" + ai;
                r.capability = "fleet.status";
                return r;
            };
            plan.on_cancel = [&, ai = caller.ai_name]() {
                if (ai == "emma") ++emma_kills;
                else ++rowan_kills;
            };
            plan.on_submitted = [&last_jid](std::uint64_t jid) { last_jid = jid; };
            return plan;
        });

    // 1. Connection ID reuse: (conn 7, gen 1) finishes worker before close+reopen -> gen 1 reply dropped!
    const auto gen1 = eng.open_async_connection(7);
    std::vector<std::string> gen1_replies, gen2_replies;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":31,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        gen1,
        [&gen1_replies](std::string r) { gen1_replies.push_back(std::move(r)); }).empty());
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.has_pending_async_completions());
    eng.on_async_connection_closed(7);
    const auto gen2 = eng.open_async_connection(7);
    CHECK(gen2.connection_id == 7 && gen2.generation > gen1.generation);
    CHECK(eng.drain_async_completions() == 0);
    CHECK(gen1_replies.empty());

    std::vector<std::string> stale_submit_replies;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":32,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        gen1,
        [&stale_submit_replies](std::string r) { stale_submit_replies.push_back(std::move(r)); }).empty());
    CHECK(stale_submit_replies.size() == 1 && stale_submit_replies[0].find("REFUSED:") != std::string::npos);

    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":33,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        gen2,
        [&gen2_replies](std::string r) { gen2_replies.push_back(std::move(r)); }).empty());
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(gen2_replies.size() == 1 && gen2_replies[0].find("\"id\":33") != std::string::npos);

    // 2. "Stopped is stopped": stop("emma") kills emma's job while rowan's keeps running!
    const auto conn_emma = eng.open_async_connection(8);
    const auto conn_rowan = eng.open_async_connection(9);
    std::vector<std::string> emma_stop_replies, rowan_ok_replies;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":41,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn_emma,
        [&emma_stop_replies](std::string r) { emma_stop_replies.push_back(std::move(r)); }).empty());
    const std::uint64_t j_emma_stop = last_jid;
    CHECK(eng.handle_rpc_async(
        "rowan",
        R"({"jsonrpc":"2.0","id":42,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn_rowan,
        [&rowan_ok_replies](std::string r) { rowan_ok_replies.push_back(std::move(r)); }).empty());
    CHECK(eng.running_async_job_count() == 2);

    eng.stop_ai_async_jobs("emma");
    CHECK(emma_kills == 1 && rowan_kills == 0);
    CHECK(eng.drain_async_completions() == 1);
    CHECK(emma_stop_replies.size() == 1 && emma_stop_replies[0].find("STOPPED:") != std::string::npos);
    CHECK(eng.async_jobs().finish_manual_worker(j_emma_stop));
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(rowan_ok_replies.size() == 1 && rowan_ok_replies[0].find("work-from-rowan") != std::string::npos);
    eng.resume_ai_async_jobs("emma");

    // 3. Deadline expiry while worker is still unwinding -> drain refuses with "(stopping)" until worker exits!
    emma_kills = 0;
    std::vector<std::string> race_replies;
    CHECK(eng.handle_rpc_async(
        "emma",
        R"({"jsonrpc":"2.0","id":51,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn_emma,
        [&race_replies](std::string r) { race_replies.push_back(std::move(r)); }).empty());
    const std::uint64_t j_race = last_jid;
    clock.advance_ms(15000);
    CHECK(eng.check_async_deadlines() == 1);
    CHECK(emma_kills == 1);
    CHECK(eng.drain_async_completions() == 1);
    CHECK(race_replies.size() == 1 && race_replies[0].find("TIMEOUT:") != std::string::npos);
    CHECK(eng.async_drain_refusal() == "async jobs in flight: emma nexus_fleet 15s (stopping)");
    CHECK(eng.async_jobs().finish_manual_worker(j_race));
    CHECK(eng.drain_async_completions() == 0);
    CHECK(race_replies.size() == 1);
    CHECK(eng.async_drain_refusal().empty());

    eng.close();
    (void)cp::remove_tree(dir);
}

void test_slash_stop_and_failed_restart_cancel_async_jobs() {
    // MERGE AFTER #6: /stop and /restart (EVEN when restart_driver fails after stop_by_person!)
    // MUST stop the AI's running async jobs immediately.
    const std::string dir = fs::absolute("async-jobs-slash-state").string();
    setup_roster_dir(dir);
    FakeBusClock clock(2000);
    sync_layer::MemoryChannelPair link;
    FailableMockProcessHost host;

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;
    cfg.allow_window_prompt = [](const std::string& sid, const std::string& ai) {
        return sid == "42" && ai == "rowan";
    };

    engine::UnifiedServerEngine server(cfg);
    CHECK(server.open().ok());

    int rowan_cancels = 0;
    std::uint64_t last_jid = 0;
    server.set_async_mcp_tool_planner(
        [&](const broker::CallerContext&,
            const std::string& tool_name,
            const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 60000;
            plan.work = [](const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "ok";
                r.capability = "fleet.status";
                return r;
            };
            plan.on_cancel = [&rowan_cancels]() { ++rowan_cancels; };
            plan.on_submitted = [&last_jid](std::uint64_t jid) { last_jid = jid; };
            return plan;
        });

    drivers::SessionConfig sc;
    sc.session_id = "42";
    sc.ai_name = "rowan";
    sc.harness = drivers::Harness::Mock;
    sc.binary = "/bin/mock";
    sc.project_dir = dir;
    CHECK(server.drivers().create_or_update_session(sc).is_ok());
    CHECK(server.drivers().start_driver("42").is_ok());
    CHECK(server.start_sync_channel(link.server_side()).ok());

    engine::UnifiedWindowEngine window(cfg);
    CHECK(window.open(&link.window_side()).ok());
    auto* replica = window.window_sync();
    CHECK(replica != nullptr);
    const auto pump = [&] {
        for (int i = 0; i < 6; ++i) {
            server.pump_sync();
            CHECK(replica->tick().is_ok());
        }
    };
    pump();

    const auto conn = server.open_async_connection(301);
    std::vector<std::string> replies;

    // 1. Submit an async job as rowan, then send "/stop" from the window -> rowan's async job is stopped!
    CHECK(server.handle_rpc_async(
        "rowan",
        R"({"jsonrpc":"2.0","id":81,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn,
        [&replies](std::string r) { replies.push_back(std::move(r)); }).empty());
    const std::uint64_t j_stop = last_jid;
    CHECK(server.running_async_job_count() == 1);

    CHECK(window.submit_session_prompt("42", "/stop").is_ok());
    pump();
    CHECK(rowan_cancels == 1);
    CHECK(server.running_async_job_count() == 0);
    CHECK(server.async_jobs().is_ai_stopped("rowan"));
    CHECK(server.drain_async_completions() == 1);
    CHECK(replies.size() == 1 && replies[0].find("STOPPED:") != std::string::npos);
    CHECK(server.async_jobs().finish_manual_worker(j_stop));

    // Human prompt resumes rowan on both bus and async_jobs!
    CHECK(window.submit_session_prompt("42", "hello after stop").is_ok());
    pump();
    CHECK(!server.async_jobs().is_ai_stopped("rowan"));

    // 2. Submit another async job as rowan, make driver spawn FAIL, and send "/restart"!
    //    apply_slash_command marks rowan stopped on bus_ BEFORE restart_driver fails (!submitted.is_ok()).
    //    Verify rowan's running async job is STILL stopped immediately!
    CHECK(server.handle_rpc_async(
        "rowan",
        R"({"jsonrpc":"2.0","id":82,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn,
        [&replies](std::string r) { replies.push_back(std::move(r)); }).empty());
    const std::uint64_t j_restart_fail = last_jid;
    CHECK(server.running_async_job_count() == 1);

    host.fail_spawn = true;
    CHECK(window.submit_session_prompt("42", "/restart").is_ok());
    pump();
    CHECK(server.bus().stopped("rowan"));
    CHECK(rowan_cancels == 2);
    CHECK(server.running_async_job_count() == 0);
    CHECK(server.async_jobs().is_ai_stopped("rowan"));
    CHECK(server.drain_async_completions() == 1);
    CHECK(replies.size() == 2 && replies[1].find("STOPPED:") != std::string::npos);
    CHECK(server.async_jobs().finish_manual_worker(j_restart_fail));

    // 3. Re-enable driver spawn, resume via human prompt, start another async job, and send a
    //    succeeding "/restart" -> cancels running async job and stays stopped until human prompt!
    host.fail_spawn = false;
    CHECK(window.submit_session_prompt("42", "/restart").is_ok());
    pump();
    CHECK(server.bus().stopped("rowan"));
    CHECK(server.async_jobs().is_ai_stopped("rowan"));
    CHECK(window.submit_session_prompt("42", "resume before live restart").is_ok());
    pump();
    CHECK(!server.bus().stopped("rowan"));
    CHECK(!server.async_jobs().is_ai_stopped("rowan"));

    CHECK(server.handle_rpc_async(
        "rowan",
        R"({"jsonrpc":"2.0","id":83,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        conn,
        [&replies](std::string r) { replies.push_back(std::move(r)); }).empty());
    const std::uint64_t j_restart_ok = last_jid;
    CHECK(server.running_async_job_count() == 1);

    CHECK(window.submit_session_prompt("42", "/restart").is_ok());
    pump();
    CHECK(rowan_cancels == 3);
    CHECK(server.running_async_job_count() == 0);
    CHECK(server.async_jobs().is_ai_stopped("rowan"));
    CHECK(server.drain_async_completions() == 1);
    CHECK(replies.size() == 3 && replies[2].find("STOPPED:") != std::string::npos);
    CHECK(server.async_jobs().finish_manual_worker(j_restart_ok));

    server.close();
    (void)cp::remove_tree(dir);
}

void test_ssp_deferred_outbox_framing_and_peer_restart() {
    // Tests the SSP deferred outbox pattern used by run_ssp_server_loop (zero real UDP sockets).
    const std::string dir = "async-jobs-ssp-outbox-state";
    setup_roster_dir(dir);
    FakeBusClock clock(1000);

    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    eng.set_async_mcp_tool_planner(
        [](const broker::CallerContext& caller,
           const std::string& tool_name,
           const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 30000;
            plan.work = [ai = caller.ai_name](const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "ssp-deferred-" + ai;
                r.capability = "fleet.status";
                return r;
            };
            return plan;
        });

    auto ssp_outbox = std::make_shared<std::deque<std::pair<std::uint64_t, std::string>>>();
    const std::uint64_t cid = 12;
    const auto tag1 = eng.ensure_async_connection(cid);
    CHECK(eng.handle_rpc_async(
        eng.transport_caller(),
        R"({"jsonrpc":"2.0","id":91,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        tag1,
        [ssp_outbox, cid](std::string late) {
            if (late.empty()) return;
            late.push_back('\n');
            ssp_outbox->emplace_back(cid, std::move(late));
        }).empty());

    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(ssp_outbox->size() == 1);
    CHECK(ssp_outbox->front().first == cid);
    CHECK(ssp_outbox->front().second.back() == '\n');
    CHECK(ssp_outbox->front().second.find("ssp-deferred-glenn") != std::string::npos);
    ssp_outbox->pop_front();

    // Simulate SSP peer_restarts() closing active channel IDs and rotating generation on reconnect:
    const auto tag_before_restart = eng.ensure_async_connection(cid);
    CHECK(eng.handle_rpc_async(
        eng.transport_caller(),
        R"({"jsonrpc":"2.0","id":92,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        tag_before_restart,
        [ssp_outbox, cid](std::string late) {
            late.push_back('\n');
            ssp_outbox->emplace_back(cid, std::move(late));
        }).empty());
    CHECK(eng.async_jobs().run_next_manual_work());
    eng.on_async_connection_closed(cid);
    const auto tag_after_restart = eng.ensure_async_connection(cid);
    CHECK(tag_after_restart.generation > tag_before_restart.generation);
    CHECK(eng.drain_async_completions() == 0);
    CHECK(ssp_outbox->empty());

    eng.close();
    (void)cp::remove_tree(dir);
}

}  // namespace

int main() {
    test_deferred_mcp_interleaving_on_submitted_and_worker_throw();
    test_child_batch_wait_lifecycle_and_single_reply_refusals();
    test_connection_id_reuse_and_ai_stop_and_deadline_unwind();
    test_slash_stop_and_failed_restart_cancel_async_jobs();
    test_ssp_deferred_outbox_framing_and_peer_restart();
    return check::finish("app_engine_async_jobs_test");
}
