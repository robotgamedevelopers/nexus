// Item 17 parity proof (v1.0.80 vs v2 @ 31fb97672):
// Premature DELIVERED receipt on nexus_bus_send / nexus_bus_status(delivery) and Waiting 0 on
// nexus_bus_status(pending) when:
//   - Case 17A: a peer message is steered into an open person turn while the recipient's harness
//     has NOT yet taken it in (held unconsumed in the driver: in_flight_steers on Claude, or
//     buffered unwritten in pending_steers on Codex before turn/start answers).
//     v1.0.80 (src/sync/hub.cpp:2314-2318, 1235-1259; src/server/supervisor.cpp:1651-1680) answers:
//       - send receipt / delivery:
//         "WRITTEN at <UTC> into rowan's running turn, but rowan's harness has not taken it in "
//         "(held by its driver for under a minute, 1 message(s) so held), so rowan has not read it. "
//         "It goes in when the harness takes input again, or first in rowan's next turn. "
//         "There is no need to send it again."
//       - rowan's pending:
//         "Waiting 1 (1 in driver, oldest 0s)\nNexus message from emma...  (held in the driver, 0s)"
//   - Case 17B: submit_bus_prompt accepts a peer message into the driver session's queue with
//     turn_id == 0 (open_turn == 0, queue.size() == 1, vendor_turn == "turn-<sid>-queued", e.g.
//     when a Codex driver restarts for a setting reset and awaits its initialize handshake).
//     v1.0.80 (src/sync/hub.cpp:2332, 1248-1259) answers:
//       - send receipt / delivery:
//         "QUEUED at <UTC>: given to rowan's driver, for its next turn."
//       - rowan's pending:
//         "Waiting 1\nNexus message from emma...  queued-behind-boot"
//
// Real UnifiedServerEngine + MockProcessHost, synthetic clock, zero sockets, zero real processes.
#include "app/tests/claude_token_fixture.h"
#include "app/broker/json.h"
#include "app/bus/types.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

class TestClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return now; }
    std::uint64_t now = 1796000000000ULL;  // 2026-11-30T00:53:20Z
};

void write_file(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    CHECK(static_cast<bool>(out.flush()));
}

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string request(const std::string& tool, const std::vector<std::pair<std::string, std::string>>& args) {
    static int id = 1;
    broker::JsonValue fields = broker::JsonValue::make_object();
    for (const auto& kv : args) fields.set(kv.first, broker::JsonValue::make_string(kv.second));
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id++) + ",\"method\":\"tools/call\",\"params\":{\"name\":\"" +
           tool + "\",\"arguments\":" + broker::dump_json(fields) + "}}";
}

std::string text_of(const std::string& reply) {
    broker::JsonValue doc;
    std::string why, text;
    if (!broker::parse_json(reply, doc, why)) return "not JSON: " + reply;
    const broker::JsonValue* result = doc.find("result");
    const broker::JsonValue* content = result != nullptr ? result->find("content") : nullptr;
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return "no result: " + reply;
    content->array_val[0].get_string("text", text);
    return text;
}

fs::path make_trusted_root(const char* dir_name) {
#if !defined(_WIN32)
    std::string tmpl = std::string("/tmp/nx-") + dir_name + "-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (const char* made = ::mkdtemp(buf.data()); made != nullptr) {
        return fs::path(made);
    }
#endif
    fs::path fallback = fs::absolute(dir_name);
    (void)cp::remove_tree(fallback.string());
    fs::create_directories(fallback);
    std::error_code ec;
    fs::permissions(fallback, fs::perms::owner_all, fs::perm_options::replace, ec);
    return fallback;
}

class ToggleWriteProcessHost final : public drivers::ProcessHost {
public:
    drivers::MockProcessHost inner;
    bool reject_writes = false;

    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        std::unique_ptr<drivers::ProcessHandle> h;
        drivers::Status st = inner.spawn(spec, preserve_fds, h);
        if (!st.is_ok()) return st;
        out = std::make_unique<Handle>(*this, std::move(h));
        return drivers::Status::ok();
    }

