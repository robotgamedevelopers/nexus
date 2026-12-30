// A seeded walk over the real LiveCalls and the calls that stand in it, ProjectShell's and submit_broker_run's for
// nexus_ssh, with the real WalledProcessRunner and AsyncJobCoordinator beneath them,
// whose state after every step TLC checks against app/engine/models/EngineProjectShell.tla. The commands' processes
// are a set in this program (the runner's backend is a stand-in), so there is no process, thread, clock or sleep; a
// nexus_ssh call reads its fleet first (submit_fleet_read), and the walk goes on where the code can be come upon: between the
// read and the command, as the program is started, and when it is over and its worker has not said so. A walk that did not end
// a call in each of these, nor had one given up after it was decided, tries again: it would pass for the wrong reason. The
// real ends of real processes are engine_project_shell_functional_test.cpp's and engine_shell_files_test.cpp's.
#include "app/engine/project_shell.h"
#include "app/broker/ssh_github.h"
#include "app/broker/toolkit.h"
#include "app/engine/broker_walled_run.h"
#include "app/engine/jobs_store.h"
#include "core/tests/walk.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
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
    bool unread = false, closed = false, stopped = false;
    std::string at = "reading";  // a nexus_ssh call's place, where it can be come upon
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
        if (cancel.load()) fail("a run that was ended was started all the same");
        run(std::atoi(prepared.argv.back().substr(5).c_str()), cancel, cb, out);
        if (!out.launched) return cp::Status{cp::Code::os, 0, "the program could not be started"};
        return {};
    }
};

// nova-config, as a call's read of the fleet runs it.
struct Registry final : broker::ProcessRunner {
    std::function<void()> ran;
    broker::CommandOutput run(const broker::CommandSpec&, int, std::string_view) override {
        ran();
        broker::CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = R"({"items":[]})";
        return out;
    }
};

