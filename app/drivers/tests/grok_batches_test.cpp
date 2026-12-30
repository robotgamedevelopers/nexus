// nexus_child_batch behind a real Grok session (app/drivers/grok_batches.cpp): its workers' starts, count, ledger and ends
// in the session manager, as v1.0.80's driver has them (drivers/rpc/nexus_rpc/driver.py grok_batch, child_agents, release;
// grok_batch.py turn_end, host_end). No processes (MockProcessHost), no real time: the clock is the polls'.
#include "json.h"
#include "sessions.h"
#include "store.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace nexus::app::drivers;
using grok_batch::TaskState;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

static int g_checks = 0;
static int g_failed = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(c)) {                                                              \
            ++g_failed;                                                          \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #c); \
        }                                                                        \
    } while (0)

namespace {

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::vector<std::string> prompts;  // each worker's
    bool answers = false;              // a worker answers its prompt at once
    int opened = 0;
    int walls = 0;
    std::uint64_t now = 1000;
    std::unique_ptr<DriverSessionManager> mgr;
    const fs::path home = fs::current_path() / "grok-batches-test-home";

    explicit Rig(unsigned max_subagents = 1024) {
        host.set_reply_handler([this](std::string_view line) { return grok(line); });
        fs::remove_all(home);
        fs::create_directories(home);
        fs::permissions(home, fs::perms::owner_all);
        CHECK(st::Store::open(mem, "batches", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper([this](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                     std::vector<int>&) {
            ++walls;
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return false; });
        mgr->set_served_tools([](const SessionConfig&) { return std::set<std::string>{"project_shell", "nexus_child_batch"}; });
        mgr->set_seat_mcp_provider({[](const SessionConfig&, bool, bool is_child, DriverSessionManager::SeatMcpBinding& out) {
                                        out.mcp_socket = is_child ? "/s/child.sock" : "/s/parent.sock";
                                        out.mcp_command = {"/usr/bin/nc", {"-U", out.mcp_socket}};
                                        return Status::ok();
                                    },
                                    [](const std::string&, bool) {}});
        SessionConfig cfg;
        cfg.session_id = "1";
        cfg.ai_name = "ada";
        cfg.harness = Harness::Grok;
        cfg.account = "main";
        cfg.binary = "/bin/grok";
        cfg.account_home = home.string();
        cfg.project_dir = home.string();
        cfg.max_subagents = max_subagents;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        start();
    }
    ~Rig() {
        mgr.reset();
        std::error_code ignored;
        fs::remove_all(home, ignored);
    }
    void start() {
        const auto s = mgr->start_driver("1");
        if (!s.is_ok()) std::fprintf(stderr, "start: %s\n", s.message().c_str());
        CHECK(s.is_ok());
        poll(3);
        CHECK(!mgr->session("1")->vendor_session_id.empty() && mgr->session("1")->driver_alive);
    }
    void poll(int times = 1) {
        for (int i = 0; i < times; ++i) CHECK(mgr->poll_session("1", 0, now += 10).is_ok());
    }
    std::vector<std::string> grok(std::string_view line) {
        JsonValue msg;
        if (!parse_json(line, msg).is_ok() || !msg.get("id")) return {};
        const std::string id = msg.get("id")->dump();
        const std::string method = msg.get_str("method").value_or("");
        const auto result = [&](const std::string& r) { return R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":)" + r + "}"; };
        if (method == "_x.ai/billing") return {result(R"({"subscription_tier":"SuperGrok"})")};
        if (method == "session/new") return {result(R"({"sessionId":"g)" + std::to_string(++opened) + "\"}")};
        if (method == "session/prompt") {
            const auto* parts = msg.get("params")->get("prompt")->as_array();
            const std::string text = parts->back().get_str("text").value_or("");
            if (text.rfind("work", 0) != 0) return {};
            prompts.push_back(text);
            if (!answers) return {};
            return {R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"did )" +
                        text + R"("}}}})",
                    result(R"({"stopReason":"end_turn"})")};
        }
        return {result("{}")};
    }
    grok_batch::GrokBatchRunner& batch() { return *mgr->grok_batch_runner("1"); }
    std::string submit(int n) {
        std::string tasks;
        for (int i = 1; i <= n; ++i) {
            tasks += std::string(i > 1 ? "," : "") + R"({"id":"t)" + std::to_string(i) + R"(","label":"piece )" + std::to_string(i) +
                     R"(","prompt":"work )" + std::to_string(i) + R"(","effort":"high"})";
        }
        JsonValue args;
        CHECK(parse_json(R"({"action":"submit","tasks":[)" + tasks + "]}", args).is_ok());
        const std::string said = batch().handle_tool(args)->text;
        if (said.find(std::to_string(n) + " accepted, 0 refused") == std::string::npos) std::fprintf(stderr, "%s\n", said.c_str());  // read when a check fails
        return said;
    }
    TaskState state(const std::string& id) { return batch().state().task(id)->state; }
    std::string reason(const std::string& id) { return batch().state().task(id)->reason; }
    std::string ledger() const {
        std::string all;
        const auto file = home / ".nexus-grok-batches" / (mgr->session("1")->vendor_session_id + ".json");
        if (FILE* f = std::fopen(file.string().c_str(), "rb")) {
            char buf[4096];
            for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) all.append(buf, n);
            std::fclose(f);
        }
        return all;
    }
};

