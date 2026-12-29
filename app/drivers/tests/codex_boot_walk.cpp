// The Codex boot walk (roadmap row 2.5 part 3): a seeded random walk over the real DriverSessionManager that records,
// after every step, what the code holds, as CodexBootTraceData for models/CodexBootTrace.tla, which checks it is a
// behaviour of models/CodexBoot.tla. One Codex session on a mock process; the walk is the harness: it answers each
// request of the boot as it chooses (initialize, account/read with every kind of v1's answers, the thread), lets a
// step's deadline pass, ends a turn, and lands the login. The person's prompts are steps too, a refused one
// included. No real time: the clock is a number the walk keeps.
//
//   codex_boot_walk SEED STEPS OUT.tla [--faulty-signinlifts|--faulty-recoveryorder|--faulty-forgetcut]
//
// --faulty-signinlifts: a signed-out answer is followed at once by the login landing, recorded as the signed-out
// answer alone (the hold lifted by something other than the login). The model must refuse that trace.
// Seed 0 takes the deterministic recovery path instead of the random walk.
// --faulty-forgetcut erases only the observed debt immediately after an interrupted turn.
// --faulty-recoveryorder records the recovery wake after the person prompt it should precede.
#include "recovery_walk_probe.h"

#include <utility>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

// The mock host, with every line written recorded and a line said to one driver.
class Router final : public ProcessHost {
public:
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        ++spawn_calls;
        std::unique_ptr<ProcessHandle> h;
        Status s = inner_.spawn(spec, preserve_fds, h);
        if (s.is_ok()) out = std::make_unique<Handle>(*this, std::move(h));
        return s;
    }
    void say(std::int64_t pid, std::string line) { pending_[pid].push_back(std::move(line)); }
    void exit_all(int code) { inner_.exit_all(code); }
    // The id of the last request written with this method, if any.
    std::optional<std::uint64_t> last_id(std::string_view method) const {
        for (auto it = written.rbegin(); it != written.rend(); ++it) {
            JsonValue doc;
            if (!parse_json(*it, doc).is_ok()) continue;
            if (doc.get_str("method") == std::string(method)) return doc.get_u64("id");
        }
        return std::nullopt;
    }
    unsigned spawn_calls = 0;
    std::vector<std::string> written;

private:
    class Handle final : public ProcessHandle {
    public:
        Handle(Router& r, std::unique_ptr<ProcessHandle> h) : r_(r), h_(std::move(h)) {}
        Status write_line(std::string_view line) override {
            r_.written.emplace_back(line);
            return h_->write_line(line);
        }
        Status close_stdin() override { return h_->close_stdin(); }
        Status read_lines(int t, std::vector<std::string>& lines, bool& eof) override {
            Status s = h_->read_lines(t, lines, eof);
            auto& q = r_.pending_[h_->pid()];
            while (!q.empty()) {
                lines.push_back(std::move(q.front()));
                q.pop_front();
            }
            return s;
        }
        ProcessExit poll_exit() override { return h_->poll_exit(); }
        Status terminate(bool force) override { return h_->terminate(force); }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        Router& r_;
        std::unique_ptr<ProcessHandle> h_;
    };
    MockProcessHost inner_;
    std::map<std::int64_t, std::deque<std::string>> pending_;
};

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

std::string result(std::uint64_t id, std::string_view body) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"result\":" + std::string(body) + "}";
}
std::string error(std::uint64_t id, std::int64_t code, std::string_view message, std::string_view data = {}) {
    std::string body = "{\"code\":" + std::to_string(code) + ",\"message\":\"" + std::string(message) + "\"";
    if (!data.empty()) body += ",\"data\":" + std::string(data);
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"error\":" + body + "}}";
}

