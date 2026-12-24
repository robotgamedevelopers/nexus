// Drives the real C++ Muse adapter (app/drivers/adapters.cpp, Muse's items, with app/drivers/muse_spawns.h
// MuseSpawns) with a seeded random walk, and writes its trace as a TLA+ module (MuseSpawnsTraceData.tla) for
// models/MuseSpawnsTrace.tla, under which TLC checks the trace is a behaviour of models/MuseSpawns.tla. Ported from
// v1's drivers/rpc/child_agents_walk.py and spawn_slots_walk.py (their Muse spawn calls and stuck session; main at
// e83970d9a, #2149).
//
//   app_drivers_muse_spawns_walk <seed> <steps> <out.tla> [--faulty-<fault>] [--reach]
//
// The walk plays Muse (its spawn calls' items, started and answered: succeeded, failed, failed with the admission
// conflict; its children's items: admitted, running, sent again unchanged, ended; a child's item late, after its call's
// answer or in a later turn; a sub-agent's own child; its answers to turn/start and turn/steer; turn/completed), as JSON
// lines fed to
// HarnessAdapter::feed_vendor_line in order; the session manager (the turn it opens, and the stuck line it steers
// into it: muse_stuck_sent); and the host's end (the adapter dropped and a new one made, as the session manager does when a
// driver exits). Three task names, so calls of one name meet often. Muse's recorded order (a call's item before its
// answer: drivers/rpc/fixtures/muse-1.4.25-subagent-wait.json) is the likelier; an answer before its item, an item
// after its call's turn ended, and a refused call that made none are rarer.
//
// A pure function of its arguments: the random numbers come from the seed; no clock, no files but its output.
//
// Faults, each of which TLC must reject (models/witnesses/WMuseSpawns*.cfg are the same drivers in the model):
// untied (no call is tied), forgot (only calls open at once are tied), crossed (calls of one turn are tied: v1 as
// merged), untaken (the stuck line is said once written, whatever Muse answers), twice (every spawn that fails with the conflict owes the line again), unseen (a new host owes the line at
// its start). --reach exits 1 unless the walk reached each case the passing trace must hold (a tied call's failure, a
// failure that stalls its child, an unchanged report of a stalled child, a child's item late in a later turn, a call
// tied by its name's count alone, the stuck line said, a conflict after it was said, a host ended after it was stuck).

#include "adapters.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;

constexpr int kPool = 100000;  // bounds the walk never reaches: children, calls, turns, hosts and steps
const std::vector<std::string> kTasks = {"t1", "t2", "t3"};
const std::string kNoRoot = "-";

std::string q(const std::string& s) { return "\"" + s + "\""; }
const char* b(bool v) { return v ? "TRUE" : "FALSE"; }

template <class C>
std::string set_of(const C& items) {
    std::string out = "{";
    bool first = true;
    for (const auto& s : items) {
        out += (first ? "" : ", ") + q(s);
        first = false;
    }
    return out + "}";
}

