// BusGrants bound to its model: a seeded random walk of the real BusGrants (app/bus/bus_grants.h) with a fake roster
// query, written as BusGrantsTraceData.tla for TLC to check against models/BusGrants.tla through
// models/BusGrantsTrace.tla.
//
// The walk's environment: a registry in which one sender ("peer") is enabled or not, and flips; a query that
// BusGrants::refresh starts through its submit (which the walk may refuse), that reads the registry at a moment the
// walk picks while it runs, and that the walk ends through BusGrants::complete with that roster or a failure (a
// non-zero exit, a timeout, a run that never launched, output that is not a roster). The outside bus offers
// deliveries from "peer" on ada's inbox (BusGrants::sender, its answer ignored: the code records the delivery) and
// the walk asks again (Decide: its answer recorded). After each step it writes the code's own state as
// BusGrants::inspect, known_senders and sender report it; the registry, the snapshot and seen are the walk's.
//
// --faulty-KIND sets a BusGrantsFault (stale, known): each walk must then leave the model, which TLC reports as a
// deadlock.
#include "bus_grants.h"
#include "walk.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

constexpr int kMaxOffers = 1000000;
constexpr int kMaxFlips = 1000000;
constexpr int kMaxQueries = 1000000;

std::string id_of(int n) { return std::to_string(n) + "-0"; }

std::string seen_lit(const std::set<bool>& s) {
    if (s.empty()) return "{}";
    if (s.size() == 2) return "{TRUE, FALSE}";
    return *s.begin() ? "{TRUE}" : "{FALSE}";
}

const char* answer_lit(BusPeer p) {
    switch (p) {
        case BusPeer::Pending: return "wait";
        case BusPeer::AI: return "ai";
        case BusPeer::Other: return "other";
    }
    return "wait";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    BusGrantsFault fault = BusGrantsFault::None;
    if (args.faulty == "stale") fault = BusGrantsFault::StaleQuery;
    else if (args.faulty == "known") fault = BusGrantsFault::KnownSender;
    else if (!args.faulty.empty()) {
        std::fprintf(stderr, "unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    walk::Random rnd(args.seed);

    bool reg = rnd.below(2) == 1;
    int flips = 0;
    bool read = false, snap = false;
    int active = 0;
    std::string decision = "none";
    std::set<bool> seen;
    bool refuse_next = false;
    int submits = 0, refusals = 0, answers = 0, failures = 0, decided = 0;

    BusGrants grants([&](std::uint64_t, std::string& why) {
        ++submits;
        if (refuse_next) {
            why = "the walk refused the start";
            return false;
        }
        return true;
    });
    grants.set_fault_for_test(fault);
    const std::map<std::string, std::string> local{{"ada", "codex"}};
    const std::string header(kBusRosterHeader);
    std::uint64_t now = 0;

    std::vector<std::string> records;
    auto record = [&] {
        const BusGrants::Inspect in = grants.inspect("ada");
        const int d = in.delivery_id.empty() ? 0 : std::stoi(in.delivery_id.substr(0, in.delivery_id.find('-')));
        records.push_back(
            "[reg |-> " + walk::boolean(reg) + ", flips |-> " + std::to_string(flips) +
            ", inflight |-> " + walk::boolean(in.in_flight != 0) + ", read |-> " + walk::boolean(read) +
            ", snap |-> " + walk::boolean(snap) + ", started |-> " + std::to_string(in.started) +
            ", completed |-> " + std::to_string(in.completed) + ", hasRoster |-> " + walk::boolean(in.has_roster) +
            ", rosterHas |-> " + walk::boolean(grants.known_senders().count("peer") != 0) +
            ", problem |-> " + walk::boolean(in.failed) + ", active |-> " + std::to_string(active) +
            ", dId |-> " + std::to_string(d) + ", dRequired |-> " + std::to_string(in.delivery_required) +
            ", decision |-> \"" + decision + "\", seen |-> " + seen_lit(seen) + "]");
    };

    record();
    while (static_cast<int>(records.size()) <= args.steps) {
        const bool in_flight = grants.inspect("ada").in_flight != 0;
        switch (rnd.below(8)) {
            case 0:  // Flip
                if (flips >= kMaxFlips) continue;
                reg = !reg;
                ++flips;
                if (active > 0) seen.insert(reg);
                break;
            case 1: {  // Start, or StartRefused
                if (in_flight) continue;
                now += kBusRosterRefreshMs + 1000;
                refuse_next = rnd.below(5) == 0;
                const int before = submits;
                grants.refresh(local, now);
                if (submits != before + 1) {
                    std::fprintf(stderr, "refresh did not start a query that was due\n");
                    return 1;
                }
                if (refuse_next) ++refusals;
                else read = snap = false;
                break;
            }
            case 2:  // Read
                if (!in_flight || read) continue;
                read = true;
                snap = reg;
                break;
            case 3: {  // Answer
                if (!in_flight || !read) continue;
                BusRosterQueryEnd end;
                end.launched = true;
                end.exit_code = 0;
                end.out = header + "ada\tcodex\t127.0.0.1:6379\n" + (snap ? "peer\tclaude\t\n" : "");
                if (!grants.complete(grants.inspect("ada").in_flight, end, now)) {
                    std::fprintf(stderr, "complete refused the query in flight\n");
                    return 1;
                }
                read = snap = false;
                ++answers;
                break;
            }
            case 4: {  // Fail
                // Seldom: a failure can end a query that has not read yet, and would leave few to answer.
                if (!in_flight || rnd.below(6) != 0) continue;
                BusRosterQueryEnd end;
                switch (rnd.below(4)) {
                    case 0: end.launched = true; end.exit_code = 1; break;
                    case 1: end.launched = true; end.timed_out = true; break;
                    case 2: break;  // never launched
                    default:        // ran, exited 0, printed what is not a roster (v1's old grant-only output)
                        end.launched = true;
                        end.exit_code = 0;
                        end.out = "ada\tcodex\t127.0.0.1:6379\n";
                        break;
                }
                if (!grants.complete(grants.inspect("ada").in_flight, end, now)) {
                    std::fprintf(stderr, "complete refused the query in flight\n");
                    return 1;
                }
                read = snap = false;
                ++failures;
                break;
            }
            case 5:  // Offer
                if (active >= kMaxOffers) continue;
                // Mostly one that was decided is followed by the next: each new one waits for a query of its own.
                if ((decision == "none" || decision == "wait") && active > 0 && rnd.below(5) != 0) continue;
                ++active;
                seen = {reg};
                decision = "none";
                (void)grants.sender("ada", id_of(active), "peer");
                break;
            default: {  // Decide
                if (active == 0) continue;
                const BusPeer p = grants.sender("ada", id_of(active), "peer");
                decision = answer_lit(p);
                if (p != BusPeer::Pending) ++decided;
                break;
            }
        }
        record();
    }
    // Every kind of step happened, so the trace exercises each path of the code.
    if (refusals == 0 || answers == 0 || failures == 0 || decided == 0) {
        std::fprintf(stderr, "the walk missed a step kind: refusals %d answers %d failures %d decided %d\n", refusals,
                     answers, failures, decided);
        return 1;
    }
    const std::string definitions = "TraceMaxQueries == " + std::to_string(kMaxQueries) +
                                    "\nTraceMaxOffers == " + std::to_string(kMaxOffers) +
                                    "\nTraceMaxFlips == " + std::to_string(kMaxFlips) + "\n";
    return walk::write(args.out, "BusGrantsTraceData", records, definitions) ? 0 : 1;
}