// v1's account answers (backends.py:1736-1745, driver.py:553-558, reach.py:172-189), by what each means.
const char* const kSignedIn[] = {
    R"({"account":{"type":"chatgpt","email":"walk@example.com","planType":"plus"}})",
    R"({"account":{"type":"chatgpt","planType":"Pro Lite"}})",
    R"({"account":{"type":"chatgpt","planType":"business"}})",
};
const char* const kSignedOut[] = {
    R"({"account":null,"requiresOpenaiAuth":true})",
    R"({"account":{"type":"apiKey"}})",
    R"({"account":{"type":"chatgpt","planType":"free"}})",
};
const char* const kFailed[] = {
    R"({"account":{"type":"enterprise"}})",
    R"({"account":{"type":"chatgpt","planType":"mystery"}})",
    R"({"accounts":[]})",
};

struct Record {
    std::string op;
    std::string phase;
    bool held = false;
    bool down = false;
    bool open = false;
    bool blocked = false;
    bool account_signed_out = false;
    bool credits_held = false;
    bool recovery_owed = false;
    bool recovery_work = false;
    bool work_owed = false;
    bool polled = false;
    std::uint64_t now_ms = 0;
    std::uint64_t recovery_at_ms = 0;
    std::uint32_t recovery_run = 0;
    unsigned poll_spawns = 0;
    std::vector<unsigned> queue;
};

