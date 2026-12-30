// A seeded walk over the real LiveCalls and the calls that stand in it, ProjectShell's and submit_broker_run's for
// nexus_ssh, with the real WalledProcessRunner and AsyncJobCoordinator beneath them,
// whose state after every step TLC checks against app/engine/models/EngineProjectShell.tla. The commands' processes
// are a set in this program (the runner's backend is a stand-in), so there is no process, thread, clock or sleep; the
// real ends of real processes are engine_project_shell_functional_test.cpp's and engine_shell_files_test.cpp's.
#include "app/engine/project_shell.h"
#include "app/broker/ssh_github.h"
#include "app/broker/toolkit.h"
#include "app/engine/broker_walled_run.h"
#include "core/tests/walk.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace cp = nexus::core::platform;

namespace {

[[noreturn]] void fail(const std::string& what) {
    std::fprintf(stderr, "engine_project_shell_walk: %s\n", what.c_str());
    std::exit(1);
}

class Wall final : public engine::SeatWallBuilder {
public:
    cp::Status wrap_seat_argv(const engine::SeatWallRequest& req, std::vector<std::string>&, std::vector<std::string>&,
                              std::vector<int>&) const override {
        if (!req.own_command || req.seat_name != "emma") fail("the command is not run as the AI's own, in its seat");
        return {};
    }
    cp::Status wrap_broker_argv(const engine::BrokerWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                                std::vector<int>&) const override {
        return {};
    }
};

struct Call {
    int conn = 0, of = 0;
    bool apart = false, ssh = false;
    int starts = 0;  // how often its command was started on the machine
    // What the walk supposes, only to choose steps the model allows: a wrong supposition fails the trace.
    bool undecided = false, dropped = false;
    std::set<std::string> alive;
    int told = 0;
    std::string said = "none";
};

struct Backend final : engine::WalledProcessBackend {
    std::function<void(int, const std::atomic<bool>&, const engine::WalledBackendCallbacks&, engine::WalledBackendOutcome&)> run;
    cp::Status execute(const engine::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&, std::uint64_t,
                       const std::atomic<bool>& cancel, const engine::WalledBackendCallbacks& cb,
                       engine::WalledBackendOutcome& out) override {
        if (prepared.own_command && (!prepared.whole_tree || !prepared.one_stream)) fail("the run would leave processes, or two streams");
        if (cancel.load() || !cb.register_live_cancel([] {})) {
            out.cancelled = true;
            return {};
        }
        run(std::atoi(prepared.argv.back().substr(5).c_str()), cancel, cb, out);
        cb.clear_live_cancel();
        return {};
    }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "answer" && args.faulty != "step") fail("unknown fault " + args.faulty);
    walk::Random random(args.seed);
    constexpr int kMaxCalls = 24;

