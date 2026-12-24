// The readiness book (app/sync/ai_readiness.h) driven through a seeded walk of AIs added and taken out, changes the
// server sees and changes it cannot (a privacy grant), checks started and ended, and rechecks; each step recorded for
// AppAiReadinessTrace.tla, which checks it against AppAiReadiness.tla. The checks are the walk's own: each finds what stopped
// its AI when it started (the model's Found and Named), and ends at a later step of the walk's choosing, so a change
// lands while checks run. A check that may not reach the provider (AiCheckTicket::deep false) does not see the provider's
// problem ("session"), and the person prompts AIs shown not ready. No processes, no files; time is the walk's.
//
//   ai_readiness_walk <seed> <steps> <out.tla> [--faulty-stale | --faulty-timed]
//
// --faulty-stale walks the broken book that takes a verdict whatever generation its check started at
// (ReadinessBook::Fault::TakesStale): its trace must fail Matches. --faulty-timed walks the book whose every recheck
// may reach the provider (ReadinessBook::Fault::TimedSession): its trace must fail Matches too.

#include "ai_readiness.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::sync;
using nexus::AiReadiness;

const std::vector<std::string> kAIs = {"ada", "bo", "cy"};
const std::vector<std::string> kOrder = {"home", "limit", "session", "old"};    // the model's Order
const std::string kProvider = kProviderCheck;     // the model's Provider: what only a deep check sees

using Facts = std::set<std::string>;

std::string setText(const std::set<std::string>& s) {
    std::string out = "{";
    for (const std::string& x : s) out += (out.size() > 1 ? ", \"" : "\"") + x + "\"";
    return out + "}";
}

AiVerdict verdict(AiReadiness state, const std::string& check) {
    AiVerdict v;
    v.state = state;
    v.cause.check = check;
    return v;
}

// What a check that saw `f` finds (AIReadiness Found and Named).
AiVerdict found(const Facts& f) {
    if (f.empty()) return AiVerdict{AiReadiness::Ready, {}};
    std::string named;
    for (const std::string& p : kOrder) {
        if (f.count(p) != 0) {
            named = p;
            break;
        }
    }
    if (f == Facts{"old"}) return verdict(AiReadiness::Unknown, "old");
    return verdict(AiReadiness::NotReady, named);
}