const char* tbool(bool b) { return b ? "TRUE" : "FALSE"; }

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "Usage: %s SEED STEPS OUT.tla [--faulty-signinlifts|--faulty-recoveryorder|--faulty-forgetcut]\n", argv[0]);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const bool recovery_witness = seed == 0;
    const std::uint64_t min_steps = std::strtoull(argv[2], nullptr, 10);
    const std::string out_path = argv[3];
    std::string faulty;
    if (argc >= 5 && std::strncmp(argv[4], "--faulty-", 9) == 0) faulty = argv[4] + 9;
    if (!faulty.empty() && faulty != "signinlifts" && faulty != "recoveryorder" && faulty != "forgetcut") {
        std::fprintf(stderr, "codex_boot_walk: unknown fault %s\n", faulty.c_str());
        return 2;
    }
    auto next_rand = [&seed]() -> std::uint32_t {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((seed >> 32) & 0xFFFFFFFFu);
    };

    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(fs, "codex-boot-walk", st::OpenOptions{}, store).is_ok()) return 1;
    Router host;
    std::unique_ptr<DriverSessionManager> mgr;
    if (!DriverSessionManager::open(*store, host, "srv-guid-walk", "/srv", mgr).is_ok()) return 1;
    mgr->set_wall_wrapper(pass_through_wall);
    mgr->set_admin_authority([](const std::string&) { return true; });
    mgr->set_driver_log([](std::string_view) {});
    const std::string sid = "cx";
    {
        SessionConfig cfg;
        cfg.session_id = sid;
        cfg.ai_name = "ada";
        cfg.account = "acct";
        cfg.harness = Harness::Codex;
        cfg.binary = "/bin/codex";
        cfg.project_dir = "/srv/proj";
        cfg.include_project_tools = false;
        if (!mgr->create_or_update_session(cfg).is_ok()) return 1;
    }

    std::uint64_t clock = 1000;
    std::vector<Record> trace;
    bool bad_queue = false;
    const auto observe = [&](std::string op) {
        Record r;
        r.op = std::move(op);
        r.phase = std::string(mgr->codex_boot_state(sid));
        const SessionSnapshot* snap = mgr->session(sid);
        r.held = snap->sign_in_held;
        r.down = snap->driver_down;
        r.open = snap->open_turn != 0;
        r.now_ms = clock;
        for (const auto& q : snap->queue) {
            if (q.is_wake && !q.is_peer && q.text == "The session was interrupted. Please continue") {
                r.queue.push_back(0);
                continue;
            }
            char* end = nullptr;
            const char* number = q.text.c_str() + (q.text.empty() ? 0 : 1);
            const auto id = std::strtoul(number, &end, 10);
            if (q.is_wake || q.is_peer || q.text.empty() || q.text.front() != 'p' || id == 0 || *end != '\0')
                bad_queue = true;
            r.queue.push_back(static_cast<unsigned>(id));
        }
        return r;
    };
    const auto record = [&](std::string op) {
        trace.push_back(observe(std::move(op)));
    };
    const auto poll = [&] {
        ++clock;
        (void)mgr->poll_session(sid, 0, clock);
    };
    const auto answer = [&](std::string_view method, const std::string& line_of_id) -> bool {
        (void)method;
        if (mgr->driver_pid(sid) <= 0) return false;
        host.say(mgr->driver_pid(sid), line_of_id);
        poll();
        return true;
    };

    unsigned given = 0;
    unsigned turns = 0;
    bool fault_fired = false;
    std::map<std::string, std::size_t> counts;
    std::uint64_t steps = 1;  // the input records, including initial state
    const auto submit = [&] {
        const Status s = mgr->submit_prompt(sid, "p" + std::to_string(given + 1), nullptr, false, clock);
        poll();
        if (!s.is_ok()) {
            std::fprintf(stderr, "codex_boot_walk: a prompt was refused: %s\n", s.message().c_str());
            return false;
        }
        ++given;
        return true;
    };
    const auto record_poll = [&](bool reverse_recovery_order = false) {
        const auto before = DriverRecoveryWalkProbe::read(*mgr, sid);
        const auto& snapshot = *mgr->session(sid);
        const bool account_signed_out = mgr->account_signed_out(snapshot.config.account);
        const bool credits_held = snapshot.credits.holds(clock);
        const auto spawns_before = host.spawn_calls;
        (void)mgr->poll_session(sid, 0, clock);
        Record after = observe("poll");
        after.poll_spawns = host.spawn_calls - spawns_before;
        after.blocked = before.held || before.reaping || before.closing;
        after.account_signed_out = account_signed_out;
        after.credits_held = credits_held;
        after.recovery_owed = before.recovery.owed;
        after.recovery_work = before.recovery.work;
        after.recovery_at_ms = before.recovery.at_ms;
        after.recovery_run = before.recovery.run;
        after.work_owed = before.work_owed;
        after.polled = before.polled;
        if (faulty == "forgetcut" && !fault_fired && trace.back().op == "exit" && after.recovery_work) {
            after.recovery_owed = false;
            after.recovery_work = false;
            fault_fired = true;
        }
        if (reverse_recovery_order && after.queue.size() > 1 && after.queue.front() == 0) {
            std::swap(after.queue[0], after.queue[1]);
            fault_fired = true;
        }
        trace.push_back(std::move(after));
    };
    const auto finish_step = [&](std::string op, bool reverse_recovery_order = false) {
        ++steps;
        ++counts[op];
        record(std::move(op));
        record_poll(reverse_recovery_order);
    };
    const auto timeout = [&] {
        // A driver spawned by the last poll has not armed its boot deadline yet.
        record_poll();
        clock += DriverSessionManager::kCodexBootStepTimeoutMs;
        poll();
    };

    const auto complete_turn = [&] {
        const std::string t = "t" + std::to_string(++turns);
        host.say(mgr->driver_pid(sid),
                 R"({"method":"turn/started","params":{"threadId":"th-walk","turn":{"id":")" + t + "\"}}}");
        host.say(mgr->driver_pid(sid), R"({"method":"turn/completed","params":{"threadId":"th-walk","turn":{"id":")" +
                                           t + R"(","status":"completed"}}})");
        poll();
    };

    record("init");
    if (recovery_witness) {
        // A cut with a person prompt still queued. The next boot times out after
        // the recovery deadline, so its second poll must put the wake first.
        if (!submit()) return 1;
        finish_step("submit");
        const auto boot = [&](std::string_view method) {
            const auto initialize = host.last_id("initialize");
            if (!initialize || !answer("initialize", result(*initialize, R"({"userAgent":"walk"})"))) return false;
            finish_step("init_ok");
            const auto account = host.last_id("account/read");
            if (!account || !answer("account/read", result(*account, kSignedIn[0]))) return false;
            finish_step("account_in");
            const auto thread = host.last_id(method);
            if (!thread || !answer("thread", result(*thread, R"({"thread":{"id":"th-walk"}})"))) return false;
            finish_step("thread_ok");
            return true;
        };
        if (!boot("thread/start")) return 1;
        if (!submit()) return 1;
        finish_step("submit");
        host.exit_all(1);
        poll();
        finish_step("exit");
        if (trace.back().poll_spawns != 1 || trace.back().phase != "initialize" ||
            trace.back().queue != std::vector<unsigned>{2}) {
            std::fprintf(stderr, "codex_boot_walk: the cut did not start the waiting prompt's driver\n");
            return 1;
        }
        timeout();
        finish_step("timeout", faulty == "recoveryorder");
        const auto recovered = observe("");
        if (trace.back().poll_spawns != 1 || recovered.phase != "initialize" ||
            recovered.queue != std::vector<unsigned>{0, 2}) {
            std::fprintf(stderr, "codex_boot_walk: recovery did not start with a wake before the waiting prompt\n");
            return 1;
        }

        // Finish the wake to reset the failed-start count. Cut the waiting person's
        // turn with an empty queue. Check the second wait and then the third,
        // this time owed by a failed boot with the wake still at the front.
        if (!boot("thread/resume")) return 1;
        complete_turn();
        finish_step("done");
        host.exit_all(1);
        poll();
        finish_step("exit");
        const auto wait_for_retry = [&](std::uint64_t delay) {
            clock += delay - 1;
            record_poll();
            ++clock;
            record_poll();
            return trace.back().phase == "initialize" && trace.back().queue == std::vector<unsigned>{0};
        };
        if (!wait_for_retry(30'000)) return 1;
        const auto id = host.last_id("initialize");
        if (!id || !answer("initialize", error(*id, -32603, "no initialize"))) return 1;
        finish_step("init_failed");
        if (!wait_for_retry(120'000)) return 1;
        record_poll();  // expose the final run count
    }

    for (std::uint64_t iter = 0; iter < min_steps * 50 && (steps < min_steps || (!faulty.empty() && !fault_fired));
         ++iter) {
        const std::string phase(mgr->codex_boot_state(sid));
        const SessionSnapshot* snap = mgr->session(sid);
        const std::uint32_t pick = next_rand() % 10;
        std::string op;
        if (pick == 0 || (pick == 1 && phase == "none")) {
            if (!submit()) return 1;
            op = "submit";
        } else if (pick == 8 && phase == "ready" && next_rand() % 2 == 0) {
            host.exit_all(1);  // the driver's process ends by itself
            poll();
            op = "exit";
        } else if (pick == 9 && phase != "none" && phase != "ready") {
            timeout();
            op = "timeout";
        } else if (phase == "initialize") {
            const auto id = host.last_id("initialize");
            if (!id) continue;
            const bool ok = next_rand() % 6 != 0;
            answer("initialize", ok ? result(*id, R"({"userAgent":"walk"})") : error(*id, -32603, "no initialize"));
            op = ok ? "init_ok" : "init_failed";
        } else if (phase == "account") {
            const auto id = host.last_id("account/read");
            if (!id) continue;
            const std::uint32_t kind = next_rand() % 9;
            if (kind < 4) {
                answer("account/read", result(*id, kSignedIn[kind % 3]));
                op = "account_in";
            } else if (kind < 7) {
                const std::uint32_t v = next_rand() % 4;
                answer("account/read", v < 3 ? result(*id, kSignedOut[v]) : error(*id, -32000, "Not logged in"));
                op = "account_out";
                if (faulty == "signinlifts") {
                    (void)mgr->clear_account_sign_in_hold("acct", clock);
                    fault_fired = true;
                }
            } else {
                const std::uint32_t v = next_rand() % 5;
                answer("account/read",
                       v < 3   ? result(*id, kFailed[v])
                       : v < 4 ? error(*id, -32603, "internal error")
                               : error(*id, -32000, "Authentication required",
                                       R"({"cause":"dial tcp: lookup auth.openai.com: no such host"})"));
                op = "account_failed";
            }
        } else if (phase == "thread") {
            auto id = host.last_id("thread/start");
            const auto resume = host.last_id("thread/resume");
            if (resume && (!id || *resume > *id)) id = resume;
            if (!id) continue;
            const bool ok = next_rand() % 3 != 0;
            answer("thread", ok ? result(*id, R"({"thread":{"id":"th-walk"}})") : error(*id, -32603, "no thread"));
            op = ok ? "thread_ok" : "thread_failed";
        } else if (snap->open_turn != 0 && pick < 7) {
            complete_turn();
            op = "done";
        } else if (snap->sign_in_held) {
            (void)mgr->clear_account_sign_in_hold("acct", clock);
            poll();
            op = "signin";
        } else {
            continue;
        }
        finish_step(std::move(op));
    }
    if (bad_queue) {
        std::fprintf(stderr, "codex_boot_walk: a queued prompt that is not the walk's\n");
        return 1;
    }
    for (const char* must : {"submit", "init_ok", "init_failed", "account_in", "account_out", "account_failed", "thread_ok",
                             "thread_failed", "timeout", "done", "signin", "exit"}) {
        if (!recovery_witness && faulty.empty() && counts[must] == 0) {
            std::fprintf(stderr, "codex_boot_walk: the walk never took %s\n", must);
            return 1;
        }
    }
    if (steps < min_steps) {
        std::fprintf(stderr, "codex_boot_walk: only %llu input steps\n",
                     static_cast<unsigned long long>(steps));
        return 1;
    }
    if (!faulty.empty() && !fault_fired) {
        std::fprintf(stderr, "codex_boot_walk: --faulty-%s: the fault was never reached in %zu records\n",
                     faulty.c_str(), trace.size());
        return 1;
    }

    std::ofstream out(out_path);
    if (!out) return 1;
    out << "-------------------- MODULE CodexBootTraceData --------------------\n"
        << "EXTENDS Naturals\n\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& r = trace[i];
        out << "  [op |-> \"" << r.op << "\", phase |-> \"" << r.phase << "\", held |-> " << tbool(r.held)
            << ", down |-> " << tbool(r.down) << ", open |-> " << tbool(r.open)
            << ", blocked |-> " << tbool(r.blocked) << ", accountSignedOut |-> " << tbool(r.account_signed_out)
            << ", creditsHeld |-> " << tbool(r.credits_held) << ", recoveryOwed |-> " << tbool(r.recovery_owed)
            << ", recoveryWork |-> " << tbool(r.recovery_work) << ", workOwed |-> " << tbool(r.work_owed)
            << ", polled |-> " << tbool(r.polled) << ", recoveryAt |-> " << r.recovery_at_ms
            << ", recoveryRun |-> " << r.recovery_run << ", now |-> " << r.now_ms << ", pollSpawns |-> "
            << r.poll_spawns << ", queue |-> <<";
        for (std::size_t j = 0; j < r.queue.size(); ++j) out << (j ? ", " : "") << r.queue[j];
        out << ">>]";
        if (i + 1 < trace.size()) out << ",";
        out << "\n";
    }
    out << ">>\n=============================================================================\n";
    out.close();
    std::printf("CodexBootTraceData:");
    for (const auto& [op, n] : counts) std::printf(" %s %zu", op.c_str(), n);
    std::printf("\nrecords %zu\n", trace.size());
    return 0;
}