private:
    class Handle final : public drivers::ProcessHandle {
    public:
        Handle(ToggleWriteProcessHost& owner, std::unique_ptr<drivers::ProcessHandle> inner)
            : owner_(owner), inner_(std::move(inner)) {}
        drivers::Status write_line(std::string_view line) override {
            if (owner_.reject_writes) return drivers::Status::refused("transient zero-byte write refusal");
            return inner_->write_line(line);
        }
        drivers::ProcessWriteResult write_line_with_evidence(std::string_view line) override {
            if (owner_.reject_writes) return {drivers::Status::refused("transient zero-byte write refusal"), true};
            return inner_->write_line_with_evidence(line);
        }
        drivers::Status close_stdin() override { return inner_->close_stdin(); }
        drivers::Status read_lines(int timeout_ms, std::vector<std::string>& lines, bool& eof) override {
            return inner_->read_lines(timeout_ms, lines, eof);
        }
        bool holds_pid() const override { return inner_->holds_pid(); }
        drivers::ProcessExit poll_exit() override { return inner_->poll_exit(); }
        drivers::Status terminate(bool force = false) override { return inner_->terminate(force); }
        std::int64_t pid() const override { return inner_->pid(); }
    private:
        ToggleWriteProcessHost& owner_;
        std::unique_ptr<drivers::ProcessHandle> inner_;
    };
};

struct Rig {
    fs::path root;
    TestClock clock;
    ToggleWriteProcessHost host;
    std::vector<std::string> written;
    engine::EngineConfig cfg;
    std::uint64_t emma = 0, rowan = 0;

    explicit Rig(const char* dir_name) : root(make_trusted_root(dir_name)) {
        host.inner.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            return std::vector<std::string>{};
        });
        const fs::path conf = root / "state" / "nexus-config";
        write_file(conf / "accounts.json",
                   R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
                   R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"},)"
                   R"({"name":"fixture-codex","provider":"codex","billing":"subscription"}]})");
        write_file(conf / "ais.json",
                   R"({"version":2,"ais":[{"name":"emma","accounts":["fixture","fixture-codex"],"admin":false},)"
                   R"({"name":"rowan","accounts":["fixture","fixture-codex"],"admin":true}]})");
        nexus::app::test::store_claude_fixture_tokens(conf);
        const fs::path source = root / "build-item17" / "drivers" / "source";
        write_file(source / "NEXUS-SOURCE", "commit 31fb976\nchanges none\nversion 2.0.0\nfiles 2\n");
        write_file(source / "docs" / "rough-edges-fixed.txt", "");
        const fs::path wall_bin_dir = root / "bin";
        fs::create_directories(wall_bin_dir);
        std::error_code ec;
        fs::permissions(wall_bin_dir, fs::perms::owner_all, fs::perm_options::replace, ec);
        const fs::path wall_bin = wall_bin_dir / "nexus-wall-exec";
        write_file(wall_bin, "#!/bin/sh\nexit 0\n");
        fs::permissions(wall_bin, fs::perms::owner_all, fs::perm_options::replace, ec);

        cfg.state_dir = (root / "state").string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.app_dir = (root / "build-item17").string();
        cfg.build_id = "build-item17";
        cfg.wall_exec_bin = wall_bin.string();
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.async_jobs_manual_executor = true;
    }

    ~Rig() { (void)cp::remove_tree(root.string()); }

    void start_session(engine::UnifiedServerEngine& eng, const char* ai, std::uint64_t& id,
                       drivers::Harness harness, const char* account, const char* model) {
        for (const auto& tab : eng.bus().snapshot().sessions) {
            if (tab.ai_name == ai && id == 0) id = tab.id;
        }
        CHECK(id != 0);
        const char* hdir = (harness == drivers::Harness::Codex) ? "codex" : "claude";
        drivers::SessionConfig s;
        s.session_id = std::to_string(id);
        s.ai_name = ai;
        s.harness = harness;
        s.account = account;
        s.binary = "/bin/sh";
        s.model = model;
        s.account_home = (root / "state" / "harness" / hdir / ai).string();
        s.project_dir = (root / "work" / ai).string();
        s.include_project_tools = true;
        fs::create_directories(s.account_home);
        fs::create_directories(s.project_dir);
        CHECK(eng.drivers().create_or_update_session(s).is_ok());
        const auto started = eng.drivers().start_driver(s.session_id);
        if (!started.is_ok()) {
            std::fprintf(stderr, "%s's driver did not start: %s\n", ai, started.message().c_str());
        }
        CHECK(started.is_ok());
    }

    std::string id_of(const char* method) const {
        for (auto it = written.rbegin(); it != written.rend(); ++it) {
            broker::JsonValue v;
            std::string why, m;
            if (broker::parse_json(*it, v, why) && v.is_object() && v.get_string("method", m) && m == method) {
                const broker::JsonValue* id = v.find("id");
                if (id != nullptr) return broker::dump_json(*id);
            }
        }
        CHECK(false);
        return {};
    }

    void codex_out(engine::UnifiedServerEngine& eng, std::uint64_t sid, const std::string& line) {
        host.inner.enqueue_stdout_all(line);
        CHECK(eng.drivers().poll_session(std::to_string(sid), 0, clock.now).is_ok());
    }

    std::string call(engine::UnifiedServerEngine& eng, std::uint64_t from, const std::string& tool,
                     const std::vector<std::pair<std::string, std::string>>& args) {
        return text_of(eng.seat_endpoints()->send_virtual_request(std::to_string(from), false, request(tool, args)));
    }
};