const char* shownWord(Readiness r) {
    switch (r) {
        case AiReadiness::Unknown: return "unknown";
        case AiReadiness::Checking: return "checking";
        case AiReadiness::Ready: return "ready";
        case AiReadiness::NotReady: return "notready";
    }
    return "unknown";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: ai_readiness_walk <seed> <steps> <out.tla> [--faulty-stale]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    ReadinessBook book;
    for (int i = 4; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--faulty-stale")) book.fault = ReadinessBook::Fault::TakesStale;
        else if (!std::strcmp(argv[i], "--faulty-timed")) book.fault = ReadinessBook::Fault::TimedSession;
        else return 2;
    }
    std::set<std::string> held;
    std::map<std::string, Facts> facts;          // the environment: what stops each AI now
    std::map<std::string, AiCheckTicket> tickets;       // the check running, by AI
    std::map<std::string, Facts> snaps;          // what it saw at its start
    std::uint64_t now = 1000;

    out << "---- MODULE AppAiReadinessTraceData ----\nTraceAIs == " << setText({kAIs.begin(), kAIs.end()})
        << "\nTraceOrder == <<\"home\", \"limit\", \"session\", \"old\">>\nTraceMaxSerial == " << (steps + 8)
        << "\nTraceMaxDrift == " << (steps + 8) << "\nTraceProvider == {\"" << kProvider << "\"}\nTraceMaxPrompts == "
        << (steps + 8) << "\nTrace == <<\n";
    int records = 0;
    auto record = [&](const std::string& op, const std::string& ai, const Facts& f, const std::set<std::string>& ais) {
        out << (records == 0 ? "" : ",\n") << "[op |-> \"" << op << "\", ai |-> \"" << ai << "\", facts |-> " << setText(f)
            << ", ais |-> " << setText(ais);
        ++records;
        auto field = [&](const char* name, auto value) {
            out << ", " << name << " |-> [";
            for (std::size_t i = 0; i < kAIs.size(); ++i) {
                const ReadinessBook::Entry* e = book.find(kAIs[i]);
                out << (i ? ", " : "") << kAIs[i] << " |-> " << value(e);
            }
            out << "]";
        };
        field("present", [](const ReadinessBook::Entry* e) { return std::string(e ? "TRUE" : "FALSE"); });
        field("shown", [](const ReadinessBook::Entry* e) {
            return std::string("\"") + (e ? shownWord(e->shown) : "unknown") + "\"";
        });
        field("judged", [](const ReadinessBook::Entry* e) { return std::string(e && e->judged ? "TRUE" : "FALSE"); });
        field("running", [](const ReadinessBook::Entry* e) { return std::string(e && e->running ? "TRUE" : "FALSE"); });
        field("wanted", [](const ReadinessBook::Entry* e) { return std::string(e && e->wanted ? "TRUE" : "FALSE"); });
        field("reason", [](const ReadinessBook::Entry* e) {
            return "\"" + (e == nullptr || e->verdict.cause.check.empty() ? std::string("none") : e->verdict.cause.check) + "\"";
        });
        field("gen", [](const ReadinessBook::Entry* e) { return std::to_string(e ? e->generation : 0); });
        field("deep", [](const ReadinessBook::Entry* e) { return std::string(e && e->deepWanted ? "TRUE" : "FALSE"); });
        field("reached", [](const ReadinessBook::Entry* e) { return std::string(e && e->reached ? "TRUE" : "FALSE"); });
        out << "]";
    };
    record("init", "", {}, {});
    auto randomFacts = [&] {
        Facts f;
        for (const std::string& p : kOrder)
            if (rng() % 3 == 0) f.insert(p);
        return f;
    };
    auto track = [&] { book.track({held.begin(), held.end()}); };
    // One record a step that did something, `steps` of them after the start.
    while (records <= steps) {
        const std::string ai = kAIs[rng() % kAIs.size()];
        const ReadinessBook::Entry* e = book.find(ai);
        switch (rng() % 10) {
            case 0:     // added, or taken out
                if (held.count(ai) == 0) {
                    held.insert(ai);
                    facts[ai] = randomFacts();
                    track();
                    record("add", ai, facts[ai], {});
                } else if (rng() % 3 == 0) {
                    held.erase(ai);
                    tickets.erase(ai);
                    track();
                    record("remove", ai, {}, {});
                }
                break;
            case 1:     // a change the server sees
                if (e != nullptr) {
                    facts[ai] = randomFacts();
                    book.changed(ai);
                    record("change", ai, facts[ai], {});
                }
                break;
            case 2:     // a change it cannot see
                if (e != nullptr) {
                    Facts f = randomFacts();
                    // The provider's problem changes only by a change the server sees (the model's Drift).
                    if (facts[ai].count(kProvider) != 0) f.insert(kProvider);
                    else f.erase(kProvider);
                    if (f != facts[ai]) {
                        facts[ai] = f;
                        record("drift", ai, f, {});
                    }
                }
                break;
            case 3:
            case 4: {   // a check starts: the first wanted, in name order
                const std::vector<AiCheckTicket> started = book.due(1);
                if (!started.empty()) {
                    tickets[started.front().ai] = started.front();
                    Facts seen = facts[started.front().ai];
                    if (!started.front().deep) seen.erase(kProvider);    // a shallow check stops before it
                    snaps[started.front().ai] = seen;
                    record("start", started.front().ai, {}, {});
                }
                break;
            }
            case 5:
            case 6:     // a check ends, with what it saw
                if (const auto t = tickets.find(ai); t != tickets.end()) {
                    ++now;
                    book.finish(t->second, found(snaps[ai]), now);
                    tickets.erase(t);
                    record("finish", ai, {}, {});
                }
                break;
            case 7:     // the person prompts it
                if (e != nullptr && e->shown == AiReadiness::NotReady && book.prompted(ai)) record("prompt", ai, {}, {});
                break;
            default: {  // time passes to the next recheck
                std::uint64_t next = 0;
                for (const auto& [name, entry] : book.entries())
                    if (entry.judged && !entry.running && !entry.wanted && entry.shown != AiReadiness::Checking &&
                        (next == 0 || entry.recheckAt < next)) next = entry.recheckAt;
                if (next != 0) {
                    now = std::max(now, next);
                    const std::vector<std::string> wanted = book.tick(now);
                    if (!wanted.empty()) record("tick", "", {}, {wanted.begin(), wanted.end()});
                }
                break;
            }
        }
    }
    out << "\n>>\n====\n";
    std::printf("records %d\n", records);
    return out ? 0 : 1;
}
