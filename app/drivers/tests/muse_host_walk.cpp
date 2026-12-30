// A seeded walk of the real DriverSessionManager over a Muse host's start and the model a prompt runs on, for
// models/MuseHostTrace.tla. The mock process stands in for Muse: it keeps the request it was given and answers it when the
// walk says so. Every record is the code's own state after the step.
// Usage: walk <seed> <steps> <out.tla> [--faulty-<fault>]. Faults, in what the stand-in is given: unasked, a notice
// initialized that never reached it; oldmodel, session/setModel names another model.
// Seed 0 exercises recovery of a live idle host at its close deadline, or on EOF with --closing-exit.
// --faulty-earlyclose changes only its recorded closing observation just before the deadline.
#include "json.h"
#include "recovery_walk_probe.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

struct Record {
    std::string op, ask;
    bool ready = false, alive = false, open = false, told = false, mode = false, same = false;
    std::size_t queue = 0;
    std::vector<bool> wakes;
    bool open_wake = false, recovery_closing = false;
    DriverRecoveryWalkProbe::Facts exit_poll{};
    Recovery after{};
    bool healthy = false, stopped = false;
    std::uint64_t poll_now = 0;
    bool exiting = false, exit_ready = false, idle = false;
    int m = 0, c = 0, model = 0;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    std::uint64_t rng = seed * 0x9e3779b97f4a7c15ULL + 1;
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string_view option = argc > 4 ? argv[4] : "";
    const bool early_exit = option == "--closing-exit";
    const bool closing_fixture = seed == 0;
    constexpr std::string_view fault_prefix = "--faulty-";
    const auto faulty = option.substr(0, fault_prefix.size()) == fault_prefix
                            ? option.substr(fault_prefix.size())
                            : std::string_view{};
    if (!option.empty()) {
        if (closing_fixture && !early_exit && faulty != "earlyclose") return 2;
        if (!closing_fixture && faulty != "unasked" && faulty != "oldmodel") return 2;
    }
    const auto roll = [&rng](std::uint64_t n) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return static_cast<int>(rng % n);
    };

    std::string ask, ask_id;  // the request that waits for Muse's answer
    int ask_model = 0;
    bool told = false, two_asked = false;
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host([&](std::string_view line) {
        JsonValue v;
        if (!parse_json(line, v).is_ok()) return std::vector<std::string>{};
        const std::string method = v.get_str("method").value_or("");
        if (method == "initialized" && faulty != "unasked") told = true;
        if (!v.get("id")) return std::vector<std::string>{};
        if (method == "model/list") return std::vector<std::string>{};  // the start waits for no answer to it (model_catalog.cpp)
        if (method == "initialize") told = false, ask.clear();  // a new host: what the last one was asked is gone
        two_asked = two_asked || !ask.empty();
        ask = method == "session/resume" ? "session/start" : method;
        ask_id = v.get("id")->dump();
        ask_model = 0;
        if (method == "session/setModel") {
            const std::string m = v.get("params")->get("model")->get_str("modelId").value_or("");
            ask_model = m == "model-1" ? 1 : m == "model-2" ? 2 : 0;
            if (faulty == "oldmodel") ask_model = 3 - ask_model;
        }
        return std::vector<std::string>{};
    });
    host.ends_on_eof = seed != 0;    // seed 0 is of one that takes its seconds
    std::unique_ptr<DriverSessionManager> mgr;
    if (!st::Store::open(mem, "muse-host-walk", st::OpenOptions{}, store).is_ok() ||
        !DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok())
        return 1;
    mgr->set_admin_authority([](const std::string&) { return true; });
    mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&,
                             std::vector<std::string>& argv, std::vector<int>&) {
        argv.insert(argv.begin(), {"/test/wall-exec", "--"});
        return Status::ok();
    });
    SessionConfig cfg;
    cfg.session_id = "s";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Muse;
    cfg.binary = "/bin/driver";
    const auto home = std::filesystem::current_path() / "muse-host-walk-home";
    std::filesystem::create_directories(home);
    cfg.account_home = home.string();
    cfg.include_project_tools = false;
    if (!mgr->create_or_update_session(cfg).is_ok()) return 1;

    std::uint64_t now = 1000;
    int chosen = 0, prompts = 0, turns = 0;
    std::vector<Record> trace;
    const auto say = [&](const std::string& line) {
        host.enqueue_stdout_all(line);
        (void)mgr->poll_session("s", 0, now += 10);  // a boot that fails says so here too
    };
    const auto answer = [&](const std::string& body) {
        const std::string id = ask_id;
        ask.clear();
        say(R"({"jsonrpc":"2.0","id":)" + id + "," + body + "}");
    };
    const auto record = [&](Record r) {
        const SessionSnapshot& s = *mgr->session("s");
        const std::string state(mgr->codex_boot_state("s"));
        r.alive = state != "none";
        r.ready = state == "ready";
        r.open = s.open_turn != 0;
        r.queue = s.queue.size();
        for (const auto& prompt : s.queue) r.wakes.push_back(prompt.is_wake);
        r.open_wake = s.open_turn != 0 && s.open_turn_is_wake;
        r.recovery_closing = DriverRecoveryWalkProbe::recovery_closing(*mgr, "s");
        r.stopped = s.stopped_by_person;
        r.after = DriverRecoveryWalkProbe::read(*mgr, "s").recovery;
        if (r.poll_now == 0) r.poll_now = now;
        r.told = r.alive && told;
        r.ask = r.alive ? ask : "";
        r.model = ask_model;
        trace.push_back(std::move(r));
    };

    const auto poll = [&](std::string op, std::int64_t old_pid, bool requested_exit) {
        Record r;
        r.op = std::move(op);
        r.exit_poll = DriverRecoveryWalkProbe::read(*mgr, "s");
        r.poll_now = now;
        r.healthy = !r.exit_poll.down && !mgr->session("s")->last_turn_errored;
        // exit_all affects only the old mock, whose reads drain through EOF after exit.
        r.exiting = requested_exit && r.exit_poll.pid == old_pid;
        r.exit_ready = r.exiting;
        r.idle = mgr->session("s")->child_count == 0;
        (void)mgr->poll_session("s", 0, now);
        return r;
    };
    if (closing_fixture) {
        const auto wake_at_head = [](const Record& r) { return !r.wakes.empty() && r.wakes.front(); };
        const auto note = [&](std::string op, bool mode = false) {
            Record r;
            r.op = std::move(op);
            r.mode = mode;
            record(std::move(r));
        };
        const auto submit = [&] {
            if (!mgr->submit_prompt("s", "prompt " + std::to_string(++prompts), nullptr, false, now += 10).is_ok())
                return false;
            note("submit");
            return true;
        };
        if (!submit()) return 1;
        answer(R"("result":{})");
        note("takes");
        answer(R"("result":{"state":"accountLogin","credentialRequired":true})");
        note("takes");
        answer(R"("result":{"subscriptionActive":true})");
        note("takes");
        answer(R"("result":{"session":{"sessionId":"root","modelId":"other","approvalMode":{"mode":"promptUnmatched"}},"viewCursor":"v:1"})");
        note("opens", true);
        answer(R"("result":{})");
        note("settles");
        answer(R"("result":{"subagents":[]})");
        note("settles");
        if (ask != "turn/start") return 1;
        answer(R"("result":{"status":"accepted","turnId":"t1"})");
        say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"failed","error":{"kind":"modelError"}}})");
        note("failedend");
        if (!ask.empty()) return 1;
        const auto old_pid = mgr->driver_pid("s");
        now += 5000;
        const auto deadline = now + DriverSessionManager::kUpgradeEndGraceMs;
        record(poll("recoverypoll", old_pid, false));
        if (!trace.back().recovery_closing || !wake_at_head(trace.back()) || trace.back().queue != 1 || !ask.empty())
            return 1;
        if (!submit()) return 1;
        now = deadline - (early_exit ? 2 : 1);
        record(poll("recoverypoll", old_pid, false));
        if (!trace.back().recovery_closing || trace.back().queue != 2 || !wake_at_head(trace.back()) ||
            mgr->driver_pid("s") != old_pid || !ask.empty())
            return 1;
        if (faulty == "earlyclose") trace.back().recovery_closing = false;
        if (early_exit) host.exit_all(0);
        now = early_exit ? deadline - 1 : deadline;
        record(poll("recoverypoll", old_pid, early_exit));
        if (trace.back().recovery_closing || trace.back().queue != 2 || !wake_at_head(trace.back()) ||
            mgr->driver_pid("s") == old_pid || ask != "initialize" || two_asked)
            return 1;
    }
    bool model_refused = false;
    const auto poll_retained = [&](bool check_due_time) {
        now += check_due_time ? kRecoveryBackoffMs[0] : 10;
        record(poll("pollretained", mgr->driver_pid("s"), false));
    };

    std::size_t selected = 0;
    for (std::size_t tries = 0; !closing_fixture && selected < steps && tries < steps * 60; ++tries) {
        Record r;
        const std::string state(mgr->codex_boot_state("s"));
        const SessionSnapshot& s = *mgr->session("s");
        r.healthy = !s.driver_down && !s.last_turn_errored;
        const bool starting = state != "none" && state != "ready";
        bool check_retained = false;
        bool check_recovery = false;
        switch (roll(12)) {
            case 0:
                if (state != "none" && s.queue.size() >= 3) continue;
                if (!mgr->submit_prompt("s", "prompt " + std::to_string(++prompts), nullptr, false, now += 10).is_ok()) {
                    std::fprintf(stderr, "a prompt was refused\n");
                    return 1;
                }
                model_refused = false;
                r.op = "submit";
                break;
            case 1: {
                const int m = roll(3);
                if (m == chosen) continue;
                chosen = m;
                SessionConfig c = s.config;
                c.model = m == 0 ? "" : "model-" + std::to_string(m);
                if (!mgr->create_or_update_session(c).is_ok()) {
                    std::fprintf(stderr, "a model was refused\n");
                    return 1;
                }
                r.op = "choose";
                r.m = m;
                check_retained = model_refused && state == "ready" && s.open_turn == 0 && !s.queue.empty();
                break;
            }
            case 2:
                if (!starting || roll(5) != 0) continue;
                answer(R"("error":{"code":-32603,"message":"not now"})");
                r.op = "refuses";
                break;
            case 3:
            case 4:
            case 5:
                if (!starting) continue;
                if (state == "initialize" || state == "account") {
                    answer(ask == "account/read"    ? R"("result":{"state":"accountLogin","credentialRequired":true})"
                           : ask == "usage/refresh" ? R"("result":{"subscriptionActive":true})"
                                                    : R"("result":{})");
                    r.op = "takes";
                } else if (state == "thread") {
                    r.op = "opens";
                    r.mode = roll(2) == 0;
                    r.same = roll(2) == 0;
                    const std::string model = r.same && chosen != 0 ? "model-" + std::to_string(chosen) : "other";
                    answer(R"("result":{"session":{"sessionId":"root","modelId":")" + model +
                           R"(","approvalMode":{"mode":")" + (r.mode ? "promptUnmatched" : "never") +
                           R"("}},"viewCursor":"v:1"})");
                } else {
                    r.op = "settles";
                    if (ask == "subagent/list") {
                        r.c = roll(3);
                        std::string rows;
                        for (int i = 0; i < r.c; ++i)
                            rows += R"({"subagentId":"c)" + std::to_string(i) + R"(","controlStatus":"recoveryPending"},)";
                        answer(R"("result":{"subagents":[)" + rows +
                               R"({"subagentId":"old","controlStatus":"closed"}]})");
                    } else {
                        answer(R"("result":{})");
                    }
                }
                break;
            case 6:
                if (state != "ready" || ask != "session/setModel") continue;
                if (roll(3) == 0) {
                    answer(R"("error":{"code":-32602,"message":"no such model"})");
                    r.op = "modelno";
                    const auto& after = *mgr->session("s");
                    model_refused = after.last_turn_errored && after.open_turn == 0 && !after.queue.empty();
                    check_retained = model_refused && mgr->codex_boot_state("s") == "ready";
                } else {
                    answer(R"("result":{})");
                    r.op = "modelok";
                }
                break;
            case 7:
                if (state != "ready" || ask != "session/setModel" || s.stopped_by_person || roll(3) != 0) continue;
                if (!mgr->blank_slate("s").is_ok()) return 1;
                r.op = "stop";
                break;
            case 8: {
                if (state != "ready" || ask != "turn/start") continue;
                const std::string id = "t" + std::to_string(++turns);
                answer(R"("result":{"status":"accepted","turnId":")" + id + R"("})");
                say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":")" + id +
                    R"(","terminal":"completed"}})");
                r.op = "ends";
                break;
            }
            case 9: {
                if (state != "ready" || ask != "session/setModel" || roll(4) != 0) continue;
                // Separate the deadline from the polls that wait for and then attempt recovery.
                ask.clear();
                now += DriverSessionManager::kCodexBootStepTimeoutMs;
                (void)mgr->poll_session("s", 0, now += 10);
                const auto& after = *mgr->session("s");
                check_recovery = after.driver_down && after.open_turn == 0 && !after.queue.empty();
                r.op = "late";
                break;
            }
            case 10:
                if (state != "ready" || ask != "session/setModel" || s.stopped_by_person) continue;
                say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"own-)" +
                    std::to_string(++turns) + R"(","terminal":"completed"}})");
                r.op = "stray";
                break;
            case 11: {
                if (state == "none" || roll(12) != 0) continue;
                const auto old_pid = mgr->driver_pid("s");
                ask.clear();
                host.exit_all(1);
                for (int i = 0; i < 3; ++i) {
                    now += 1000;
                    r = poll(i == 0 ? "exits" : "exitpoll", old_pid, true);
                    if (i < 2) record(r);
                }
                break;
            }
        }
        if (two_asked) {
            std::fprintf(stderr, "a request was written before the one ahead of it was answered\n");
            return 1;
        }
        const bool deadline = r.op == "late";
        record(std::move(r));
        if (check_retained || deadline) poll_retained(false);
        if (check_recovery) poll_retained(true);
        ++selected;
    }

    std::ofstream f(argv[3]);
    const auto b = [](bool v) { return v ? "TRUE" : "FALSE"; };
    f << "------------------------- MODULE MuseHostTraceData -------------------------\n"
         "\\* Written by app/drivers/tests/muse_host_walk.cpp, for MuseHostTrace.tla.\n"
         "EXTENDS TLC\n"
      << "TraceMaxPrompts == " << prompts
      << "\nTraceCloseGrace == " << DriverSessionManager::kUpgradeEndGraceMs << "\nTrace == <<\n";
    std::map<std::string, int> kinds;
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& t = trace[i];
        f << "    [op |-> \"" << t.op << "\", ask |-> \"" << t.ask << "\", ready |-> " << b(t.ready) << ", alive |-> "
          << b(t.alive) << ", open |-> " << b(t.open) << ", told |-> " << b(t.told) << ", queue |-> " << t.queue
          << ", mode |-> " << b(t.mode) << ", same |-> " << b(t.same) << ", m |-> " << t.m << ", c |-> " << t.c
          << ", model |-> " << t.model << ", openWake |-> " << b(t.open_wake) << ", wakes |-> <<";
        for (std::size_t j = 0; j < t.wakes.size(); ++j) f << (j == 0 ? "" : ", ") << b(t.wakes[j]);
        f << ">>, recoveryClosing |-> " << b(t.recovery_closing) << ", stopped |-> " << b(t.stopped)
          << ", debt |-> [owed |-> " << b(t.after.owed) << ", work |-> " << b(t.after.work)
          << ", due |-> " << t.after.at_ms << ", wait |-> " << t.after.wait_ms
          << ", count |-> " << t.after.run << ", forget |-> " << t.after.forget_ms << "]"
          << ", poll |-> [now |-> " << t.poll_now << ", healthy |-> " << b(t.healthy)
          << ", exiting |-> " << b(t.exiting) << ", exitReady |-> " << b(t.exit_ready) << ", idle |-> " << b(t.idle)
          << ", workOwed |-> " << b(t.exit_poll.work_owed)
          << ", polled |-> " << b(t.exit_poll.polled) << ", down |-> " << b(t.exit_poll.down)
          << ", held |-> " << b(t.exit_poll.held) << ", reaping |-> " << b(t.exit_poll.reaping)
          << ", closing |-> " << b(t.exit_poll.closing) << ", failedStartLimit |-> " << b(t.exit_poll.failed_start_limit)
          << "]]" << (i + 1 < trace.size() ? ",\n" : "\n");
        ++kinds[t.op];
    }
    f << ">>\n=============================================================================\n";
    for (const auto& [k, v] : kinds) std::printf("%s %d\n", k.c_str(), v);
    std::printf("records %zu\n", trace.size());
    // Nearly every kind of step was met, or the walk says little.
    if (!closing_fixture && (selected < steps || kinds.size() < 9)) {
        std::fprintf(stderr, "a poor walk\n");
        return 1;
    }
    return 0;
}