// A JSON string literal (the walk's own text: letters, digits and the punctuation below).
std::string js(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string notify(const std::string& method, const std::string& item) {
    return R"({"jsonrpc":"2.0","method":")" + method + R"(","params":{"sessionId":"walk","item":)" + item + "}}";
}

struct Msg {
    std::string kind, who, task;  // as models/MuseSpawns.tla Msg
    bool conflict = false;
    std::string line;             // the JSON line Muse writes
};

struct Call {
    std::string state = "open", task;
    bool failed = false;
    int turn = 0;
};

struct Record {
    std::string op, a, c, t;
    bool w = false, ok = false, conflict = false;
    bool open = false;
    std::vector<std::string> known;
    std::set<std::string> waiting, stalled, tied, named;
    std::map<std::string, long> owing;
    std::map<std::string, MuseSpawns::Call> spawns;
    std::uint32_t reported = 0;
    std::string stuck;
    bool tried = false;
};

std::string stuck_name(MuseSpawns::Stuck s) {
    switch (s) {
        case MuseSpawns::Stuck::No:
            return "no";
        case MuseSpawns::Stuck::Owed:
            return "owed";
        case MuseSpawns::Stuck::Sent:
            return "sent";
        case MuseSpawns::Stuck::Said:
            return "said";
    }
    return "?";
}

class Walk {
public:
    Walk(std::uint64_t seed, int steps, std::string faulty)
        : rng_(seed), steps_(steps), faulty_(std::move(faulty)) {
        new_host();
    }

    void run() {
        prelude();
        for (int i = 0; i < steps_; ++i) step();
    }

    const std::vector<Record>& records() const { return records_; }
    const std::map<std::string, int>& reached() const { return reached_; }
    int agents() const { return next_agent_; }
    int calls() const { return next_call_; }

private:
    // A step the prelude names: its op and choice, and the picks a random step would make.
    struct Forced {
        std::string op, sub, task, target;
        bool ok = true, conflict = false;
    };

    // Every walk opens with the cases the passing trace must hold, each once, in a fixed order, before its random
    // steps, and each fault fails at a step of its own: a call answered with its own item, and a second call of that
    // name in the turn (not tied: crossed, v1's turn rule, ties it), whose failure stalls its child; an unchanged
    // report of it; the line said; two calls of one name open at once (tied: untied ties neither), one refused with
    // the conflict (a conflict after the line was said: twice owes the line again); a call answered with no item,
    // and a second of its name (tied by the count: forgot, which ties only open calls, does not); the turn's end with
    // that call open; a call of that name in the next turn (tied by the count alone), the late item in it, and that
    // call's failure (tied); the host's end while stuck. unseen fails at the first step,
    // untaken at the first line written. Calls are c1 to c8 and
    // children a1 to a4 here.
    void prelude() {
        const std::vector<Forced> script = {
            {"send", "", "", "", true, false},
            {"call", "", "t1", "", true, false},
            {"read", "", "", "", true, false},
            {"item", "open", "", "c1", true, false},
            {"read", "", "", "", true, false},
            {"callend", "made", "", "c1", true, false},
            {"read", "", "", "", true, false},
            {"call", "", "t1", "", true, false},
            {"read", "", "", "", true, false},
            {"item", "open", "", "c2", true, false},
            {"read", "", "", "", true, false},
            {"callend", "made", "", "c2", false, true},
            {"read", "", "", "", true, false},
            {"same", "", "", "a2", true, false},
            {"read", "", "", "", true, false},
            {"tell", "", "", "", true, false},
            {"took", "", "", "", true, false},
            {"call", "", "t2", "", true, false},
            {"read", "", "", "", true, false},
            {"call", "", "t2", "", true, false},
            {"read", "", "", "", true, false},
            {"item", "open", "", "c3", true, false},
            {"read", "", "", "", true, false},
            {"callend", "bare", "", "c4", false, true},
            {"read", "", "", "", true, false},
            {"callend", "made", "", "c3", true, false},
            {"read", "", "", "", true, false},
            {"call", "", "t3", "", true, false},
            {"read", "", "", "", true, false},
            {"callend", "bare", "", "c5", true, false},
            {"read", "", "", "", true, false},
            {"call", "", "t3", "", true, false},
            {"read", "", "", "", true, false},
            {"done", "", "", "", true, false},
            {"read", "", "", "", true, false},
            {"send", "", "", "", true, false},
            {"call", "", "t3", "", true, false},
            {"read", "", "", "", true, false},
            {"item", "late", "", "c5", true, false},
            {"read", "", "", "", true, false},
            {"callend", "bare", "", "c7", false, false},
            {"read", "", "", "", true, false},
            {"restart", "", "", "", true, false},
            // On the next host: a conflict, and the turn refuses the line, having ended; the next turn takes it.
            {"send", "", "", "", true, false},
            {"call", "", "t1", "", true, false},
            {"read", "", "", "", true, false},
            {"callend", "bare", "", "c8", false, true},
            {"read", "", "", "", true, false},
            {"tell", "", "", "", true, false},
            {"done", "", "", "", true, false},
            {"read", "", "", "", true, false},
            {"send", "", "", "", true, false},
            {"refused", "", "", "", true, false},
            {"tell", "", "", "", true, false},
            {"took", "", "", "", true, false},
            {"restart", "", "", "", true, false},
        };
        for (const auto& f : script) step(&f);
    }

    MuseSpawns::Faults faults() const {
        MuseSpawns::Faults f;
        if (faulty_ == "untied") f.ties = MuseSpawns::Ties::None;
        if (faulty_ == "forgot") f.ties = MuseSpawns::Ties::Open;
        if (faulty_ == "crossed") f.ties = MuseSpawns::Ties::Turn;
        f.said_when_written = faulty_ == "untaken";
        f.every_conflict = faulty_ == "twice";
        f.owed_at_start = faulty_ == "unseen";
        return f;
    }

    void new_host() {
        adapter_ = std::make_unique<HarnessAdapter>(Harness::Muse);
        adapter_->set_muse_spawn_faults(faults());
        in_turn_ = open_ = false;
        calls_.clear();
        maker_.clear();
        life_.clear();
        hq_.clear();
        reported_ = 0;
    }

    template <class T>
    const T& pick(const std::vector<T>& v) {
        return v[std::uniform_int_distribution<std::size_t>(0, v.size() - 1)(rng_)];
    }
    bool chance(double p) { return std::uniform_real_distribution<double>(0, 1)(rng_) < p; }

    bool made(const std::string& c) const {
        for (const auto& [_, m] : maker_) {
            if (m == c) return true;
        }
        return false;
    }

    std::vector<std::string> life_in(std::initializer_list<const char*> states) const {
        std::vector<std::string> out;
        for (const auto& [a, l] : life_) {
            for (const char* s : states) {
                if (l == s) out.push_back(a);
            }
        }
        return out;
    }

    // Muse's item of child a, with its controlStatus.
    std::string child_line(const std::string& method, const std::string& a, const std::string& status) const {
        return notify(method, R"({"itemId":)" + js(a) + R"(,"kind":"subagent","status":"inProgress","agentPath":)" +
                                  js(paths_.at(a)) + R"(,"subagentId":)" + js("subagent-" + a) +
                                  R"(,"role":"worker","controlStatus":)" + js(status) + "}");
    }

    std::string call_item(const std::string& c, const std::string& status, const std::string& extra) const {
        const std::string args = R"({"command_id":"spawn-)" + c + R"(","role":"worker","task_name":")" +
                                 calls_.at(c).task + R"(","objective":"work"})";
        return R"({"itemId":)" + js(c) + R"(,"kind":"toolCall","tool":"subagent_spawn","callId":)" +
               js("call_" + c) + R"(,"status":)" + js(status) + R"(,"args":)" + js(args) + extra + "}";
    }

    void step(const Forced* forced = nullptr) {
        struct Choice {
            std::string op, sub;
            double weight;
        };
        std::vector<Choice> choices;
        std::vector<std::string> open_made, open_bare, makers_open, makers_late, waiting_kids, runnable, alive;
        for (const auto& [c, call] : calls_) {
            if (call.state == "open") (made(c) ? open_made : open_bare).push_back(c);
            if (call.state == "open" && !made(c)) makers_open.push_back(c);
            if (call.state == "late" && !made(c)) makers_late.push_back(c);
        }
        for (const auto& a : life_in({"wait"})) {
            waiting_kids.push_back(a);
            const auto& m = maker_[a];
            if (m == kNoRoot || !calls_[m].failed) runnable.push_back(a);
        }
        alive = life_in({"wait", "run"});
        if (!open_ && !in_turn_) choices.push_back({"send", "", 3});
        if (in_turn_) choices.push_back({"call", "", 3});
        if (!makers_open.empty()) choices.push_back({"item", "open", 5});
        if (!makers_late.empty()) choices.push_back({"item", "late", 0.3});
        choices.push_back({"item", "root", 0.3});
        if (!open_made.empty()) choices.push_back({"callend", "made", 4});
        if (!open_bare.empty()) choices.push_back({"callend", "bare", 0.6});
        if (!runnable.empty()) choices.push_back({"run", "", 1});
        if (!waiting_kids.empty()) choices.push_back({"same", "", 1.5});
        if (!alive.empty()) choices.push_back({"end", "", 0.6});
        // A turn completes once its tool calls are answered, as a rule: one that ends with a call open is rare.
        if (in_turn_) choices.push_back({"done", "", open_made.empty() && open_bare.empty() ? 1.2 : 0.1});
        if (!hq_.empty()) choices.push_back({"read", "", 6});
        if (open_ && adapter_->muse_stuck_ready()) choices.push_back({"tell", "", 2});
        if (adapter_->muse_spawns().stuck() == MuseSpawns::Stuck::Sent) {
            choices.push_back({"took", "", 2});
            choices.push_back({"refused", "", 1});
        }
        choices.push_back({"restart", "", 0.25});
        double total = 0;
        for (const auto& c : choices) total += c.weight;
        double x = std::uniform_real_distribution<double>(0, total)(rng_);
        std::size_t k = 0;
        for (; k + 1 < choices.size(); ++k) {
            if (x < choices[k].weight) break;
            x -= choices[k].weight;
        }
        Record r;
        r.op = forced ? forced->op : choices[k].op;
        const std::string& op = r.op;
        const std::string& sub = forced ? forced->sub : choices[k].sub;
        if (op == "send") {
            ++turns_;
            in_turn_ = open_ = true;
            // The session manager opens the turn, and Muse answers turn/start with the turn's id.
            const std::uint64_t id = ++next_req_;
            adapter_->begin_turn_context(id, "go on", false, false, 1000);
            answer(id, R"("result":{"status":"accepted","turnId":"turn-)" + std::to_string(turns_) + R"("})");
        } else if (op == "call") {
            const std::string c = "c" + std::to_string(++next_call_);
            const std::string t = forced ? forced->task : pick(kTasks);
            calls_[c] = Call{"open", t, false, turns_};
            hq_.push_back({"call", c, t, false, notify("item/started", call_item(c, "inProgress", ""))});
            r.c = c;
            r.t = t;
        } else if (op == "item") {
            const std::string a = "a" + std::to_string(++next_agent_);
            const std::string c = forced                ? forced->target
                                  : sub == "open" ? pick(makers_open)
                                  : sub == "late" ? pick(makers_late)
                                                  : kNoRoot;
            std::string task;
            if (c == kNoRoot) {
                paths_[a] = "main/" + pick(kTasks) + "/" + std::to_string(next_agent_) + "/" + a;  // a child's own
            } else {
                Call& call = calls_[c];
                task = call.task;
                paths_[a] = "main/" + task + "/" + std::to_string(next_agent_);
                if (call.turn != turns_) ++reached_["late-next-turn"];
                if (call.state == "late") call.state = "over";
            }
            const bool w = forced != nullptr || (c != kNoRoot && calls_[c].failed) || chance(0.7);
            maker_[a] = c;
            life_[a] = w ? "wait" : "run";
            hq_.push_back({w ? "wait" : "start", a, task, false,
                           child_line("item/started", a, w ? "accepted" : "running")});
            r.a = a;
            r.c = c;
            r.w = w;
        } else if (op == "callend") {
            const std::string c = forced ? forced->target : pick(sub == "made" ? open_made : open_bare);
            Call& call = calls_[c];
            bool may_fail = true;
            for (const auto& [a, m] : maker_) {
                if (m == c && life_[a] != "wait") may_fail = false;
            }
            const bool ok = forced ? forced->ok : !may_fail || chance(0.4);
            const bool conflict = forced ? forced->conflict : !ok && chance(0.6);
            call.state = made(c) ? "over" : "late";
            call.failed = !ok;
            std::string extra;
            if (ok) {
                extra = R"(,"visibleOutput":"{\"status\":\"accepted\"}")";
            } else {
                const std::string why = std::string("background task failed: ") +
                                        (conflict ? std::string(kMuseAdmissionConflict) : "root_capacity_exhausted");
                extra = R"(,"failureReason":)" + js(why) + R"(,"visibleOutput":)" + js("tool failed: " + why);
            }
            hq_.push_back({ok ? "callok" : "callfail", c, "", conflict,
                           notify("item/completed", call_item(c, ok ? "completed" : "failed", extra))});
            r.c = c;
            r.ok = ok;
            r.conflict = conflict;
        } else if (op == "run") {
            const std::string a = pick(runnable);
            life_[a] = "run";
            hq_.push_back({"start", a, "", false, child_line("item/updated", a, "running")});
            r.a = a;
        } else if (op == "same") {
            const std::string a = forced ? forced->target : pick(waiting_kids);
            hq_.push_back({"wait", a, "", false, child_line("item/updated", a, "accepted")});
            r.a = a;
        } else if (op == "end") {
            const std::string a = pick(alive);
            life_[a] = "ended";
            hq_.push_back({"end", a, "", false, child_line("item/updated", a, "resultReady")});
            r.a = a;
        } else if (op == "done") {
            in_turn_ = false;
            for (auto& [c, call] : calls_) {
                if (call.state == "open") call.state = made(c) ? "over" : "late";
            }
            hq_.push_back({"done", "", "", false,
                           R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"walk",)"
                           R"("terminal":"completed"}})"});
        } else if (op == "read") {
            read();
        } else if (op == "tell") {
            if (faulty_.empty() && !adapter_->muse_stuck_ready()) {
                std::fprintf(stderr, "muse_spawns_walk: the line was told when the code would not\n");
                std::exit(1);
            }
            told_ = ++next_req_;
            (void)adapter_->encode_steer(told_, turns_, told_, "walk", "the stuck line");
            adapter_->muse_stuck_sent();
        } else if (op == "took") {
            answer(told_, R"("result":{})");
            ++reached_["said"];
        } else if (op == "refused") {
            answer(told_, R"("error":{"code":-32030,"message":"already_terminal"})");
            ++reached_["refused"];
        } else if (op == "restart") {
            if (adapter_->muse_spawns().stuck() != MuseSpawns::Stuck::No) ++reached_["restart-after-stuck"];
            ++hosts_;
            new_host();
        }
        snapshot(r);
        records_.push_back(std::move(r));
    }

    // Muse's answer to a request of the session manager's: no answer here may fail a turn.
    void answer(std::uint64_t id, const std::string& body) {
        std::vector<proto::DriverMessage> events;
        const Status st = adapter_->feed_vendor_line(R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + "," + body + "}",
                                                     open_ ? turns_ : 0, events);
        if (!st.is_ok() || !events.empty()) {
            std::fprintf(stderr, "muse_spawns_walk: an answer made %zu events\n", events.size());
            std::exit(1);
        }
    }

    void read() {
        const Msg m = hq_.front();
        hq_.pop_front();
        const MuseSpawns& s = adapter_->muse_spawns();
        const bool was_stalled = s.is_stalled(m.who);
        const bool was_tied = s.tied().count(m.who) != 0;
        bool open_same = false;
        for (const auto& [_, call] : s.calls()) open_same = open_same || call.task == m.task;
        const auto stalled_before = s.stalled().size();
        const auto stuck_before = s.stuck();
        std::vector<proto::DriverMessage> events;
        const Status st = adapter_->feed_vendor_line(m.line, open_ ? turns_ : 0, events);
        if (!st.is_ok()) {
            std::fprintf(stderr, "muse_spawns_walk: the adapter refused %s\n", m.line.c_str());
            std::exit(1);
        }
        for (const auto& e : events) {
            if (const auto* ca = std::get_if<proto::ChildAgents>(&e)) reported_ = ca->count;
        }
        if (m.kind == "done") open_ = false;
        const MuseSpawns& after = adapter_->muse_spawns();
        if (m.kind == "callfail" && was_tied) ++reached_["tied-fail"];
        if (m.kind == "callfail" && after.stalled().size() > stalled_before) ++reached_["stall"];
        if (m.kind == "wait" && was_stalled && after.is_stalled(m.who)) ++reached_["same-stalled"];
        if (m.kind == "call" && after.tied().count(m.who) != 0 && !open_same) ++reached_["owing-tie"];
        if (m.kind == "callfail" && m.conflict && stuck_before == MuseSpawns::Stuck::Said) {
            ++reached_["conflict-after-said"];
        }
    }

    void snapshot(Record& r) const {
        const MuseSpawns& s = adapter_->muse_spawns();
        r.open = open_;
        r.known = adapter_->active_child_ids();
        r.waiting = s.waiting();
        r.stalled = s.stalled();
        r.tied = s.tied();
        r.owing = s.owing();
        r.named = s.named();
        r.spawns = s.calls();
        r.reported = reported_;
        r.stuck = stuck_name(s.stuck());
        r.tried = adapter_->muse_stuck_tried();
    }

    std::mt19937_64 rng_;
    int steps_;
    std::string faulty_;
    std::unique_ptr<HarnessAdapter> adapter_;
    int turns_ = 0, hosts_ = 0, next_agent_ = 0, next_call_ = 0;
    bool in_turn_ = false, open_ = false;
    std::map<std::string, Call> calls_;
    std::map<std::string, std::string> maker_, life_, paths_;
    std::deque<Msg> hq_;
    std::uint32_t reported_ = 0;
    std::uint64_t next_req_ = 0, told_ = 0;
    std::vector<Record> records_;
    std::map<std::string, int> reached_;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s <seed> <steps> <out.tla> [--faulty-<fault>] [--reach]\n", argv[0]);
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    const std::string out = argv[3];
    std::string faulty;
    bool reach = false;
    static const std::set<std::string> kFaults = {"untied", "forgot", "crossed", "twice", "unseen", "untaken"};
    for (int i = 4; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.rfind("--faulty-", 0) == 0 && kFaults.count(arg.substr(9))) {
            faulty = arg.substr(9);
        } else if (arg == "--reach") {
            reach = true;
        } else {
            std::fprintf(stderr, "muse_spawns_walk: unknown argument %s\n", arg.c_str());
            return 2;
        }
    }
    Walk walk(seed, steps, faulty);
    walk.run();

    std::ofstream f(out);
    f << "------------------------- MODULE MuseSpawnsTraceData -------------------------\n"
         "\\* Written by app/drivers/tests/muse_spawns_walk.cpp: a trace of the C++ Muse adapter's spawn calls, for\n"
         "\\* MuseSpawnsTrace.tla.\n"
         "EXTENDS Integers, TLC\n";
    std::vector<std::string> agents, calls;
    for (int i = 1; i <= walk.agents(); ++i) agents.push_back("a" + std::to_string(i));
    for (int i = 1; i <= walk.calls(); ++i) calls.push_back("c" + std::to_string(i));
    f << "TraceAgents == " << set_of(agents) << "\nTraceCalls == " << set_of(calls) << "\nTraceTasks == "
      << set_of(kTasks) << "\nTraceMaxTurn == " << kPool << "\nTraceMaxHosts == " << kPool
      << "\nTraceMaxSteps == " << kPool << "\nTrace == <<\n";
    const auto& recs = walk.records();
    std::map<std::string, int> kinds;
    for (std::size_t i = 0; i < recs.size(); ++i) {
        const Record& r = recs[i];
        std::string spawns = "{";
        bool first = true;
        for (const auto& [c, call] : r.spawns) {
            spawns += (first ? "" : ", ") + std::string("[call |-> ") + q(c) + ", task |-> " + q(call.task) +
                      ", items |-> " + set_of(call.items) + "]";
            first = false;
        }
        spawns += "}";
        std::string owing = "{";
        first = true;
        for (const auto& [t, n] : r.owing) {
            owing += (first ? "" : ", ") + std::string("[task |-> ") + q(t) + ", n |-> " + std::to_string(n) + "]";
            first = false;
        }
        owing += "}";
        f << "    [op |-> " << q(r.op) << ", a |-> " << q(r.a) << ", c |-> " << q(r.c) << ", t |-> " << q(r.t)
          << ", w |-> " << b(r.w) << ", ok |-> " << b(r.ok) << ", conflict |-> " << b(r.conflict)
          << ", open |-> " << b(r.open) << ", known |-> " << set_of(r.known) << ", waiting |-> " << set_of(r.waiting)
          << ", stalled |-> " << set_of(r.stalled) << ", spawns |-> " << spawns << ", tied |-> " << set_of(r.tied)
          << ", owing |-> " << owing << ", named |-> " << set_of(r.named)
          << ", reported |-> " << r.reported << ", stuck |-> " << q(r.stuck) << ", tried |-> " << b(r.tried) << "]"
          << (i + 1 < recs.size() ? ",\n" : "\n");
        ++kinds[r.op];
    }
    f << ">>\n=============================================================================\n";
    f.close();
    std::printf("{\"faulty\": \"%s\", \"steps\": {", faulty.c_str());
    bool first = true;
    for (const auto& [k, n] : kinds) {
        std::printf("%s\"%s\": %d", first ? "" : ", ", k.c_str(), n);
        first = false;
    }
    std::printf("}, \"reached\": {");
    first = true;
    for (const auto& [k, n] : walk.reached()) {
        std::printf("%s\"%s\": %d", first ? "" : ", ", k.c_str(), n);
        first = false;
    }
    std::printf("}}\nrecords %zu\n", recs.size());
    if (reach) {
        int missing = 0;
        for (const char* want : {"tied-fail", "stall", "same-stalled", "late-next-turn", "owing-tie", "said", "refused",
                                 "conflict-after-said", "restart-after-stuck"}) {
            if (walk.reached().count(want) == 0) {
                std::fprintf(stderr, "muse_spawns_walk: seed %llu did not reach %s\n",
                             static_cast<unsigned long long>(seed), want);
                ++missing;
            }
        }
        if (missing != 0) return 1;
    }
    return 0;
}