    const fs::path base = fs::temp_directory_path() / ("nx_ps_walk_" + std::to_string(cp::current_process_id()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "project", ec);
    fs::create_directories(base / "state", ec);
    fs::create_directories(base / "broker", ec);
    fs::permissions(base / "broker", fs::perms::owner_all, ec);
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(p, e);
        }
    } cleanup{base};

    engine::AsyncJobCoordinator jobs(/*manual_executor=*/true);
    Wall wall;
    auto backend = std::make_shared<Backend>();
    engine::WalledRunnerConfig rc;
    rc.state_dir = (base / "state").string();
    rc.broker_root = fs::canonical(base / "broker").string();
    rc.wall_builder = &wall;
    rc.backend = backend;
    rc.seat_lookup = [&](std::string_view ai, engine::AsyncConnectionTag) -> std::optional<engine::WalledSeatConfig> {
        engine::WalledSeatConfig seat;
        seat.seat_name = std::string(ai);
        seat.session_id = "7";
        seat.rw_roots = {fs::canonical(base / "project").string()};
        return seat;
    };
    engine::WalledProcessRunner runner(jobs, rc);

    std::array<engine::AsyncConnectionTag, 3> tags{};
    std::array<bool, 3> open{};
    bool stopped = false, message = false;
    int now_on = 1, turn = 0;
    engine::LiveCalls::Config lc;
    lc.open_turn = [&](const std::string&) { return static_cast<std::uint64_t>(turn); };
    lc.message_waits = [&](const std::string&) { return message; };
    lc.own = [](const engine::LiveCalls::Call& call) { return call.request.rfind("s:", 0) != 0; };
    engine::LiveCalls live(jobs, lc);
    broker::OwnedWorkLedger ledger;
    engine::ProjectShell::Config sc;
    sc.state_dir = rc.state_dir;
    sc.login_home = "/home/person";
    sc.fixed_path = "/usr/bin:/bin";
    sc.connection = [&]() { return tags[static_cast<std::size_t>(now_on)]; };
    sc.session = [&](const std::string&, const std::string& id) {
        engine::ProjectShell::Session s;
        s.id = id;
        return std::optional<engine::ProjectShell::Session>(s);
    };
    engine::ProjectShell shell(runner, live, sc);

    std::vector<Call> calls(1);  // from 1
    std::vector<std::string> records;
    auto emit = [&](const std::string& op, int arg) {
        std::string told, said, alive, starts;
        for (std::size_t r = 1; r < calls.size(); ++r) {
            const std::string sep = r > 1 ? ", " : "";
            told += sep + std::to_string(calls[r].told);
            said += sep + "\"" + calls[r].said + "\"";
            std::string set;
            for (const std::string& k : calls[r].alive) set += (set.empty() ? "\"" : ", \"") + k + "\"";
            alive += sep + "{" + set + "}";
            starts += sep + std::to_string(calls[r].starts);
        }
        records.push_back("[op |-> \"" + op + "\", arg |-> " + std::to_string(arg) + ", listed |-> " +
                          std::to_string(live.size()) + ", jobs |-> " +
                          std::to_string(jobs.running_job_count() + jobs.queued_job_count()) + ", told |-> <<" + told +
                          ">>, said |-> <<" + said + ">>, alive |-> <<" + alive + ">>, starts |-> <<" + starts + ">>]");
    };
    auto caller_on = [&](int c) {
        broker::CallerContext caller;
        caller.ai_name = "emma";
        caller.owner = "pat";
        caller.session_id = "7";
        caller.is_child = c == 2;
        const auto& tag = tags[static_cast<std::size_t>(c)];
        caller.connection = std::to_string(tag.connection_id) + "." + std::to_string(tag.generation);
        return caller;
    };
    auto job_of = [](int r) {
        const std::string n = std::to_string(r);
        return std::string(16 - n.size(), '0') + n;
    };
    auto ask = [&](int c, bool ssh, bool apart) {
        const int r = static_cast<int>(calls.size());
        calls.emplace_back();
        calls.back().conn = c;
        calls.back().undecided = true;
        calls.back().of = turn;
        calls.back().apart = apart;
        calls.back().ssh = ssh;
        now_on = c;
        broker::CallerContext caller = caller_on(c);
        const std::string request = (apart ? "s:" : "i:") + std::to_string(r);
        const auto answer = [&calls, r](const broker::BrokerInfraResult& res) {
            Call& call = calls[static_cast<std::size_t>(r)];
            ++call.told;
            const std::string& t = res.text;
            const auto has = [&t](const char* words) { return t.find(words) != std::string::npos; };
            call.said = t.rfind("[nexus: interrupted", 0) == 0 ? has("continues running in the background") ? "left"
                                                                 : has("may or may not have started")        ? "unsure"
                                                                                                              : "interrupted"
                        : t.rfind("Exit 0", 0) == 0            ? "exit"
                        : t.rfind("Timed out", 0) == 0 || t.rfind("Running on", 0) == 0 ? "timeout"
                        : t.find("stopped") != std::string::npos || t.find("STOPPED") != std::string::npos ? "stopped"
                                                                                                           : "other: " + t;
        };
        if (ssh) {
            broker::BrokerRunPlan plan;
            plan.ready = true;
            plan.tool = "nexus_ssh";
            plan.action = "run";
            plan.target = "bench";
            plan.ssh_job = job_of(r);
            plan.timeout_seconds = 60;
            plan.timeout_ms = 90000;
            plan.spec.program = "/usr/bin/ssh";
            plan.spec.argv = {"/usr/bin/ssh", "bench", "call " + std::to_string(r)};
            caller.request = request;
            std::string why;
            const auto done = [&ledger, caller, plan, answer](const broker::CommandOutput& out) {
                answer(broker::finish_ssh(caller, plan, out, ledger));
            };
            if (!engine::submit_broker_run(runner, tags[static_cast<std::size_t>(c)], caller, plan, {}, done, why, &live)) {
                broker::BrokerInfraResult refused;
                refused.text = why;
                answer(refused);
            }
        } else {
            broker::JsonValue a = broker::JsonValue::make_object();
            a.set("command", broker::JsonValue::make_string("call " + std::to_string(r)));
            shell.call(caller, request, a, answer);
        }
        if (calls.back().told != 0) calls.back().undecided = false;
        emit(std::string(ssh ? "ssh" : "ask") + (apart ? "s" : ""), c);
    };
    // The person's message ends what it waits behind: what the walk supposes of it.
    auto for_message = [&](bool go) {
        const auto own = [](const Call& call) { return call.conn == 1 && !call.apart; };
        bool held = false;
        for (const Call& call : calls) held = held || (own(call) && call.told == 0 && !call.dropped);
        for (Call& call : calls) {
            if (go && held && (own(call) || (call.conn == 2 && call.of == turn))) call.undecided = false;
        }
    };

    int depth = 0;
    std::string how;  // the way the command that has just returned ended
    int which = 0;
    std::function<void()> step;
    auto begin = [&]() {
        how.clear();
        if (!jobs.run_next_manual_work() || how.empty()) return;  // nothing waits, or its call ended before it began
        const std::string op = how;
        emit(op, which);
    };
    const auto full = [&]() { return static_cast<int>(records.size()) > args.steps; };
    backend->run = [&](int r, const std::atomic<bool>& cancel, const engine::WalledBackendCallbacks& cb,
                       engine::WalledBackendOutcome& out) {
        auto me = [&]() -> Call& { return calls[static_cast<std::size_t>(r)]; };
        const bool ssh = me().ssh;
        const auto starts = [&]() {
            ++me().starts;
            cb.on_raw_chunk(engine::WalledStreamKind::Stdout, "nexus-job-started " + job_of(r) + "\n");
        };
        out.launched = true;
        me().alive = {"leader"};
        ++depth;
        emit("begin", r);
        for (;;) {
            if (cancel.load()) {
                me().alive.clear();
                out.cancelled = true;
                how = "end";
                break;
            }
            const unsigned pick = full() ? 0 : random.below(10);
            if (pick == 0) {
                for (const char* k : {"leader", "group"}) me().alive.erase(k);
                if (ssh) {
                    if (me().starts == 0) starts();
                    cb.on_raw_chunk(engine::WalledStreamKind::Stdout, "nexus-job-exit " + job_of(r) + " 0 0\n");
                }
                out.exit_code = 0;
                how = "exit";
                break;
            }
            if (pick == 1) {
                me().alive.clear();
                out.timed_out = true;
                how = "deadline";
                break;
            }
            if (pick <= 3 && ssh) {
                if (me().starts == 0) {
                    starts();
                    emit("starts", r);
                }
                continue;
            }
            if (pick <= 3) {
                const char* k = pick == 2 ? "group" : "away";
                if (me().alive.insert(k).second) emit(k, r);
                continue;
            }
            step();
        }
        --depth;
        if (how != "end") me().undecided = false;
        which = r;
    };
    step = [&]() {
        const auto undecided = [&]() {
            std::vector<int> out;
            for (std::size_t r = 1; r < calls.size(); ++r) {
                if (calls[r].undecided) out.push_back(static_cast<int>(r));
            }
            return out;
        }();
        const int c = 1 + static_cast<int>(random.below(2));
        const std::size_t ci = static_cast<std::size_t>(c);
        switch (random.below(18)) {
            case 0:
            case 1:
            case 2:
            case 3:
            case 4:
                if (!open[ci]) {
                    tags[ci] = jobs.open_connection(static_cast<std::uint64_t>(c));
                    open[ci] = true;
                    emit("open", c);
                } else if (static_cast<int>(calls.size()) <= kMaxCalls) {
                    const bool ssh = random.below(2) == 0;
                    ask(c, ssh, c == 1 && random.below(3) == 0);
                }
                return;
            case 5:
            case 6:
            case 7:
                if (depth < 3) begin();
                return;
            case 8:
            case 9:
                (void)jobs.drain_completions();
                emit("deliver", 0);
                return;
            case 10:
                if (random.below(2) == 0 && open[ci]) {
                    jobs.on_connection_closed(static_cast<std::uint64_t>(c));
                    open[ci] = false;
                    for (Call& call : calls) {
                        if (call.conn != c) continue;
                        call.undecided = false;
                        call.dropped = call.dropped || call.told == 0;
                    }
                    emit("close", c);
                }
                return;
            case 11: {
                if (undecided.empty()) return;
                const int r = undecided[random.below(static_cast<unsigned>(undecided.size()))];
                const Call& call = calls[static_cast<std::size_t>(r)];
                shell.cancel(caller_on(call.conn), (call.apart ? "s:" : "i:") + std::to_string(r));
                calls[static_cast<std::size_t>(r)].undecided = false;
                emit("giveup", r);
                return;
            }
            case 12:
                message = !message;
                emit("message", message ? 1 : 0);
                return;
            case 13:
            case 14: {
                live.look();
                for_message(message);
                emit("look", 0);
                return;
            }
            case 15:
                (void)live.end("7");
                for_message(true);
                emit("press", 0);
                return;
            case 16:
                ++turn;
                emit("turn", 0);
                return;
            default:
                if (!stopped) {
                    jobs.on_ai_stopped("emma");
                    for (Call& call : calls) call.undecided = false;
                } else {
                    jobs.on_ai_resumed("emma");
                }
                stopped = !stopped;
                emit(stopped ? "stop" : "resume", 0);
                return;
        }
    };

    emit("start", 0);
    if (args.faulty == "step") {
        emit("deliver", 0);
        while (!full()) emit("end", 1);  // of a call never asked
    } else {
        for (int guard = 0; !full() && guard < 100000; ++guard) step();
    }
    if (args.faulty == "answer") {
        Call* one = nullptr;
        for (Call& call : calls) {
            if (call.told == 1) one = &call;
        }
        if (one == nullptr) fail("the walk gave no answer to give twice");
        ++one->told;
        (void)jobs.drain_completions();
        emit("deliver", 0);
    }
    jobs.shutdown();
    return walk::write(args.out, "EngineProjectShellTraceData", records, "") ? 0 : 1;
}