// Case 17A: Steered into an open person turn while the recipient's harness has NOT yet consumed the steer.
// Tested on Codex while turn/started opened the turn and turn/start has not answered yet, so the peer steer is
// buffered completely unwritten inside rowan's driver (`pending_steers.size() == 1`, zero bytes of the steer written
// to Codex stdin), and also verified on Claude (`in_flight_steers.size() == 1`, unacknowledged by Claude).
void test_case_17a_unconsumed_steer_in_open_turn() {
    std::printf("\n=== Case 17A (Codex open person turn, steer buffered unconsumed in pending_steers) ===\n");
    {
        Rig rig("item17a-codex");
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        rig.start_session(eng, "emma", rig.emma, drivers::Harness::Claude, "fixture", "claude-sonnet-4-6");
        rig.start_session(eng, "rowan", rig.rowan, drivers::Harness::Codex, "fixture-codex", "gpt-5.4");
        const std::string rowan_sid = std::to_string(rig.rowan);

        // Complete Codex bootstrap and open a person turn where turn/started arrived before turn/start's response,
        // so can_dispatch_queued_steer() is false and any steer stays buffered unwritten in pending_steers.
        std::uint64_t turn = 0;
        CHECK(eng.drivers().submit_prompt(rowan_sid, "Review PR #42", &turn, /*is_peer=*/false, rig.clock.now).is_ok());
        CHECK(eng.drivers().poll_session(rowan_sid, 0, rig.clock.now).is_ok());
        rig.codex_out(eng, rig.rowan, R"({"id":)" + rig.id_of("initialize") + R"(,"result":{}})");
        rig.codex_out(eng, rig.rowan,
                      R"({"id":)" + rig.id_of("account/read") + R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})");
        rig.codex_out(eng, rig.rowan, R"({"id":)" + rig.id_of("thread/start") + R"(,"result":{"thread":{"id":"th-17a"}}})");
        rig.codex_out(eng, rig.rowan, R"({"method":"turn/started","params":{"threadId":"th-17a","turn":{"id":"t-1"}}})");

        const auto* before = eng.drivers().session(rowan_sid);
        CHECK(before != nullptr && before->open_turn != 0 && !before->open_turn_is_peer);
        (void)eng.tick_bus();  // publish rowan's open human turn to BusEngine

        const std::size_t writes_before = rig.written.size();
        const std::string receipt = rig.call(
            eng, rig.emma, "nexus_bus_send",
            {{"to", "rowan"}, {"subject", "urgent-steer-codex"}, {"body", "Hold merge until check finishes"}});
        const std::string msg_id = receipt.substr(0, receipt.find('\n'));
        CHECK(msg_id.rfind("nx-" + std::to_string(rig.emma) + "-", 0) == 0);

        // Ground truth inside rowan's driver: the steer is still buffered unwritten in pending_steers, and zero bytes
        // of it were written to rowan's Codex stdin.
        const auto* after = eng.drivers().session(rowan_sid);
        CHECK(after != nullptr);
        CHECK(after->pending_steers.size() == 1);
        CHECK(after->unwritten_turn_gives.size() == 1);
        CHECK(rig.written.size() == writes_before);

        const std::string delivery =
            rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", msg_id}});
        const std::string pending =
            rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}});

        const std::string utc = bus::utc_time(rig.clock.now);
        const std::string expected_v1_delivery =
            "WRITTEN at " + utc +
            " into rowan's running turn, but rowan's harness has not taken it in (held by its driver for under a "
            "minute, 1 message(s) so held), so rowan has not read it. It goes in when the harness takes input again, "
            "or first in rowan's next turn. There is no need to send it again.";
        const std::string expected_v1_pending_head = "Waiting 1 (1 in driver, oldest 0s)";

        std::printf("OBSERVED v2 send receipt:\n%s\n", receipt.c_str());
        std::printf("OBSERVED v2 delivery:\n%s\n", delivery.c_str());
        std::printf("OBSERVED v2 rowan pending:\n%s\n", pending.c_str());
        std::printf("EXPECTED v1 delivery:\n%s\n", expected_v1_delivery.c_str());
        std::printf("EXPECTED v1 rowan pending head:\n%s  + \"...urgent-steer-codex  (held in the driver, 0s)\"\n",
                    expected_v1_pending_head.c_str());

        CHECK(receipt == msg_id + "\n" + expected_v1_delivery);
        CHECK(delivery == expected_v1_delivery);
        CHECK(has(pending, expected_v1_pending_head) && has(pending, "urgent-steer-codex") &&
              has(pending, "(held in the driver, 0s)"));

        eng.close();
    }

    std::printf("\n=== Case 17A-Claude (Claude open person turn, steer unacknowledged in in_flight_steers) ===\n");
    {
        Rig rig("item17a-claude");
        engine::UnifiedServerEngine eng(rig.cfg);
        CHECK(eng.open().ok());
        rig.start_session(eng, "emma", rig.emma, drivers::Harness::Claude, "fixture", "claude-sonnet-4-6");
        rig.start_session(eng, "rowan", rig.rowan, drivers::Harness::Claude, "fixture", "claude-opus-4-6");
        const std::string rowan_sid = std::to_string(rig.rowan);

        std::uint64_t turn = 0;
        CHECK(eng.drivers().submit_prompt(rowan_sid, "Run subagent audit", &turn, /*is_peer=*/false, rig.clock.now).is_ok());
        CHECK(turn != 0);
        (void)eng.tick_bus();  // publish rowan's open human turn to BusEngine

        const std::string receipt = rig.call(
            eng, rig.emma, "nexus_bus_send",
            {{"to", "rowan"}, {"subject", "urgent-steer-claude"}, {"body", "Subagent is running; check note"}});
        const std::string msg_id = receipt.substr(0, receipt.find('\n'));
        CHECK(msg_id.rfind("nx-" + std::to_string(rig.emma) + "-", 0) == 0);

        // Ground truth inside rowan's Claude driver: steer is still in in_flight_steers (mock Claude emitted no ack).
        const auto* after = eng.drivers().session(rowan_sid);
        CHECK(after != nullptr && after->in_flight_steers.size() == 1);

        const std::string delivery =
            rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", msg_id}});
        const std::string pending =
            rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}});

        const std::string utc = bus::utc_time(rig.clock.now);
        const std::string expected_v1_delivery =
            "WRITTEN at " + utc +
            " into rowan's running turn, but rowan's harness has not taken it in (held by its driver for under a "
            "minute, 1 message(s) so held), so rowan has not read it. It goes in when the harness takes input again, "
            "or first in rowan's next turn. There is no need to send it again.";
        const std::string expected_v1_pending_head = "Waiting 1 (1 in driver, oldest 0s)";

        std::printf("OBSERVED v2 send receipt:\n%s\n", receipt.c_str());
        std::printf("OBSERVED v2 delivery:\n%s\n", delivery.c_str());
        std::printf("OBSERVED v2 rowan pending:\n%s\n", pending.c_str());
        std::printf("EXPECTED v1 delivery:\n%s\n", expected_v1_delivery.c_str());
        std::printf("EXPECTED v1 rowan pending head:\n%s  + \"...urgent-steer-claude  (held in the driver, 0s)\"\n",
                    expected_v1_pending_head.c_str());

        CHECK(receipt == msg_id + "\n" + expected_v1_delivery);
        CHECK(delivery == expected_v1_delivery);
        CHECK(has(pending, expected_v1_pending_head) && has(pending, "urgent-steer-claude") &&
              has(pending, "(held in the driver, 0s)"));

        eng.close();
    }
}

