// A seeded walk of the real DriverSessionManager and its Grok adapter over the turns Grok begins itself, for
// models/GrokOwnTurnTrace.tla. Every record is the code's own state after the step.
// Usage: walk <seed> <steps> <out.tla> [--faulty-<fault>]. Faults, both in what the code is given to read: unread, Grok's word
// that it begins a turn of its own never comes (what the code did with that line before it read it); neverends, that
// turn's end never comes.
// The lostcancel fault removes one observed cancellation from the trace only.
#include "grok_rig.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>

namespace {

using namespace nexus::app::drivers;
using grok_rig::Rig;

struct Record {
    std::string op, open;
    bool unsent = false, stopped = false, mine_in = false, own_runs = false;
    std::size_t queued = 0;
    std::set<int> held, shown, cancelled, pending_cancelled;
};

std::set<int> owns_in(const std::string& text) {
    std::set<int> out;
    for (std::size_t at = text.find("OWN-"); at != std::string::npos; at = text.find("OWN-", at + 4))
        out.insert(std::atoi(text.c_str() + at + 4));
    return out;
}

std::string set_tla(const std::set<int>& s) {
    std::string out = "{";
    for (int v : s) out += (out.size() > 1 ? ", " : "") + std::to_string(v);
    return out + "}";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::uint64_t rng = std::strtoull(argv[1], nullptr, 10) * 0x9e3779b97f4a7c15ULL + 1;
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string faulty = argc > 4 ? std::string(argv[4]).substr(sizeof("--faulty-") - 1) : "";
    if (!faulty.empty() && faulty != "lostcancel" && faulty != "unread" && faulty != "neverends") return 2;
    const auto roll = [&rng](std::uint64_t n) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return static_cast<int>(rng % n);
    };
    Rig r;
    if (!r.ok) return 1;

    enum class Run { None, Mine, Own };
    Run run = Run::None;
    bool answer_waits = false;
    int results = 0, own = 0, children = 0, prompts = 0;
    std::size_t begun = 0;  // of r.prompts, those Grok has begun or ended
    std::vector<Record> trace;
    bool mutated = false;
    std::set<int> discarded;
    int fresh_drivers = 0;
    const auto own_id = [&] { return "subagent-completed-child-" + std::to_string(own); };
    const auto record = [&](const char* op) {
        const SessionSnapshot& s = r.snap();
        const HarnessAdapter& a = *r.mgr->adapter("s");
        Record rec;
        rec.op = op;
        rec.open = s.open_turn == 0 ? "none" : s.open_turn_is_wake ? "wake" : "prompt";
        rec.unsent = a.prompt_waits();
        rec.stopped = s.stopped_by_person;
        rec.mine_in = r.prompts.size() > begun;
        rec.own_runs = a.own_turn_running();
        rec.queued = s.queue.size();
        std::string held;
        for (const auto& l : a.held_own_turn_lines()) held += l;
        rec.held = owns_in(held);
        rec.shown = owns_in(r.ai_text());
        // The adapter consumes each stopped child ID when its prompt begins.
        // Keep those observations and any held lines actually discarded at stop.
        for (const auto& child : a.stopped_result_ids()) {
            if (child.rfind("child-", 0) == 0) rec.pending_cancelled.insert(std::stoi(child.substr(6)));
        }
        if (!trace.empty()) {
            const auto& prev = trace.back();
            if (rec.op == "ownbegins" && prev.pending_cancelled.count(own) && !rec.pending_cancelled.count(own))
                discarded.insert(own);
            if (rec.op == "stop") {
                for (int id : prev.held)
                    if (!rec.held.count(id) && !rec.shown.count(id)) discarded.insert(id);
            }
        }
        rec.cancelled = discarded;
        rec.cancelled.insert(rec.pending_cancelled.begin(), rec.pending_cancelled.end());
        if (faulty == "lostcancel" && !mutated && !rec.cancelled.empty()) {
            rec.cancelled.erase(rec.cancelled.begin());
            mutated = true;
        }
        trace.push_back(std::move(rec));
    };
    // The driver boots with the first prompt; its first turn ends before the walk so that every step has a session.
    if (!r.submit("boot") || r.prompts.size() != 1 || !r.answer(R"({"stopReason":"end_turn"})") ||
        r.snap().open_turn != 0) {
        std::fprintf(stderr, "the rig's Grok did not take its first prompt\n");
        return 1;
    }