bool has(const std::string& s, std::string_view part) { return s.find(part) != std::string::npos; }

// Every worker starts, a few at each poll; they are the session's children, with their labels and effort; what they
// answer is kept and saved.
void test_workers_start_over_the_polls_and_are_counted() {
    Rig r;
    CHECK(has(r.submit(7), "7 accepted"));
    CHECK(r.host.spawned_specs().size() < 8);  // never all in the submit's own call
    r.poll(8);
    CHECK(r.host.spawned_specs().size() == 8 && r.prompts.size() == 7);
    CHECK(r.walls == 8);  // each in a wall made for it
    const auto& argv = r.host.spawned_specs().back().argv;
    CHECK(argv.front() == "/test/wall-exec");
    CHECK(has(argv[argv.size() - 2], ".grok/agents/nexus-worker.md"));
    const SessionSnapshot* s = r.mgr->session("1");
    CHECK(s->child_count == 7 && s->child_labels.size() == 7 && s->child_labels.front() == "piece 1");
    CHECK(s->child_efforts.front() == "high");
    CHECK(r.mgr->session_activity("1", r.now) == SessionActivity::Working);

    // A worker's tool call shows, and is not worth a write of the ledger.
    const std::string before = r.ledger();
    CHECK(has(before, "\"t7\""));
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call","title":"project_shell"}}})");
    r.poll();
    CHECK(r.state("t1") == TaskState::Waiting && r.reason("t1") == "running project_shell");
    CHECK(r.ledger() == before);

    // Grok's fourth request, the prompt after the effort, is answered.
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":4,"result":{"stopReason":"end_turn"}})");
    r.poll(2);
    CHECK(r.state("t1") == TaskState::Finished && r.state("t7") == TaskState::Finished);
    CHECK(has(r.ledger(), "\"finished\""));
    CHECK(r.mgr->session("1")->child_count == 0);
}

void test_the_ais_limit_holds_and_the_queue_refills() {
    Rig r(3);
    r.answers = true;
    (void)r.submit(8);
    CHECK(r.batch().state().active_count() == 3);
    for (int i = 0; i < 40; ++i) {
        r.poll();
        CHECK(r.batch().state().active_count() <= 3 && r.mgr->session("1")->child_count <= 3);
    }
    CHECK(r.batch().state().counts().finished == 8);
    CHECK(r.batch().state().task("t8")->result == "did work 8");
}

// The person's /stop ends every worker and what waits, and says so (v1 STOPPED_BY_USER).
void test_a_stop_ends_every_child() {
    Rig r(4);
    (void)r.submit(6);
    r.poll(4);
    CHECK(r.mgr->session("1")->child_count == 4 && r.host.running() == 5);
    r.host.ends_on_eof = true;
    CHECK(r.mgr->blank_slate("1").is_ok());
    r.poll(3);
    CHECK(r.mgr->session("1")->child_count == 0 && r.host.running() == 0);      // and the AI's own driver, idle, ends too
    for (const char* t : {"t1", "t4", "t6"}) CHECK(r.state(t) == TaskState::Cancelled && r.reason(t) == "stopped by user");
    CHECK(r.host.spawned_specs().size() == 5);
}

// One that does not go by itself is killed when its two seconds are over.
void test_a_worker_that_will_not_go_is_killed() {
    Rig r;
    (void)r.submit(1);
    r.poll(2);
    r.host.ignore_term = true;
    r.host.ends_on_eof = true;
    CHECK(r.mgr->blank_slate("1").is_ok());
    r.poll(2);
    CHECK(r.host.running() == 1);       // the worker; the AI's own driver is gone
    r.now += 2000;
    r.poll();
    CHECK(r.host.running() == 0);
    r.host.ignore_term = false;
}

// The driver's own end takes its workers with it, told why; the next driver goes on with the same batch.
void test_the_drivers_end_ends_them_and_results_stay() {
    Rig r;
    r.answers = true;
    (void)r.submit(1);
    r.poll(4);  // the session, the effort, the prompt, its answer
    CHECK(r.state("t1") == TaskState::Finished);
    r.answers = false;
    JsonValue more;
    CHECK(parse_json(R"({"action":"submit","tasks":[{"id":"late","prompt":"work on"}]})", more).is_ok());
    (void)r.batch().handle_tool(more);
    r.poll(2);
    r.host.inject_crash_all();
    r.poll();
    CHECK(r.state("late") == TaskState::Cancelled && r.reason("late") == "its Grok host ended: its process had ended");
    CHECK(r.state("t1") == TaskState::Finished);
}

void test_only_a_grok_session_with_tools_has_one() {
    Rig r;
    CHECK(r.mgr->grok_batch_runner("1") != nullptr && r.mgr->grok_batch_runner("2") == nullptr);
    SessionConfig cfg = r.mgr->session("1")->config;
    cfg.session_id = "2";
    cfg.harness = Harness::Muse;
    CHECK(r.mgr->create_or_update_session(cfg).is_ok());
    CHECK(r.mgr->grok_batch_runner("2") == nullptr);
}

}  // namespace

int main() {
#if !defined(_WIN32)
    test_workers_start_over_the_polls_and_are_counted();
    test_the_ais_limit_holds_and_the_queue_refills();
    test_a_stop_ends_every_child();
    test_a_worker_that_will_not_go_is_killed();
    test_the_drivers_end_ends_them_and_results_stay();
    test_only_a_grok_session_with_tools_has_one();
#endif
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
