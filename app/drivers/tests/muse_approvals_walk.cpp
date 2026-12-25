// Drives the real C++ Muse approvals (agent_requests::MuseApprovals inside a Muse HarnessAdapter, fed lines with
// feed_vendor_line and ticked with tick_agent_requests, as the session manager feeds and ticks it) with a seeded random
// walk, and writes its trace as a TLA+ module (MuseApprovalsTraceData.tla) for models/MuseApprovalsTrace.tla, under
// which TLC checks the trace is a behaviour of models/MuseApprovals.tla.
//
//   app_drivers_muse_approvals_walk <seed> <steps> <out.tla> [--faulty-<fault>]
//
// The walk plays Muse: it opens approvals, tells of each with an approval/request, the approval/requested view event,
// both or neither, takes or refuses each approval/decide the adapter sends (a refusal only of one the adapter still
// knows: see the model), answers each approval/listPending with the pending rows in name order, and resolves closed
// approvals. And it moves the clock, by steps from a second to past the sweep's period. The ledgers have capacity 3.
//
// A pure function of its arguments: the random numbers come from the seed, the clock is the walk's, nothing is read or
// written but the output.
//
// Faults, each of which TLC must reject (MuseApprovals::Faults): no-dedupe, no-forget, evict-late, no-sweep.

#include "adapters.h"
#include "agent_requests.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace ar = nexus::app::drivers::agent_requests;

constexpr int kApprovals = 60;
constexpr int kLastStage = 1;
constexpr std::size_t kCap = 3;
const char* const kRoot = "walk-root";
const std::set<std::string> kServed = {"project_shell"};
const std::uint64_t kSteps[] = {1000, 7000, 20000, 60000, 130000};

std::string name_of(int k) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "a%02d", k);
    return buf;
}

std::string params_of(const std::string& a, int stage) {
    return R"({"sessionId":")" + std::string(kRoot) + R"(","approvalId":")" + a +
           R"(","toolName":"mcp__nexus__project_shell","subject":{"kind":"tool","toolName":"mcp__nexus__project_shell"},)"
           R"("availableChoices":[{"choiceId":"allow_once","decision":"approved","scope":"once"},)"
           R"({"choiceId":"abort","decision":"abort","scope":"once"}],"currentRequirementId":{"approvalId":")" + a +
           R"(","sourceIndex":)" + std::to_string(stage) + "}}";
}

std::string q(const std::string& s) { return "\"" + s + "\""; }

struct Record {
    std::string op, a;
    std::int64_t k = 0;
    std::string decided, deciding;
    std::uint64_t n = 0, sweeps = 0;
    std::int64_t last_sweep = -1, last_line = -1;
};

struct Decide {
    std::int64_t id;
    std::string ap;
    int req;
};

class Walk {
public:
    Walk(std::uint64_t seed, int steps, const ar::MuseApprovals::Faults& faults) : rng_(seed), steps_(steps) {
        adapter_.set_muse_approvals(ar::MuseApprovals(kCap, faults));
        adapter_.set_served_tools(kServed);
        feed(R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":")" + std::string(kRoot) + R"("}}})");
        for (int k = 1; k <= kApprovals; ++k) {
            open_[name_of(k)] = kNone;
            asked_[name_of(k)] = viewed_[name_of(k)] = false;
        }
    }

    void run() {
        while (static_cast<int>(records_.size()) < steps_) {
            if (!step()) break;
        }
    }

    const std::vector<Record>& records() const { return records_; }

private:
    static constexpr int kNone = -1;
    static constexpr int kClosed = -2;

    bool chance(int percent) { return std::uniform_int_distribution<int>(0, 99)(rng_) < percent; }
    template <typename T> const T& pick(const std::vector<T>& v) {
        return v[std::uniform_int_distribution<std::size_t>(0, v.size() - 1)(rng_)];
    }

    void feed(const std::string& line) {
        std::vector<proto::DriverMessage> ev;
        if (!adapter_.feed_vendor_line(line, 1, ev, now_).is_ok()) {
            std::fprintf(stderr, "muse_approvals_walk: the adapter refused a line: %s\n", line.c_str());
            std::exit(1);
        }
        take();
    }

    // What the adapter sent: decides join Muse's in-flight set, sweeps its listing.
    void take() {
        for (const auto& line : adapter_.take_agent_replies()) {
            JsonValue v;
            if (!parse_json(line, v).is_ok()) continue;
            const auto method = v.get_str("method");
            if (method == std::string("approval/decide")) {
                const std::string id = v.get_str("id").value_or("");
                const JsonValue* p = v.get("params");
                inflight_.push_back(Decide{std::stoll(id.substr(ar::kDecideIdPrefix.size())),
                                           p->get_str("approvalId").value_or(""),
                                           static_cast<int>(p->get("requirementId")->get_i64("sourceIndex").value_or(0))});
            } else if (method == std::string("approval/listPending")) {
                const std::string id = v.get_str("id").value_or("");
                listing_.push_back(std::stoll(id.substr(ar::kPendingIdPrefix.size())));
            }
        }
        (void)adapter_.take_agent_request_log();
    }

