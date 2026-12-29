// A seeded walk of the real DriverSessionManager over a Muse host's start and the model a prompt runs on, for
// models/MuseHostTrace.tla. The mock process stands in for Muse: it keeps the request it was given and answers it when the
// walk says so. Every record is the code's own state after the step.
// Usage: walk <seed> <steps> <out.tla> [--faulty-<fault>]. Faults, in what the stand-in is given: unasked, a notice
// initialized that never reached it; oldmodel, session/setModel names another model.
#include "json.h"
#include "recovery_walk_probe.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

struct Record {
    std::string op, ask;
    bool ready = false, alive = false, open = false, told = false, mode = false, same = false;
    std::size_t queue = 0, wakes = 0;
    bool wake_head = false, recovery_closing = false;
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
    std::uint64_t rng = std::strtoull(argv[1], nullptr, 10) * 0x9e3779b97f4a7c15ULL + 1;
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string faulty = argc > 4 ? std::string(argv[4]).substr(sizeof("--faulty-") - 1) : "";
    if (!faulty.empty() && faulty != "unasked" && faulty != "oldmodel") return 2;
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
        r.wakes = static_cast<std::size_t>(std::count_if(s.queue.begin(), s.queue.end(),
                                                       [](const auto& prompt) { return prompt.is_wake; }));
        r.wake_head = !s.queue.empty() && s.queue.front().is_wake;
        r.recovery_closing = DriverRecoveryWalkProbe::recovery_closing(*mgr, "s");
        r.stopped = s.stopped_by_person;
        r.after = DriverRecoveryWalkProbe::read(*mgr, "s").recovery;
        r.told = r.alive && told;
        r.ask = r.alive ? ask : "";
        r.model = ask_model;
        trace.push_back(std::move(r));
    };

    std::size_t selected = 0;
    for (std::size_t tries = 0; selected < steps && tries < steps * 60; ++tries) {
        Record r;
        const std::string state(mgr->codex_boot_state("s"));
        const SessionSnapshot& s = *mgr->session("s");
        // The recovery window can expire on the first poll of a response, including a two-poll timeout.
        r.healthy = !s.driver_down && !s.last_turn_errored;
        r.poll_now = now + 10;
        const bool starting = state != "none" && state != "ready";
        switch (roll(12)) {
            case 0:
                if (state != "none" && s.queue.size() >= 3) continue;
                if (!mgr->submit_prompt("s", "prompt " + std::to_string(++prompts), nullptr, false, now += 10).is_ok()) {
                    std::fprintf(stderr, "a prompt was refused\n");
                    return 1;
                }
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
            case 9:
                if (state != "ready" || ask != "session/setModel" || roll(4) != 0) continue;
                // Its 45 s pass. The answer that never came is not asked for again.
                ask.clear();
                now += DriverSessionManager::kCodexBootStepTimeoutMs;
                r.poll_now = now + 10;
                for (int i = 0; i < 2; ++i) (void)mgr->poll_session("s", 0, now += 10);
                r.op = "late";
                break;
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
                    r.exit_poll = DriverRecoveryWalkProbe::read(*mgr, "s");
                    r.poll_now = now;
                    r.healthy = !r.exit_poll.down && !mgr->session("s")->last_turn_errored;
                    r.exiting = r.exit_poll.pid == old_pid;
                    // exit_all affects only the old mock, whose reads drain through EOF after exit.
                    r.exit_ready = r.exiting;
                    r.idle = mgr->session("s")->child_count == 0;
                    (void)mgr->poll_session("s", 0, now);
                    r.op = i == 0 ? "exits" : "exitpoll";
                    if (i < 2) record(r);
                }
                break;
            }
        }
        if (two_asked) {
            std::fprintf(stderr, "a request was written before the one ahead of it was answered\n");
            return 1;
        }
        record(std::move(r));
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
          << ", model |-> " << t.model << ", wakes |-> " << t.wakes << ", wakeHead |-> " << b(t.wake_head)
          << ", recoveryClosing |-> " << b(t.recovery_closing) << ", stopped |-> " << b(t.stopped)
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
    if (selected < steps || kinds.size() < 9) {
        std::fprintf(stderr, "a poor walk\n");
        return 1;
    }
    return 0;
}
