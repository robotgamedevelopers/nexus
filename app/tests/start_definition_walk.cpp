// Seeded trace walk binding app/engine/models/StartDefinition.tla to the real DriverSessionManager on a mock process
// host (no process, clock or thread; an in-memory store). The walk is the engine's part: it takes the wanting starts,
// puts each read out as the engine does (a job of the server's on the real AsyncJobCoordinator, whose AI the person's
// stop stops there too) and lands their definitions, also when nobody waits any more. After every step it records the
// manager's own state.
//
// Faults (--faulty-KIND): extra-spawn records one more spawn than the host made, at the first landing (Matches must
// refuse it); disabled-step records a take when no start wants one (the trace must deadlock).
// Seed 0 is the directed cancelled-turn power cut. Its reverse records the old model's extra wake at reopen.
#include "app/drivers/sessions.h"
#include "app/engine/async_jobs.h"
#include "walk.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace drv = nexus::app::drivers;
namespace st = nexus::app::store;
namespace engine = nexus::app::engine;
namespace fs = std::filesystem;
using Wait = drv::DriverSessionManager::DefinitionWait;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    constexpr unsigned kSubmit = 0, kTake = 4, kLand = 7, kStop = 11, kReopen = 16;
    constexpr std::array cancelled_reopen = {kSubmit, kTake, kLand, kStop, kSubmit, kReopen, kTake, kLand};
    const bool directed = args.seed == 0;
    if (directed && args.steps != static_cast<int>(cancelled_reopen.size())) return 2;
    if (!args.faulty.empty() && args.faulty != "extra-spawn" && args.faulty != "disabled-step" &&
        args.faulty != "ends-stays-down" && !(directed && args.faulty == "cancelled-reopen-wake")) {
        std::fprintf(stderr, "start_definition_walk: unknown fault '%s'\n", args.faulty.c_str());
        return 1;
    }
    const fs::path root = fs::current_path() / "start-definition-walk";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "work", ec);

    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(mem, "start-definition", st::OpenOptions{}, store).is_ok()) return 1;
    std::unique_ptr<drv::DriverSessionManager> mgr;
    int sent = 0;
    bool untold = false;
    std::string last_prompt;
    std::uint64_t prompt_id = 0;
    // Grok, whose instructions ride its conversation's first prompt.
    drv::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        drv::JsonValue doc;
        if (!drv::parse_json(line, doc).is_ok()) return {};
        const std::string method = doc.get_str("method").value_or("");
        if (method == "session/new" || method == "session/load") {
            return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(doc.get_u64("id").value_or(0)) +
                    ",\"result\":{\"sessionId\":\"walk-conversation\"}}"};
        }
        if (method != "session/prompt") return {};
        ++sent;
        if (directed) last_prompt = std::string(line);
        prompt_id = doc.get_u64("id").value_or(0);
        if (mgr->session("s1")->instructions_carried && line.find("You are a made-up AI.") == std::string_view::npos)
            untold = true;
        return {};
    });
    // The server's next process: over nothing, or handed the running driver by a swap.
    const auto open = [&](const std::map<std::string, drv::HandoverProcessState>& live = {}) {
        mgr.reset();
        const drv::Status opened =
            live.empty() ? drv::DriverSessionManager::open(*store, host, "guid-walk", root.string(), mgr)
                         : drv::DriverSessionManager::open_for_swap(*store, host, "guid-walk", root.string(), live, mgr);
        if (!opened.is_ok()) return false;
        mgr->set_wall_wrapper([](const drv::SessionConfig&, const drv::HarnessLaunchOptions&, std::vector<std::string>& a,
                                 std::vector<int>&) {
            a.insert(a.begin(), {"/test/wall-exec", "--"});
            return drv::Status::ok();
        });
        mgr->set_definition_required([](const std::string&) { return true; });
        return true;
    };
    if (!open()) return 1;
    engine::AsyncJobCoordinator jobs(/*manual_executor=*/true);
    const auto conn = jobs.open_connection(1);
    std::string answer;  // the last read's
    drv::SessionConfig cfg;
    cfg.session_id = "s1";
    cfg.ai_name = "example-ai";
    cfg.harness = drv::Harness::Grok;
    cfg.binary = "/bin/example-grok";
    cfg.account_home = (root / "account").string();
    cfg.include_project_tools = false;
    cfg.project_dir = (root / "work").string();
    if (!mgr->create_or_update_session(cfg).is_ok()) return 1;

    std::vector<std::string> records;
    int extra = 0;
    std::uint64_t now = 1000;
    bool handed_over = false;  // by the step before
    bool fault_reached = false;
    auto snap = [&]() -> const drv::SessionSnapshot& { return *mgr->session("s1"); };
    auto emit = [&](const char* op) {
        for (int i = 0; i < 4; ++i) (void)mgr->poll_session("s1", 0, now);  // the driver's own answers are read
        const Wait w = mgr->definition_wait("s1");
        const auto& s = snap();
        const bool stale_down = args.faulty == "ends-stays-down" && !fault_reached &&
                                std::string_view(op) == "ends" && w == Wait::Wanted && !s.driver_down;
        const bool extra_wake = args.faulty == "cancelled-reopen-wake" && std::string_view(op) == "reopen";
        if (stale_down || extra_wake) fault_reached = true;
        records.push_back(std::string("[op |-> \"") + op + "\", wait |-> \"" +
                          (w == Wait::None ? "none" : w == Wait::Wanted ? "wanted" : w == Wait::Loading ? "loading" : "fresh") +
                          "\", alive |-> " + walk::boolean(s.driver_alive) + ", down |-> " + walk::boolean(s.driver_down || stale_down) +
                          ", stopped |-> " + walk::boolean(s.stopped_by_person) + ", turn |-> " +
                          walk::boolean(s.open_turn != 0) + ", q |-> " + std::to_string(s.queue.size() + extra_wake) + ", sent |-> " +
                          std::to_string(sent) + ", spawns |-> " +
                          std::to_string(static_cast<int>(host.spawned_specs().size()) + extra) + ", owed |-> " +
                          walk::boolean(s.instructions_owed) + ", carried |-> " + walk::boolean(s.instructions_carried) + ", untold |-> " + walk::boolean(untold) + "]");
    };
    drv::CommittedInstructionsResult good;
    good.prompt_text = "You are a made-up AI.";
    good.commit_sha = std::string(40, 'a');

    // The read out for the start that waits, answered on the loop: false when a stop of the AI ended it.
    const auto answered = [&] {
        while (jobs.run_next_manual_work()) (void)jobs.drain_completions();
        (void)jobs.drain_completions();
        return answer == "read";
    };

    walk::Random rnd(args.seed);
    int idle = 0;
    emit("init");
    while (static_cast<int>(records.size()) < args.steps + 1 && idle < 2000) {
        const std::size_t had = records.size();
        const Wait w = mgr->definition_wait("s1");
        now += 10;
        if (args.faulty == "disabled-step" && !fault_reached && records.size() > 3 && w != Wait::Wanted) {
            fault_reached = true;
            emit("take");
            continue;
        }
        // The rare path on purpose: a driver that owes its conversation the definition is often handed over, then
        // prompted, and a turn that carries it is often cut.
        unsigned pick = directed ? cancelled_reopen[had - 1] : rnd.below(23);
        if (!directed && snap().instructions_owed && snap().driver_alive && snap().open_turn == 0 && rnd.below(2) == 0)
            pick = handed_over ? kSubmit : 17;
        if (!directed && snap().instructions_carried && rnd.below(3) == 0) pick = 22;
        handed_over = false;
        switch (pick) {
            case kSubmit:
            case 1:
            case 2:
            case 3: {
                const std::string prompt = directed ? (snap().stopped_by_person ? "replacement prompt" : "cancelled opening")
                                                    : "p" + std::to_string(now);
                if (!mgr->submit_prompt("s1", prompt, nullptr, false, now).is_ok()) return 1;
                jobs.on_ai_resumed(cfg.ai_name);
                emit("submit");
                break;
            }
            case kTake:
            case 5:
            case 6:
                if (w != Wait::Wanted) break;
                if (mgr->take_wanted_definitions() != std::vector<std::string>{"s1"}) return 1;
                {
                    engine::AsyncJobSpec job;
                    job.ai_name = engine::server_job_owner(cfg.ai_name);
                    job.conn = conn;
                    job.tool_name = "registry_definition";
                    job.work = [](const std::atomic<bool>&) { return std::string("read"); };
                    job.on_reply = [&answer](std::string reply) { answer = std::move(reply); };
                    job.make_stop_reply = [] { return std::string("stopped"); };
                    answer.clear();
                    if (!jobs.submit(std::move(job)).ok())
                        (void)mgr->definition_landed("s1", drv::Status::refused("not taken"), {}, now);
                }
                emit("take");
                break;
            case kLand:
            case 8:
            case 9:
                if (w != Wait::Loading && rnd.below(4) != 0) break;  // mostly the answer somebody waits on
                if (w == Wait::Loading && !answered()) {
                    (void)mgr->definition_landed("s1", drv::Status::refused("ended"), {}, now);
                } else if (!mgr->definition_landed("s1", drv::Status::ok(), good, now).is_ok()) {
                    return 1;
                }
                if (args.faulty == "extra-spawn" && !fault_reached) {
                    fault_reached = true;
                    extra = 1;
                }
                emit("ok");
                break;
            case 10:
                (void)mgr->definition_landed("s1", drv::Status::refused("made up"), {}, now);
                emit("refused");
                break;
            case kStop:
                if (!mgr->blank_slate("s1").is_ok()) return 1;
                jobs.on_ai_stopped(cfg.ai_name);
                emit("stop");
                break;
            case 12:
            case 13:
            case 14:
                if (snap().open_turn == 0) break;
                host.enqueue_stdout_all("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(prompt_id) +
                                        ",\"result\":{\"stopReason\":\"end_turn\"}}");
                if (!mgr->poll_session("s1", 0, now).is_ok()) return 1;
                emit("turn");
                break;
            case 15:
                if (!mgr->restart_driver("s1", now).is_ok()) return 1;
                jobs.on_ai_stopped(cfg.ai_name);  // after the start, as the engine's loop does it
                emit("restart");
                break;
            case kReopen:
                if (directed) {
                    if (sent != 1 || snap().open_turn == 0 || snap().stopped_by_person ||
                        snap().stopped_open_turn != snap().open_turn) {
                        std::fprintf(stderr, "start_definition_walk: the cancelled turn was not open when power was lost\n");
                        return 1;
                    }
                    mem.kill();
                    mgr.reset();
                    store.reset();
                    mem.clean_reboot();
                    if (!st::Store::open(mem, "start-definition", st::OpenOptions{}, store).is_ok()) return 1;
                }
                // The first poll only says that the old driver is gone; the next starts what waited (restart.cpp).
                if (!open() || !mgr->poll_session("s1", 0, now).is_ok() || !mgr->poll_session("s1", 0, now).is_ok()) return 1;
                if (directed && (snap().queue.size() != 1 || snap().queue.front().is_wake ||
                                 snap().queue.front().text != "replacement prompt" || sent != 1)) {
                    std::fprintf(stderr, "start_definition_walk: reopen must owe only the replacement prompt\n");
                    return 1;
                }
                emit("reopen");
                break;
            case 17:
            case 18:
            case 19:
            case 20: {
                if (!snap().driver_alive || snap().open_turn != 0) break;
                std::map<std::string, drv::HandoverProcessState> live;
                if (!mgr->detach_session_for_handover("s1", live["s1"]).is_ok() || !open(live)) return 1;
                handed_over = true;
                emit("handover");
                break;
            }
            case 21:
                if (!mgr->clear_session_context("s1").is_ok()) return 1;
                emit("clear");
                break;
            default:
                if (snap().driver_alive) {
                    if (!mgr->handle_driver_crash("s1", "the walk ends it").is_ok()) return 1;
                    emit("ends");
                } else {
                    if (!mgr->start_driver("s1").is_ok()) return 1;
                    emit("start");
                }
        }
        if (directed && records.size() == had) return 1;
        idle = records.size() == had ? idle + 1 : 0;
    }
    if (directed && (sent != 2 || last_prompt.find("replacement prompt") == std::string::npos ||
                     last_prompt.find("cancelled opening") != std::string::npos)) {
        std::fprintf(stderr, "start_definition_walk: the replacement must be the only prompt sent after reopen\n");
        return 1;
    }
    if (!args.faulty.empty() && !fault_reached) {
        std::fprintf(stderr, "start_definition_walk: fault '%s' was never reached\n", args.faulty.c_str());
        return 1;
    }
    mgr.reset();
    jobs.shutdown();
    fs::remove_all(root, ec);
    return walk::write(args.out, "StartDefinitionTraceData", records, "") ? 0 : 1;
}