    for (std::size_t tries = 0; trace.size() < steps && tries < steps * 40; ++tries) {
        const char* op = nullptr;
        bool good = true;
        const auto driver = r.mgr->driver_pid("s");
        switch (roll(8)) {
            case 0: {
                if (results >= 2 || driver < 0) break;
                const std::string child = "child-" + std::to_string(++children);
                good = r.say(grok_rig::spawned(child)) && r.say(grok_rig::finished(child, "done"));
                ++results;
                op = "childends";
                break;
            }
            case 1:
                if (r.snap().queue.size() >= 2) break;
                good = r.submit("prompt " + std::to_string(++prompts));
                op = "submit";
                break;
            case 2:
                if (r.snap().stopped_by_person || r.mgr->adapter("s")->prompt_waits() || roll(3) != 0) break;
                good = r.mgr->blank_slate("s").is_ok() && r.poll();
                op = "stop";
                break;
            case 3:
            case 4:
                if (run == Run::None && results > 0 && driver > 0) {
                    --results;
                    ++own;
                    run = Run::Own;
                    if (faulty != "unread") r.host.enqueue_stdout_all(grok_rig::runs(own_id()));
                    good = r.say(grok_rig::text(grok_rig::kSid, "OWN-" + std::to_string(own) + "."));
                    op = "ownbegins";
                } else if (run == Run::Own) {
                    run = Run::None;
                    good = faulty == "neverends" ? r.poll() : r.say(grok_rig::turn_completed(own_id()));
                    good = good && r.poll();  // a prompt that waited is written at the next poll
                    op = "ownends";
                }
                break;
            case 5:
                if (run != Run::None || r.prompts.size() <= begun) break;
                run = Run::Mine;
                ++begun;
                good = r.say(grok_rig::runs("mine")) && r.say(grok_rig::text(grok_rig::kSid, "MINE."));
                op = "minebegins";
                break;
            case 6:
                if (run != Run::Mine) break;
                run = Run::None;
                answer_waits = true;
                good = r.say(grok_rig::turn_completed("mine"));
                op = "mineends";
                break;
            case 7:
                if (!answer_waits) break;
                answer_waits = false;
                --begun;
                good = r.answer(R"({"stopReason":"end_turn"})") && r.poll();
                op = "answerread";
                break;
        }
        if (!good) {
            std::fprintf(stderr, "step %s failed\n", op ? op : "?");
            return 1;
        }
        // The stopped driver has ended, and Grok with it. What waited opens on a fresh one, once that has loaded the session.
        if (driver > 0 && r.mgr->driver_pid("s") != driver) {
            for (int i = 0; i < 6 && r.snap().open_turn == 0 && !r.snap().queue.empty() && !r.snap().stopped_by_person; ++i)
                good = good && r.poll();
            run = Run::None;
            answer_waits = false;
            results = 0;
            children = own;
            begun = 0;
            discarded.clear();
            ++fresh_drivers;
        }
        if (op) record(op);
    }
    // The faulty walks are short, or of one thing alone.
    if (faulty.empty() && fresh_drivers == 0) {
        std::fprintf(stderr, "no stop ended the driver\n");
        return 1;
    }

    if (faulty == "lostcancel" && !mutated) return 1;
    std::ofstream f(argv[3]);
    const auto b = [](bool v) { return v ? "TRUE" : "FALSE"; };
    f << "------------------------ MODULE GrokOwnTurnTraceData ------------------------\n"
         "\\* Written by app/drivers/tests/grok_own_turn_walk.cpp, for GrokOwnTurnTrace.tla.\n"
         "EXTENDS TLC\n"
      << "TraceMaxOwn == " << children + 1 << "\nTraceMaxPrompts == " << prompts << "\nTrace == <<\n";
    std::map<std::string, int> kinds;
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& t = trace[i];
        f << "    [op |-> \"" << t.op << "\", open |-> \"" << t.open << "\", unsent |-> " << b(t.unsent)
          << ", queued |-> " << t.queued << ", stopped |-> " << b(t.stopped) << ", held |-> " << set_tla(t.held)
          << ", shown |-> " << set_tla(t.shown) << ", mineIn |-> " << b(t.mine_in) << ", ownRuns |-> "
          << b(t.own_runs) << ", cancelled |-> " << set_tla(t.cancelled)
          << ", pendingCancelled |-> " << set_tla(t.pending_cancelled) << "]" << (i + 1 < trace.size() ? ",\n" : "\n");
        ++kinds[t.op + (t.held.empty() ? "" : "+held") + (t.unsent ? "+waits" : "")];
    }
    f << ">>\n=============================================================================\n";
    for (const auto& [k, v] : kinds) std::printf("%s %d\n", k.c_str(), v);
    std::printf("records %zu\n", trace.size());
    return trace.empty() ? 1 : 0;
}
