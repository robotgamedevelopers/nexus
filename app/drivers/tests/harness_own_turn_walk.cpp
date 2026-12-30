// A seeded walk of the real DriverSessionManager over the turns Codex and Muse begin themselves and the results of
// Codex's agents, for models/HarnessOwnTurnTrace.tla: Codex on an odd seed, Muse on an even one. Every record is the
// code's own state after the step.
// Usage: walk <seed> <steps> <out.tla> [--faulty-<fault>]. Faults, in what the code is given to read: unread, the
// harness's word that it begins a turn itself; noend, the end of a Codex agent's turn.
// The lostcancel fault removes one observed cancellation from the trace only.
#include "rpc_rig.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>

namespace {

using namespace nexus::app::drivers;

struct Record {
    std::string op, open;
    bool unsent = false, end_waits = false, stopped = false, hold = false, mine_in = false, own_runs = false;
    std::size_t queued = 0, agents = 0;
    std::set<int> held, shown, gave, cancelled;
};

std::set<int> numbers_after(const std::string& word, const std::string& text) {
    std::set<int> out;
    for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + word.size()))
        out.insert(std::atoi(text.c_str() + at + word.size()));
    return out;
}

std::string set_tla(const std::set<int>& s) {
    std::string out = "{";
    for (int v : s) out += (out.size() > 1 ? ", " : "") + std::to_string(v);
    return out + "}";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string faulty = argc > 4 ? std::string(argv[4]).substr(sizeof("--faulty-") - 1) : "";
    if (!faulty.empty() && faulty != "lostcancel" && faulty != "unread" && faulty != "noend") return 2;
    rpc_rig::Dice dice(seed);
    const bool codex = seed % 2 == 1;
    rpc_rig::Rig r(codex ? Harness::Codex : Harness::Muse, "harness-own-turn-walk");
    if (!r.ok) {
        std::fprintf(stderr, "the stand-in's session did not open\n");
        return 1;
    }

    enum class Run { None, Mine, Own, Joined };
    Run run = Run::None;
    std::string runs_id;  // the turn that runs
    int own = 0, mine = 0, prompts = 0, agents = 0, ended = 0;
    std::uint64_t stopped_turn = 0;  // the turn open at the last stop
    std::size_t begun = 0;  // of r.starts, the prompts the harness has begun or refused
    std::vector<Record> trace;
    bool mutated = false;
    int fresh_drivers = 0;
    std::set<int> gone;  // agents that ended with a stopped driver, or whose results did
    const auto record = [&](const char* op) {
        const SessionSnapshot& s = r.snap();
        const HarnessAdapter& a = r.adapter();
        Record rec;
        rec.op = op;
        rec.open = s.open_turn == 0 ? "none" : s.open_turn_is_wake ? "wake" : "prompt";
        rec.unsent = a.prompt_waits();
        rec.end_waits = a.end_waits();
        rec.stopped = s.stopped_by_person;
        rec.hold = s.credits.holds(r.now);
        rec.mine_in = r.starts.size() > begun;
        rec.own_runs = a.own_turn_running();
        rec.queued = s.queue.size();
        rec.agents = s.child_count;
        std::string held, given;
        for (const auto& l : a.held_own_turn_lines()) held += l;
        for (const auto& c : r.starts) given += c.text;
        rec.held = numbers_after("OWN-", held);
        rec.shown = numbers_after("OWN-", r.ai_text());
        rec.gave = numbers_after("RESULT-", given);
        if (codex) {
            // Each agent has one assignment. Stop also marks old threads, but
            // their results already given to a prompt stay in the conversation.
            const auto snapshot = a.snapshot_turn_context();
            for (int id = 1; id <= ended + agents; ++id) {
                if (gone.count(id) || (!rec.gave.count(id) && snapshot.codex_agents.result_stopped("agent-" + std::to_string(id))))
                    rec.cancelled.insert(id);
            }
        }
        if (faulty == "lostcancel" && !mutated && !rec.cancelled.empty()) {
            rec.cancelled.erase(rec.cancelled.begin());
            mutated = true;
        }
        trace.push_back(std::move(rec));
    };

    for (std::size_t tries = 0; trace.size() < steps && tries < steps * 80; ++tries) {
        const char* op = nullptr;
        bool good = true;
        const auto driver = r.mgr->driver_pid("s");
        const bool mine_in = r.starts.size() > begun;
        switch (dice.roll(10)) {
            case 0:
                if (r.snap().queue.size() >= 2) break;
                good = r.submit("PROMPT " + std::to_string(++prompts), false);
                op = "submit";
                break;
            case 1:
                if (r.snap().stopped_by_person || r.adapter().prompt_waits() || mine_in || dice.roll(3) != 0) break;
                stopped_turn = r.snap().open_turn;
                good = r.mgr->blank_slate("s").is_ok() && r.poll();
                op = "stop";
                break;
            case 2:
            case 3:
                if (run == Run::None && !mine_in && r.snap().open_turn == 0 && driver > 0) {
                    run = Run::Own;
                    runs_id = "own-" + std::to_string(++own);
                    if (faulty != "unread") good = r.say(r.started(runs_id));
                    good = good && r.say(r.says(runs_id, "OWN-" + std::to_string(own) + "."));
                    op = "ownbegins";
                } else if (run == Run::Own) {
                    run = Run::None;
                    good = r.say(r.completed(runs_id)) && r.poll();
                    op = "ownends";
                }
                break;
            case 4:
            case 5: {
                if (!mine_in || run == Run::Mine || run == Run::Joined || (run == Run::Own && !codex)) break;
                const std::string call = r.starts[begun].id;
                if (run == Run::None && dice.roll(3) == 0) {
                    ++begun;
                    good = r.say(R"({"jsonrpc":"2.0","id":)" + call +
                                 R"(,"error":{"code":-32000,"message":"rate limit","data":{"resetsAt":)" +
                                 std::to_string(r.now / 1000 + 100) + "}}}") &&
                           r.poll();
                    op = "minerefused";
                    break;
                }
                if (run == Run::None) runs_id = "mine-" + std::to_string(++mine);
                const bool joined = run == Run::Own;
                run = joined ? Run::Joined : Run::Mine;
                ++begun;
                good = r.say(r.start_answer(call, runs_id)) && (joined || r.say(r.started(runs_id)));
                op = "minebegins";
                break;
            }
            case 6:
                if (run != Run::Mine && run != Run::Joined) break;
                run = Run::None;
                good = r.say(r.completed(runs_id)) && r.poll();
                op = "mineends";
                break;
            case 7:
                if (!r.snap().credits.holds(r.now) || dice.roll(2) != 0) break;
                // A turn that was stopped does not last so long, prompted again or not: its own deadline ends it first, and
                // its driver (recovery.cpp end_hung_stop; the model of the stop has it).
                if (r.snap().open_turn != 0 && r.snap().open_turn == stopped_turn) break;
                r.now += 101'000;
                good = r.poll() && r.poll();
                op = "holdends";
                break;
            case 8:
                if (!codex || (run != Run::Mine && run != Run::Joined) || agents >= 2) break;
                ++agents;
                good = r.say(R"({"method":"item/completed","params":{"threadId":"root","turnId":")" + runs_id +
                             R"(","item":{"type":"subAgentActivity","kind":"started","agentThreadId":"agent-)" +
                             std::to_string(ended + agents) + R"(","agentPath":"/root/a)" + std::to_string(ended + agents) +
                             R"("}}})");
                op = "agentstarts";
                break;
            case 9:
                if (agents == 0) break;
                --agents;
                ++ended;
                good = faulty == "noend"
                           ? r.poll()
                           : r.say(R"({"method":"turn/completed","params":{"threadId":"agent-)" + std::to_string(ended) +
                                   R"(","turn":{"id":"x","status":"completed","items":[{"type":"agentMessage","text":"RESULT-)" +
                                   std::to_string(ended) + R"(."}]}}})");
                op = "agentends";
                break;
        }
        if (!good) {
            std::fprintf(stderr, "step %s failed\n", op ? op : "?");
            return 1;
        }
        // What the person sent opens on a fresh driver, once that has booted.
        const auto now_driver = r.mgr->driver_pid("s");
        if (now_driver != driver) {
            for (int i = 0; i < 12 && r.snap().open_turn == 0 && !r.snap().queue.empty() && !r.snap().stopped_by_person; ++i)
                good = good && r.poll();
            if (r.mgr->driver_pid("s") != now_driver) {
                std::fprintf(stderr, "the fresh driver was not the one the prompt opened on\n");
                return 1;
            }
        }
        // The stopped one has ended, and the harness with it.
        if (driver > 0 && now_driver != driver) {
            run = Run::None;
            begun = r.starts.size() - (r.snap().open_turn != 0 ? 1 : 0);
            std::string given;
            for (const auto& c : r.starts) given += c.text;
            ended += agents;
            agents = 0;
            const auto gave = numbers_after("RESULT-", given);
            for (int id = 1; id <= ended; ++id) {
                if (!gave.count(id)) gone.insert(id);
            }
            ++fresh_drivers;
        }
        if (op) record(op);
    }
    if (faulty.empty() && fresh_drivers == 0) {
        std::fprintf(stderr, "no stop ended the driver\n");
        return 1;
    }

    if (faulty == "lostcancel" && !mutated) return 1;
    std::ofstream f(argv[3]);
    f << "---------------------- MODULE HarnessOwnTurnTraceData ----------------------\n"
         "\\* Written by app/drivers/tests/harness_own_turn_walk.cpp, for HarnessOwnTurnTrace.tla.\n"
         "EXTENDS TLC\n"
      << "TraceHarness == \"" << (codex ? "codex" : "muse") << "\"\nTraceMaxOwn == " << own << "\nTraceMaxPrompts == "
      << prompts << "\nTraceMaxAgents == " << ended + agents << "\nTrace == <<\n";
    std::map<std::string, int> kinds;
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& t = trace[i];
        f << "    [op |-> \"" << t.op << "\", open |-> \"" << t.open << "\", unsent |-> " << rpc_rig::tla(t.unsent)
          << ", endWaits |-> " << rpc_rig::tla(t.end_waits) << ", stopped |-> " << rpc_rig::tla(t.stopped)
          << ", hold |-> " << rpc_rig::tla(t.hold) << ", mineIn |-> " << rpc_rig::tla(t.mine_in) << ", ownRuns |-> "
          << rpc_rig::tla(t.own_runs) << ", queued |-> " << t.queued << ", agents |-> " << t.agents << ", held |-> "
          << set_tla(t.held) << ", shown |-> " << set_tla(t.shown) << ", gave |-> " << set_tla(t.gave)
          << ", cancelled |-> " << set_tla(t.cancelled) << "]"
          << (i + 1 < trace.size() ? ",\n" : "\n");
        ++kinds[t.op + (t.held.empty() ? "" : "+held") + (t.unsent ? "+unsent" : "") + (t.end_waits ? "+endwaits" : "")];
    }
    f << ">>\n=============================================================================\n";
    for (const auto& [k, v] : kinds) std::printf("%s %d\n", k.c_str(), v);
    std::printf("records %zu\n", trace.size());
    return trace.size() < steps ? 1 : 0;
}