    void record(const std::string& op, const std::string& a, std::int64_t k) {
        const auto& m = adapter_.muse_approvals();
        Record r;
        r.op = op;
        r.a = a;
        r.k = k;
        r.decided = "<<";
        for (std::size_t i = 0; i < m.decided().size(); ++i) {
            JsonValue req;
            (void)parse_json(m.decided()[i].requirement, req);
            r.decided += (i ? ", " : "") + std::string("[ap |-> ") + q(m.decided()[i].approval) +
                         ", req |-> " + std::to_string(req.get_i64("sourceIndex").value_or(-9)) + "]";
        }
        r.decided += ">>";
        r.deciding = "<<";
        for (std::size_t i = 0; i < m.deciding().size(); ++i) {
            r.deciding += (i ? ", " : "") + std::string("[id |-> ") +
                          m.deciding()[i].id.substr(ar::kDecideIdPrefix.size()) + ", ap |-> " +
                          q(m.deciding()[i].approval) + "]";
        }
        r.deciding += ">>";
        r.n = m.decisions();
        r.sweeps = m.sweeps();
        r.last_sweep = m.last_sweep_ms() ? static_cast<std::int64_t>(*m.last_sweep_ms()) : -1;
        r.last_line = m.last_line_ms() ? static_cast<std::int64_t>(*m.last_line_ms()) : -1;
        records_.push_back(std::move(r));
    }

