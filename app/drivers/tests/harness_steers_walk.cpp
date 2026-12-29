// A seeded walk of the real DriverSessionManager over another AI's messages steered into a turn that may be over, for
// models/HarnessSteersTrace.tla: Codex, Muse or Grok by the seed. Every record is the code's own state after the step.
// Usage: walk <seed> <steps> <out.tla> [--faulty-lost|--faulty-earlyack]: a refusal never reaches the code, or a steer is
// counted delivered at dispatch before the harness acks its RPC.
#include "rpc_rig.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>
#include <set>

namespace {

using namespace nexus::app::drivers;

struct Record {
    std::string op;
    int m = 0;
    bool open = false, ends = false;
    std::uint64_t turn = 0;
    std::vector<int> queue, given;
    std::set<int> held;
};

int mail_in(const std::string& text) {
    const auto at = text.find("MAIL-");
    return at == std::string::npos ? 0 : std::atoi(text.c_str() + at + 5);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string faulty = argc > 4 ? std::string(argv[4]).substr(sizeof("--faulty-") - 1) : "";
    if (!faulty.empty() && faulty != "lost" && faulty != "earlyack") return 2;
    rpc_rig::Dice dice(seed);
    const Harness harness = seed % 3 == 0 ? Harness::Grok : seed % 3 == 1 ? Harness::Codex : Harness::Muse;
    rpc_rig::Rig r(harness, "harness-steers-walk");
    if (!r.ok || !r.submit("the first prompt", false) || r.starts.size() != 1) {
        std::fprintf(stderr, "the stand-in did not take its first prompt\n");
        return 1;
    }

    struct Line {
        char kind;  // 'e' the turn's end, 'y' and 'n' a steer taken or refused
        int m;
        std::string text;
    };
    std::deque<Line> pipe;             // written by the harness, not read
    std::map<int, std::string> due;    // the steers the harness has not answered, by message: the call's id
    std::map<int, std::size_t> into;   // and the turn each was written into
    int mails = 0;
    bool runs = true;
    std::size_t answered = 0;          // of r.starts, those the harness has begun
    std::vector<int> taken(1000, 0);
    std::vector<Record> trace;
    const auto turn_name = [&] { return "t" + std::to_string(r.starts.size()); };
    // The harness begins the turn that was just written, and says which it is.
    const auto begin = [&] {
        while (answered < r.starts.size()) {
            const auto call = r.starts[answered++];
            if (const int m = mail_in(call.text)) ++taken[static_cast<std::size_t>(m)];
            if (harness == Harness::Grok) continue;
            if (!r.say(r.start_answer(call.id, turn_name())) || !r.say(r.started(turn_name()))) return false;
        }
        return true;
    };
    if (!begin()) return 1;
    std::size_t steers_seen = 0;
    const auto record = [&](const char* op, int m) {
        Record rec;
        rec.op = op;
        rec.m = m;
        rec.open = r.snap().open_turn != 0;
        rec.ends = r.adapter().end_waits();
        rec.turn = r.starts.size();
        for (const auto& q : r.snap().queue) rec.queue.push_back(mail_in(q.text));
        if (r.snap().open_turn != 0) {
            for (const auto& ps : r.snap().pending_steers) {
                if (const int id = mail_in(ps.text)) rec.held.insert(id);
            }
            if (faulty != "earlyack") {
                for (const std::uint64_t sid : r.snap().untaken_steers) {
                    for (const auto& ps : r.snap().peer_steers_sent) {
                        if (ps.steer_id == sid) {
                            if (const int id = mail_in(ps.text)) rec.held.insert(id);
                        }
                    }
                }
            }
        }
        rec.given = taken;
        trace.push_back(std::move(rec));
    };

    for (std::size_t tries = 0; trace.size() < steps && tries < steps * 60; ++tries) {
        const char* op = nullptr;
        int m = 0;
        bool good = true;
        switch (dice.roll(8)) {
            case 0:
            case 1: {
                if (due.size() >= 3 || r.snap().queue.size() >= 3) break;
                const std::string words = "MAIL-" + std::to_string(++mails) + ".";
                if (r.snap().open_turn != 0)
                    good = r.mgr->steer_open_turn("s", words, false, nullptr, r.now += 10).is_ok() && r.poll();
                else good = r.submit(words, true);
                if (r.snap().open_turn != 0 && r.starts.size() > answered) runs = true;
                good = good && begin();
                op = "mail";
                break;
            }
            case 2:
            case 3: {
                if (due.empty()) break;
                auto it = due.begin();
                std::advance(it, dice.roll(due.size()));
                m = it->first;
                const bool takes = runs && into[m] == r.starts.size() && dice.roll(3) != 0;
                if (takes) {
                    ++taken[static_cast<std::size_t>(m)];
                    pipe.push_back({'y', m, R"({"jsonrpc":"2.0","id":)" + it->second + R"(,"result":{}})"});
                } else {
                    pipe.push_back({'n', m, R"({"jsonrpc":"2.0","id":)" + it->second +
                                                R"(,"error":{"code":-32600,"message":"no active turn to steer"}})"});
                }
                due.erase(it);
                op = takes ? "takes" : "refuses";
                break;
            }
            case 4:
                if (!runs || dice.roll(3) != 0) break;
                runs = false;
                pipe.push_back({'e', 0,
                                harness == Harness::Grok
                                    ? R"({"jsonrpc":"2.0","id":)" + r.starts.back().id + R"(,"result":{"stopReason":"end_turn"}})"
                                    : r.completed(turn_name())});
                op = "ends";
                break;
            case 5:
            case 6: {
                if (pipe.empty()) break;
                const Line line = pipe.front();
                pipe.pop_front();
                good = faulty == "lost" && line.kind == 'n' ? r.poll() : r.say(line.text);
                if (r.starts.size() > answered) runs = true;
                good = good && begin();
                op = line.kind == 'e' ? "readend" : "readans";
                break;
            }
            case 7: {
                if (!r.adapter().end_waits() || dice.roll(4) != 0) break;
                r.now += HarnessAdapter::kClaudeSteerAckTimeoutMs;
                good = r.poll();
                if (r.starts.size() > answered) runs = true;
                good = good && begin();
                op = "giveup";
                break;
            }
        }
        if (!good) {
            std::fprintf(stderr, "step %s failed\n", op ? op : "?");
            return 1;
        }
        for (; steers_seen < r.steers.size(); ++steers_seen) {
            const int of = mail_in(r.steers[steers_seen].text);
            due[of] = r.steers[steers_seen].id;
            into[of] = r.starts.size();
        }
        if (op) record(op, m);
    }

    std::ofstream f(argv[3]);
    f << "----------------------- MODULE HarnessSteersTraceData -----------------------\n"
         "\\* Written by app/drivers/tests/harness_steers_walk.cpp ("
      << harness_name(harness) << "), for HarnessSteersTrace.tla.\nEXTENDS TLC\n"
      << "TraceMaxMail == " << mails << "\nTrace == <<\n";
    std::map<std::string, int> kinds;
    const auto seq = [](const std::vector<int>& v, std::size_t from, std::size_t to) {
        std::string out = "<<";
        for (std::size_t i = from; i < to; ++i) out += (i > from ? ", " : "") + std::to_string(v[i]);
        return out + ">>";
    };
    const auto set_of = [](const std::set<int>& v) {
        std::string out = "{";
        bool first = true;
        for (int x : v) {
            if (!first) out += ", ";
            first = false;
            out += std::to_string(x);
        }
        return out + "}";
    };
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& t = trace[i];
        f << "    [op |-> \"" << t.op << "\", m |-> " << t.m << ", open |-> " << rpc_rig::tla(t.open) << ", ends |-> "
          << rpc_rig::tla(t.ends) << ", turn |-> " << t.turn << ", queue |-> " << seq(t.queue, 0, t.queue.size())
          << ", held |-> " << set_of(t.held)
          << ", given |-> " << seq(t.given, 1, static_cast<std::size_t>(mails) + 1) << "]"
          << (i + 1 < trace.size() ? ",\n" : "\n");
        ++kinds[t.op];
    }
    f << ">>\n=============================================================================\n";
    for (const auto& [k, v] : kinds) std::printf("%s %d\n", k.c_str(), v);
    std::printf("records %zu\n", trace.size());
    if (trace.size() < steps || kinds.size() < 6) {
        std::fprintf(stderr, "a poor walk\n");
        return 1;
    }
    return 0;
}