// Whether the walk from `seed` did what it is about, and was written.
bool walk_from(const walk::Args& args, unsigned seed) {
    walk::Random random(seed);
    constexpr int kMaxCalls = 48;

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
    // The ledger is the server's own, which takes nothing for a stopped AI.
    nexus::app::jobs::ManualClock clock;
    nexus::app::jobs::AuditLog audit(clock);
    nexus::app::jobs::OwnedLedger owned(clock, audit);
    engine::StoredOwnedWork stored(owned, clock, [&](const std::string&) { return stopped; });
    broker::OwnedWorkLedger ledger;
    ledger.set_host(&stored);
    int forgotten = 0;  // the server's log
    lc.log = [&](const std::string&) { ++forgotten; };
    engine::LiveCalls live(jobs, lc);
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
    std::map<std::string, int> reached;  // calls ended at each place, and given up after they were decided
    std::vector<std::string> records;
    auto job_of = [](int r) {
        const std::string n = std::to_string(r);
        return std::string(16 - n.size(), '0') + n;
    };
    std::string how;  // the way the command that has just returned ended
    int which = 0;
    auto emit = [&](const std::string& op, int arg) {
        std::string told, said, alive, starts, kept;
        std::vector<int> notes(calls.size(), 0);
        for (const broker::OwnedWorkItem& note : ledger.list("emma")) {
            for (std::size_t r = 1; r < calls.size(); ++r) notes[r] += note.what.find("job " + job_of(static_cast<int>(r))) != std::string::npos ? 1 : 0;
        }
        for (std::size_t r = 1; r < calls.size(); ++r) {
            const std::string sep = r > 1 ? ", " : "";
            told += sep + std::to_string(calls[r].told);
            said += sep + "\"" + calls[r].said + "\"";
            std::string set;
            for (const std::string& k : calls[r].alive) set += (set.empty() ? "\"" : ", \"") + k + "\"";
            alive += sep + "{" + set + "}";
            starts += sep + std::to_string(calls[r].starts);
            kept += sep + std::to_string(notes[r]);
        }
        records.push_back("[op |-> \"" + op + "\", arg |-> " + std::to_string(arg) + ", listed |-> " +
                          std::to_string(live.size()) + ", jobs |-> " +
                          std::to_string(jobs.running_job_count() + jobs.queued_job_count()) + ", told |-> <<" + told +
                          ">>, said |-> <<" + said + ">>, alive |-> <<" + alive + ">>, starts |-> <<" + starts + ">>, kept |-> <<" + kept + ">>]");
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
    // A call is ended: where it stood is what the walk is about.
    auto ended = [&](Call& call) {
        if (call.undecided && call.ssh) ++reached[call.at];
        call.undecided = false;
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
                        : has("could not be started")          ? "failed"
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
            plan.keep_job = broker::ssh_job_keeper(ledger, caller, plan);
            const auto done = [&ledger, caller, plan, answer](const broker::CommandOutput& out) {
                answer(broker::finish_ssh(caller, plan, out, ledger));
            };
            const auto say = [answer](const std::string& text) {
                broker::BrokerInfraResult res;
                res.text = text;
                answer(res);
            };
            // As McpServer: the fleet is read, and then the command is submitted.
            const auto submit = [&runner, &live, &calls, r, tag = tags[static_cast<std::size_t>(c)], caller, plan, done,
                                 say](const broker::FleetSnapshot& snap) {
                if (snap.call_ended) return say(broker::kProjectShellInterrupted);
                if (snap.why.find("STOPPED") != std::string::npos) return say(snap.why);
                calls[static_cast<std::size_t>(r)].at = "queued";
                std::string why;
                if (!engine::submit_broker_run(runner, tag, caller, plan, {}, done, why, &live)) say(why);
            };
            engine::BrokerFleetRead with;
            const auto registry = std::make_shared<Registry>();
            registry->ran = [&how, &which, r] {
                how = "read";
                which = r;
            };
            with.registry_runner = registry;
            with.key_types = std::make_shared<std::set<std::string>>(std::set<std::string>{"ssh-ed25519"});
            with.key_types_mu = std::make_shared<std::mutex>();
            broker::BrokerDirectory dir;
            dir.nova_bin_dir = "/fake/nova/bin";
            std::string why;
            if (!engine::submit_fleet_read(jobs, tags[static_cast<std::size_t>(c)], caller, "bench", dir, {}, with, submit, why, &live)) say(why);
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
            if (go && held && (own(call) || (call.conn == 2 && call.of == turn))) ended(call);
        }
    };

    int depth = 0;
    std::function<void()> step, toggle_stop;
    auto begin = [&]() {
        how.clear();
        if (!jobs.run_next_manual_work() || how.empty()) return;  // nothing waits, or its call ended before it began
        const std::string op = how;
        const int r = which;
        if (op == "read") calls[static_cast<std::size_t>(r)].at = "read";
        emit(op, r);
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
        ++depth;
        // The walk's other steps, where the code can be come upon.
        const auto meanwhile = [&] {
            for (unsigned n = full() ? 0 : random.below(4); n > 0; --n) step();
            if (args.seed % 2 == 0 && !full() && !stopped && random.below(3) == 0) toggle_stop();
        };
        if (ssh) {
            me().at = "launching";
            emit("launch", r);
            meanwhile();
            if (!cancel.load() && !full() && random.below(6) == 0) {
                --depth;
                me().undecided = false;
                how = "fails";
                which = r;
                return;
            }
        }
        out.launched = true;
        const bool goes = cb.register_live_cancel([] {});
        if (goes) {
            me().at = "running";
            me().alive = {"leader"};
            emit("begin", r);
        } else {
            out.cancelled = true;
            how = "end";
        }
        while (goes) {
            if (cancel.load()) {
                me().alive.clear();
                out.cancelled = true;
                how = "end";
                break;
            }
            if (args.seed % 2 == 0 && ssh && !full() && !stopped && random.below(6) == 0) {
                toggle_stop();
                continue;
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
        cb.clear_live_cancel();
        if (ssh && how != "end") {
            me().at = "returning";
            me().alive.clear();
            emit(std::string(how), r);
            meanwhile();
            how = cancel.load() ? "end" : "publish";
        }
        --depth;
        if (how != "end") me().undecided = false;
        which = r;
    };
    // The harness gives a call up.
    auto give_up = [&](int r) {
        Call& call = calls[static_cast<std::size_t>(r)];
        shell.cancel(caller_on(call.conn), (call.apart ? "s:" : "i:") + std::to_string(r));
        if (call.ssh && !call.undecided) ++reached[call.told == 0 ? "given up when ended" : "given up when answered"];
        if (call.stopped && call.told == 1 && !stopped && call.starts > 0) ++reached["given up after a stop and its end"];
        ended(call);
        call.unread = true;
        emit("giveup", r);
    };
    toggle_stop = [&] {
        if (!stopped) {
            // As the person's /stop: what the ledger has goes, and then the jobs.
            for (const auto& entry : std::vector<nexus::app::jobs::OwnedEntry>(owned.entries())) (void)owned.release(entry.owner, entry.id);
            live.forget("emma");
            jobs.on_ai_stopped("emma");
            for (Call& call : calls) {
                if (call.ssh && !call.stopped) {
                    ++reached["stopped: " + (call.undecided ? call.at : std::string(call.told == 1 ? "answered" : call.dropped ? "gone" : "ended"))];
                }
                call.stopped = true;
                ended(call);
            }
        } else {
            jobs.on_ai_resumed("emma");
        }
        stopped = !stopped;
        emit(stopped ? "stop" : "resume", 0);
    };
    step = [&]() {
        // What the harness can still give up: a call it has no answer to, or one of nexus_ssh whose answer is on its way.
        const auto waited_for = [&]() {
            std::vector<int> out;
            for (std::size_t r = 1; r < calls.size(); ++r) {
                const Call& call = calls[r];
                if (!call.unread && !call.closed && (call.told == 0 || call.ssh)) out.push_back(static_cast<int>(r));
            }
            return out;
        }();
        const int c = 1 + static_cast<int>(random.below(2));
        const std::size_t ci = static_cast<std::size_t>(c);
        switch (random.below(32)) {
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
                        ended(call);
                        call.closed = true;
                        call.dropped = call.dropped || call.told == 0;
                    }
                    emit("close", c);
                }
                return;
            case 11: {
                if (waited_for.empty()) return;
                give_up(waited_for[random.below(static_cast<unsigned>(waited_for.size()))]);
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
            case 17:
                toggle_stop();
                return;
            case 18:
            case 19:
            case 20:
                (void)jobs.drain_completions();
                emit("deliver", 0);
                return;
            default:
                // An even seed's walk is about the stop: it comes often, and is soon over.
                if (args.seed % 2 == 0 && random.below(stopped ? 2 : 6) == 0) return toggle_stop();
                if (args.seed % 2 == 0 && !stopped && random.below(4) == 0) {
                    for (const int r : waited_for) {
                        const Call& call = calls[static_cast<std::size_t>(r)];
                        if (call.stopped && call.told == 1 && call.starts > 0) return give_up(r);
                    }
                }
                if (depth < 3) begin();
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
    if (args.faulty.empty()) {
        std::string said;
        const std::vector<const char*> ends = {"read", "launching", "running", "returning", "given up when ended", "given up when answered"};
        const std::vector<const char*> stops = {"stopped: read",      "stopped: launching", "stopped: running", "stopped: returning",
                                                "stopped: ended",     "stopped: answered",  "stopped: gone",    "given up after a stop and its end"};
        for (const char* place : args.seed % 2 == 1 ? ends : stops) {
            if (reached[place] == 0) return false;
            said += std::string(said.empty() ? "" : ", ") + place + " " + std::to_string(reached[place]);
        }
        std::printf("calls ended: %s; %d jobs forgotten\n", said.c_str(), forgotten);
    }
    if (!walk::write(args.out, "EngineProjectShellTraceData", records, "")) fail("the trace could not be written");
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "answer" && args.faulty != "step") fail("unknown fault " + args.faulty);
    for (unsigned attempt = 0; attempt < 5000; ++attempt) {
        if (walk_from(args, args.seed * 10000 + attempt)) return 0;
    }
    fail("no walk came upon a call at every place: read, launching, running, returning, given up when ended and when answered (an even seed: stopped at each)");
}