    bool step() {
        std::vector<std::string> can_open, can_ask, can_view, owed;
        for (const auto& [a, st] : open_) {
            if (st == kNone && adapter_.muse_approvals().last_sweep_ms()) can_open.push_back(a);
            if (st >= 0 && !asked_[a]) can_ask.push_back(a);
            if (st >= 0 && !viewed_[a]) can_view.push_back(a);
        }
        for (const auto& a : owed_) owed.push_back(a);
        std::vector<std::int64_t> known;
        for (const auto& d : adapter_.muse_approvals().deciding()) {
            const std::int64_t id = std::stoll(d.id.substr(ar::kDecideIdPrefix.size()));
            for (const auto& f : inflight_) {
                if (f.id == id) known.push_back(id);
            }
        }
        struct Choice {
            const char* op;
            int weight;
        };
        std::vector<Choice> choices;
        if (!can_open.empty()) choices.push_back({"open", 12});
        if (!can_ask.empty()) choices.push_back({"ask", 10});
        if (!can_view.empty()) choices.push_back({"view", 8});
        if (!inflight_.empty()) choices.push_back({"accept", 12});
        if (!known.empty()) choices.push_back({"refuse", 5});
        if (!owed.empty()) choices.push_back({"resolved", 6});
        if (!listing_.empty()) choices.push_back({"listing", 8});
        choices.push_back({"tick", 14});
        int total = 0;
        for (const auto& c : choices) total += c.weight;
        int x = std::uniform_int_distribution<int>(0, total - 1)(rng_);
        std::size_t c = 0;
        while (x >= choices[c].weight) x -= choices[c++].weight;
        const std::string op = choices[c].op;

        if (op == "open") {
            const std::string a = pick(can_open);
            open_[a] = 0;
            asked_[a] = viewed_[a] = false;
            record(op, a, 0);
        } else if (op == "ask") {
            const std::string a = pick(can_ask);
            asked_[a] = true;
            feed(R"({"jsonrpc":"2.0","id":)" + std::to_string(++request_id_) + R"(,"method":"approval/request","params":)" +
                 params_of(a, open_[a]) + "}");
            record(op, a, 0);
        } else if (op == "view") {
            const std::string a = pick(can_view);
            viewed_[a] = true;
            feed(R"({"jsonrpc":"2.0","method":"approval/requested","params":)" + params_of(a, open_[a]) + "}");
            record(op, a, 0);
        } else if (op == "accept" || op == "refuse") {
            std::int64_t id = 0;
            if (op == "accept") {
                id = pick(inflight_).id;
            } else {
                id = pick(known);
            }
            Decide d{};
            for (auto it = inflight_.begin(); it != inflight_.end(); ++it) {
                if (it->id != id) continue;
                d = *it;
                inflight_.erase(it);
                break;
            }
            const std::string ident = std::string(ar::kDecideIdPrefix) + std::to_string(id);
            if (op == "accept") {
                feed(R"({"jsonrpc":"2.0","id":")" + ident + R"(","result":{}})");
                if (open_[d.ap] == d.req) {
                    if (d.req + 1 <= kLastStage) {
                        open_[d.ap] = d.req + 1;
                        asked_[d.ap] = viewed_[d.ap] = false;
                    } else {
                        open_[d.ap] = kClosed;
                        owed_.insert(d.ap);
                    }
                }
            } else {
                feed(R"({"jsonrpc":"2.0","id":")" + ident + R"(","error":{"code":-32053,"message":"stale requirement"}})");
            }
            record(op, "", id);
        } else if (op == "resolved") {
            const std::string a = pick(owed);
            owed_.erase(a);
            feed(R"({"jsonrpc":"2.0","method":"approval/resolved","params":{"sessionId":")" + std::string(kRoot) +
                 R"(","approvalId":")" + a + "\"}}");
            record(op, a, 0);
        } else if (op == "listing") {
            const std::int64_t id = pick(listing_);
            listing_.erase(std::find(listing_.begin(), listing_.end(), id));
            std::string rows;
            for (const auto& [a, st] : open_) {  // name order, the model's TraceOrder
                if (st >= 0) rows += (rows.empty() ? "" : ",") + params_of(a, st);
            }
            feed(R"({"jsonrpc":"2.0","id":")" + std::string(ar::kPendingIdPrefix) + std::to_string(id) +
                 R"(","result":{"sessionId":")" + std::string(kRoot) + R"(","approvals":[)" + rows + "]}}");
            record(op, "", id);
        } else {
            const std::uint64_t d = kSteps[std::uniform_int_distribution<std::size_t>(0, 4)(rng_)];
            now_ += d;
            adapter_.tick_agent_requests(now_);
            take();
            record(op, "", static_cast<std::int64_t>(d));
        }
        return true;
    }

    std::mt19937_64 rng_;
    int steps_;
    HarnessAdapter adapter_{Harness::Muse};
    std::uint64_t now_ = 0;
    std::int64_t request_id_ = 100;
    std::map<std::string, int> open_;
    std::map<std::string, bool> asked_, viewed_;
    std::set<std::string> owed_;
    std::vector<Decide> inflight_;
    std::vector<std::int64_t> listing_;
    std::vector<Record> records_;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_drivers_muse_approvals_walk <seed> <steps> <out.tla> [--faulty-<fault>]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    const std::string out = argv[3];
    ar::MuseApprovals::Faults faults;
    std::string faulty;
    for (int i = 4; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--faulty-no-dedupe") faults.no_dedupe = true;
        else if (arg == "--faulty-no-forget") faults.no_forget = true;
        else if (arg == "--faulty-evict-late") faults.evict_late = true;
        else if (arg == "--faulty-no-sweep") faults.no_sweep = true;
        else {
            std::fprintf(stderr, "muse_approvals_walk: unknown argument %s\n", arg.c_str());
            return 2;
        }
        faulty = arg.substr(9);
    }
    Walk walk(seed, steps, faults);
    walk.run();

    std::ofstream f(out);
    f << "------------------------ MODULE MuseApprovalsTraceData ------------------------\n"
         "\\* Written by app/drivers/tests/muse_approvals_walk.cpp: a trace of the C++ Muse approvals, for\n"
         "\\* MuseApprovalsTrace.tla.\n"
         "EXTENDS Integers, TLC\n";
    f << "TraceApprovals == {";
    for (int k = 1; k <= kApprovals; ++k) f << (k > 1 ? ", " : "") << q(name_of(k));
    f << "}\nTraceOrder == <<";
    for (int k = 1; k <= kApprovals; ++k) f << (k > 1 ? ", " : "") << q(name_of(k));
    f << ">>\nTraceStages == 0.." << kLastStage << "\nTraceCap == " << kCap
      << "\nTraceQuiet == " << ar::MuseApprovals::kQuietMs << "\nTraceSweep == " << ar::MuseApprovals::kSweepMs
      << "\nTraceMaxStep == " << kSteps[4] << "\nTraceMaxTime == 2000000000\nTraceMaxN == 1000000000\nTrace == <<\n";
    const auto& recs = walk.records();
    std::map<std::string, int> kinds;
    for (std::size_t i = 0; i < recs.size(); ++i) {
        const Record& r = recs[i];
        f << "    [op |-> " << q(r.op) << ", a |-> " << q(r.a) << ", k |-> " << r.k << ", decided |-> " << r.decided
          << ", deciding |-> " << r.deciding << ", n |-> " << r.n << ", sweeps |-> " << r.sweeps
          << ", lastSweep |-> " << r.last_sweep << ", lastLine |-> " << r.last_line << "]"
          << (i + 1 < recs.size() ? ",\n" : "\n");
        ++kinds[r.op];
    }
    f << ">>\n=============================================================================\n";
    f.close();
    std::printf("{\"faulty\": \"%s\", \"records\": %zu, \"steps\": {", faulty.c_str(), recs.size());
    bool first = true;
    for (const auto& [k, n] : kinds) {
        std::printf("%s\"%s\": %d", first ? "" : ", ", k.c_str(), n);
        first = false;
    }
    std::printf("}}\nrecords %zu\n", recs.size());
    return 0;
}