// Case 17B: submit_bus_prompt accepts a peer message into rowan's driver queue with turn_id == 0
// (vendor_turn == "turn-<sid>-queued", BusGivenAs::Queued) behind an earlier unstarted peer entry in rowan's idle queue
// (the same state exercised by engine_bus_deliver_restart_test's queued_write_rejected_then_power_lost).
void test_case_17b_queued_in_driver_with_turn_zero() {
    std::printf("\n=== Case 17B (submit_bus_prompt queues with turn_id == 0, vendor_turn == turn-<sid>-queued) ===\n");
    Rig rig("item17b-queued");
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.start_session(eng, "emma", rig.emma, drivers::Harness::Claude, "fixture", "claude-sonnet-4-6");
    rig.start_session(eng, "rowan", rig.rowan, drivers::Harness::Codex, "fixture-codex", "gpt-5.4");
    const std::string rowan_sid = std::to_string(rig.rowan);

    // Boot Codex, open turn 1, and queue an earlier peer entry behind it; when turn 1 completes while a transient
    // write refusal blocks draining the queue, rowan's session is idle (open_turn == 0) with 1 peer item in its queue.
    CHECK(eng.drivers().poll_session(rowan_sid, 0, rig.clock.now).is_ok());
    rig.codex_out(eng, rig.rowan, R"({"id":)" + rig.id_of("initialize") + R"(,"result":{}})");
    rig.codex_out(eng, rig.rowan,
                  R"({"id":)" + rig.id_of("account/read") + R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})");
    rig.codex_out(eng, rig.rowan, R"({"id":)" + rig.id_of("thread/start") + R"(,"result":{"thread":{"id":"th-17b"}}})");

    std::uint64_t turn1 = 0;
    CHECK(eng.drivers().submit_prompt(rowan_sid, "Warmup", &turn1, /*is_peer=*/false, rig.clock.now).is_ok());
    CHECK(turn1 != 0);
    CHECK(eng.drivers().submit_prompt(rowan_sid, "older-queued-entry", nullptr, /*is_peer=*/true, rig.clock.now).is_ok());
    rig.codex_out(eng, rig.rowan, R"({"id":)" + rig.id_of("turn/start") + R"(,"result":{"turn":{"id":"t-w"}}})");
    rig.host.reject_writes = true;
    rig.host.inner.enqueue_stdout_all(
        R"({"method":"turn/completed","params":{"threadId":"th-17b","turn":{"id":"t-w","status":"completed"}}})");
    CHECK(!eng.drivers().poll_session(rowan_sid, 0, rig.clock.now).is_ok());
    (void)eng.tick_bus();  // publish rowan's closed turn 1 while older-queued-entry still waits in queue
    rig.host.reject_writes = false;
    CHECK(eng.drivers().session(rowan_sid)->open_turn == 0);
    CHECK(eng.drivers().session(rowan_sid)->queue.size() == 1);
    CHECK(!eng.drivers().driver_not_ready(rowan_sid));

    const std::string receipt = rig.call(
        eng, rig.emma, "nexus_bus_send",
        {{"to", "rowan"}, {"subject", "queued-behind-boot"}, {"body", "Please audit item 17"}});
    const std::string msg_id = receipt.substr(0, receipt.find('\n'));
    CHECK(msg_id.rfind("nx-" + std::to_string(rig.emma) + "-", 0) == 0);

    // Ground truth inside rowan's driver and BusEngine: drain_queue_internal opened turn 2 for "older-queued-entry",
    // while emma's new message ("queued-behind-boot") was accepted with turn_id == 0 (vendor_turn == "turn-<sid>-queued")
    // and still sits unstarted in rowan's driver queue (queue.size() == 1, queue.front().give != 0) for the next turn!
    const auto* snap = eng.drivers().session(rowan_sid);
    CHECK(snap != nullptr);
    CHECK(snap->queue.size() == 1 && snap->queue.front().is_peer && snap->queue.front().give != 0);
    std::string recorded_vendor_turn;
    for (const auto& m : eng.bus().snapshot().messages) {
        if (m.id == msg_id) recorded_vendor_turn = m.vendor_turn;
    }
    CHECK(recorded_vendor_turn == "turn-" + rowan_sid + "-queued");

    const std::string delivery =
        rig.call(eng, rig.emma, "nexus_bus_status", {{"action", "delivery"}, {"id", msg_id}});
    const std::string pending =
        rig.call(eng, rig.rowan, "nexus_bus_status", {{"action", "pending"}});

    const std::string utc = bus::utc_time(rig.clock.now);
    const std::string expected_v1_delivery =
        "QUEUED at " + utc + ": given to rowan's driver, for its next turn.";

    std::printf("OBSERVED v2 recorded vendor_turn: %s (open_turn=%llu, queue.size=%zu)\n",
                recorded_vendor_turn.c_str(), static_cast<unsigned long long>(snap->open_turn), snap->queue.size());
    std::printf("OBSERVED v2 send receipt:\n%s\n", receipt.c_str());
    std::printf("OBSERVED v2 delivery:\n%s\n", delivery.c_str());
    std::printf("OBSERVED v2 rowan pending:\n%s\n", pending.c_str());
    std::printf("EXPECTED v1 delivery:\n%s\n", expected_v1_delivery.c_str());
    std::printf("EXPECTED v1 rowan pending:\nWaiting 1\\nNexus message from emma...  queued-behind-boot\n");

    CHECK(receipt == msg_id + "\n" + expected_v1_delivery);
    CHECK(delivery == expected_v1_delivery);
    CHECK(has(pending, "Waiting 1\n") && has(pending, "queued-behind-boot"));

    eng.close();
}

}  // namespace

int main() {
    test_case_17a_unconsumed_steer_in_open_turn();
    test_case_17b_queued_in_driver_with_turn_zero();
    return check::finish("app_parity_item17_premature_delivered_pending_test");
}
