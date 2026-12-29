// Drives the real C++ Grok child batch (app/drivers/grok_batch.h: GrokBatchRunner's nexus_child_batch tool, its
// workers' ends, the host's ends by turn_end and host_end, and the batch ledger: save_ledger, attach_ledger, restore
// and the sweep of left children) with a seeded random walk, and writes its trace as a TLA+ module
// (GrokChildBatchTraceData.tla) for models/GrokChildBatchTrace.tla, under which TLC checks the trace is a behaviour of
// models/GrokChildBatch.tla. Ported from v1's drivers/rpc/grok_batch_walk.py (v1.0.80).
//
//   app_drivers_grok_batch_walk <seed> <steps> <out.tla> [--faulty-<fault>]
//
// The walk plays the AI (submits, a submit with no prompt, an id given again, cancels, and reads of its status, whose
// task lines it parses), the workers (a fake host whose children the walk ends with a result or a failure, or leaves
// waiting on a tool), the host's ends every way the driver ends it, and the driver process dying: the runner is
// dropped (a dead process writes nothing), some of its children outliving it, and the next driver is a new runner on
// the same account home, bound to the same conversation, whose sweep of left children is the walk's.
//
// A pure function of its arguments: the random numbers come from the seed, the clock is a counter, the ledger is
// written in a private temporary directory beside the output.
//
// Faults, each of which TLC must reject: no-persist (the driver before the ledger: each driver's ledger is new, so a
// restart keeps nothing); clear-reason (the driver before turn_end: a failed turn or an ended host told "conversation
// cleared"); no-sweep (a restore leaves the old driver's children running); malformed (the child session/new the
// harness refuses for its params, 2026-12-14); cancel-unstarted (a cancel's refill promotes a task but no child is
// started for it); finish-any-stop (a child's turn Grok cancelled taken as its result).

#include "grok_batch.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::drivers;
using namespace nexus::app::drivers::grok_batch;

constexpr int kTasks = 120;
constexpr int kCap = 2;
constexpr int kMaxSubmits = 100000;  // bounds the walk never reaches
constexpr int kMaxRestarts = 100000;
const char* const kConversation = "walk-conversation";
const char* const kFailed = "grok worker exited before answering";
const char* const kParams = R"({"code":-32602,"data":"mcpServers[0]: missing field","message":"Invalid params"})";

std::vector<std::string> task_names() {
    std::vector<std::string> out;
    for (int i = 1; i <= kTasks; ++i) out.push_back("t" + std::to_string(i));
    return out;
}

std::string why_of(const BatchTask& t) {
    if (t.state != TaskState::Refused && t.state != TaskState::Cancelled) return "";
    const std::string& r = t.reason;
    if (r == "missing or empty prompt") return "invalid";
    if (r.rfind("worker failed: " + std::string(kWorkerStopped), 0) == 0) return "stopped";
    if (r.rfind("worker failed:", 0) == 0) return r.find("Invalid params") != std::string::npos ? "params" : "failed";
    if (r.rfind("lost:", 0) == 0) return "lost";
    if (r.rfind("its Grok host ended:", 0) == 0 || r == kHostEnded) return "host";
    if (r == kCancelledByParent) return "user";
    if (r == kStoppedByUser) return "stop";
    if (r == kDriverStopped) return "driver";
    if (r == kTurnFailed) return "error";
    if (r == kConversationCleared) return "cleared";
    return "other";
}

struct WalkHost : GrokWorkerHost {
    std::set<std::string> live;
    bool drop_starts = false;
    void start(const BatchTask& t) override {
        if (!drop_starts) live.insert(t.id);
    }
    void terminate(const std::string& id) override { live.erase(id); }
};

struct Record {
    std::string op, a;
    bool up = false;
    std::map<std::string, std::string> mem, why, read;
    std::vector<std::string> queue, procs;
    bool stopped = false;
    std::uint64_t seq = 0;
};

class Walk {
public:
    Walk(std::uint64_t seed, int steps, std::string faulty, std::string root)
        : rng_(seed), steps_(steps), faulty_(std::move(faulty)), root_(std::move(root)), names_(task_names()) {
        for (const auto& t : names_) read_[t] = "none";
        home_ = new_home();
    }

    void run() {
        boot();
        for (int i = 0; i < steps_; ++i) {
            auto choices = options();
            double total = 0;
            for (const auto& c : choices) total += c.weight;
            double x = std::uniform_real_distribution<double>(0, total)(rng_);
            std::size_t k = 0;
            for (; k + 1 < choices.size(); ++k) {
                if (x < choices[k].weight) break;
                x -= choices[k].weight;
            }
            const auto& targets = choices[k].targets;
            const std::string a = targets[std::uniform_int_distribution<std::size_t>(0, targets.size() - 1)(rng_)];
            step(choices[k].op, a);
        }
    }

    const std::vector<Record>& records() const { return records_; }

private:
    struct Choice {
        std::string op;
        std::vector<std::string> targets;
        double weight;
    };

    std::string new_home() {
        const std::string h = root_ + "/account-" + std::to_string(homes_++);
        std::filesystem::create_directories(h);
#if !defined(_WIN32)
        ::chmod(h.c_str(), 0700);
#endif
        return h;
    }

    double tick() { return now_ += 0.5; }

    void boot() {
        host_ = std::make_unique<WalkHost>();
        GrokBatchRunner::Sweep sweep;
        if (faulty_ != "no-sweep") {
            sweep = [this](const std::string&) {
                const int n = static_cast<int>(orphans_.size());
                orphans_.clear();
                return n;
            };
        }
        runner_ = std::make_unique<GrokBatchRunner>(16, host_.get(), [this] { return tick(); }, sweep);
        if (faulty_ == "no-persist") home_ = new_home();
        runner_->attach_ledger(home_, kConversation);
    }

    std::map<std::string, std::string> mem() const {
        std::map<std::string, std::string> out;
        for (const auto& t : names_) {
            const BatchTask* bt = runner_ ? runner_->state().task(t) : nullptr;
            out[t] = bt ? std::string(state_name(bt->state)) : "none";
        }
        return out;
    }

    void record(const std::string& op, const std::string& a) {
        Record r;
        r.op = op;
        r.a = a;
        r.up = runner_ != nullptr;
        r.mem = mem();
        for (const auto& t : names_) {
            const BatchTask* bt = runner_ ? runner_->state().task(t) : nullptr;
            r.why[t] = bt ? why_of(*bt) : "";
        }
        if (runner_) {
            r.queue.assign(runner_->state().queue().begin(), runner_->state().queue().end());
            r.stopped = runner_->state().stopped();
            r.seq = runner_->state().batch_seq();
        }
        std::set<std::string> procs = orphans_;
        if (host_) procs.insert(host_->live.begin(), host_->live.end());
        r.procs.assign(procs.begin(), procs.end());
        r.read = read_;
        records_.push_back(std::move(r));
    }

    std::vector<Choice> options() {
        if (!runner_) return {{"boot", {""}, 1}};
        const auto m = mem();
        std::vector<std::string> fresh, again(submitted_.begin(), submitted_.end()), running, live_run, cancellable;
        for (const auto& t : names_) {
            if (!submitted_.count(t)) fresh.push_back(t);
            if (m.at(t) == "working" || m.at(t) == "waiting") {
                running.push_back(t);
                if (host_->live.count(t)) live_run.push_back(t);
            }
            if (m.at(t) == "queued" || m.at(t) == "working" || m.at(t) == "waiting") cancellable.push_back(t);
        }
        std::vector<Choice> c = {{"read", {""}, 0.6},      {"crash", {""}, 0.25},     {"submit", fresh, 3.0},
                                 {"bad", fresh, 0.3},      {"again", again, 0.3},     {"wait", running, 1.0},
                                 {"finish", live_run, 3.0}, {"refuse", live_run, 0.7}, {"stopped", live_run, 0.7}, {"cancel", cancellable, 0.5}};
        for (const char* e : {"stop", "driver", "error", "host", "cleared"}) c.push_back({"end", {e}, 0.12});
        std::vector<Choice> out;
        for (auto& x : c) {
            if (!x.targets.empty()) out.push_back(std::move(x));
        }
        return out;
    }

    static JsonValue one(const std::string& id, const std::string& prompt) {
        JsonValue::Object t;
        t["id"] = id;
        t["prompt"] = prompt;
        JsonValue::Array a;
        a.emplace_back(std::move(t));
        JsonValue::Object o;
        o["action"] = "submit";
        o["limit"] = kCap;
        o["tasks"] = JsonValue(std::move(a));
        return JsonValue(std::move(o));
    }

    static JsonValue status(const std::string& task_id = {}) {
        JsonValue::Object o;
        o["action"] = "status";
        if (!task_id.empty()) o["task_id"] = task_id;
        return JsonValue(std::move(o));
    }

    void parse(const std::string& text) {
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (line.rfind("- ", 0) != 0) continue;
            const auto sp = line.find(' ', 2);
            const auto lb = line.find(" [", 2);
            if (sp == std::string::npos || lb != sp) continue;
            const auto rb = line.find("] batch=", lb);
            if (rb == std::string::npos) continue;
            const std::string id = line.substr(2, sp - 2);
            if (read_.count(id)) read_[id] = line.substr(lb + 2, rb - lb - 2);
        }
    }

    void end(const std::string& event) {
        if (event == "cleared") {
            runner_->reconcile_clear();
            return;
        }
        const bool by_turn = std::uniform_real_distribution<double>(0, 1)(rng_) < 0.5;
        if (faulty_ == "clear-reason" && (event == "error" || event == "host")) {
            runner_->reconcile_clear();  // the driver before turn_end
            return;
        }
        EndHow how;
        if (event == "stop") {
            how = by_turn ? turn_end(TurnOutcome::Stopped, false) : host_end("the person stopped your turn", true, false);
        } else if (event == "driver") {
            const bool ok = std::uniform_int_distribution<int>(0, 1)(rng_) == 0;
            how = by_turn ? turn_end(ok ? TurnOutcome::Ok : TurnOutcome::Error, true)
                          : host_end("the person stopped your turn", false, true);
        } else if (event == "error") {
            how = turn_end(TurnOutcome::Error, false);
        } else {
            how = by_turn ? turn_end(TurnOutcome::Ok, false) : host_end("its account was signed out", false, false);
        }
        runner_->end(how);
    }

    void step(const std::string& op, const std::string& a) {
        if (op == "submit") {
            (void)runner_->handle_tool(one(a, "work " + a));
            submitted_.insert(a);
        } else if (op == "bad") {
            (void)runner_->handle_tool(one(a, "  "));
            submitted_.insert(a);
        } else if (op == "again") {
            (void)runner_->handle_tool(one(a, "again " + a));
        } else if (op == "wait") {
            runner_->worker_waiting(a, "running project_shell");
        } else if (op == "finish") {
            host_->live.erase(a);
            runner_->worker_finished(a, "result of " + a);
        } else if (op == "stopped") {
            // The worker's own conversation, its turn ended by Grok: what it says of its task goes to the runner.
            host_->live.erase(a);
            GrokWorkerSession worker("/room", std::nullopt, {}, "", "", "work");
            (void)worker.begin();
            std::vector<std::string> out;
            (void)worker.feed(R"({"id":1,"result":{}})", out);
            (void)worker.feed(R"({"id":2,"result":{"sessionId":"w"}})", out);
            const auto ev = worker.feed(R"({"id":3,"result":{"stopReason":"cancelled"}})", out);
            if (ev.kind == GrokWorkerSession::Event::Kind::Finished || faulty_ == "finish-any-stop") {
                runner_->worker_finished(a, ev.text);
            } else {
                runner_->worker_failed(a, ev.text);
            }
        } else if (op == "refuse") {
            host_->live.erase(a);
            runner_->worker_failed(a, faulty_ == "malformed" ? kParams : kFailed);
        } else if (op == "cancel") {
            JsonValue::Object o;
            o["action"] = "cancel";
            o["task_id"] = a;
            host_->drop_starts = faulty_ == "cancel-unstarted";
            (void)runner_->handle_tool(JsonValue(std::move(o)));
            host_->drop_starts = false;
        } else if (op == "end") {
            end(a);
        } else if (op == "read") {
            const std::string text = runner_->handle_tool(status())->text;
            for (auto& [_, v] : read_) v = "none";
            parse(text);
            if (text.find("more tasks omitted; filter by batch_id or task_id") != std::string::npos) {
                for (const auto& t : names_) {
                    if (read_[t] == "none") parse(runner_->handle_tool(status(t))->text);
                }
            }
        } else if (op == "crash") {
            // The process dies: it writes nothing more, and some of its children outlive it.
            for (const auto& t : host_->live) {
                if (std::uniform_real_distribution<double>(0, 1)(rng_) < 0.5) orphans_.insert(t);
            }
            runner_.reset();
            host_.reset();
        } else if (op == "boot") {
            boot();
        }
        record(op, a);
    }

    std::mt19937_64 rng_;
    int steps_;
    std::string faulty_;
    std::string root_;
    std::vector<std::string> names_;
    std::string home_;
    int homes_ = 0;
    double now_ = 1000.0;
    std::unique_ptr<WalkHost> host_;
    std::unique_ptr<GrokBatchRunner> runner_;
    std::set<std::string> orphans_;
    std::set<std::string> submitted_;
    std::map<std::string, std::string> read_;
    std::vector<Record> records_;
};

std::string q(const std::string& s) { return "\"" + s + "\""; }

std::string fn(const std::map<std::string, std::string>& m) {
    std::string out = "(";
    bool first = true;
    for (const auto& [k, v] : m) {
        if (!first) out += " @@ ";
        first = false;
        out += q(k) + " :> " + q(v);
    }
    return out + ")";
}

std::string seq_of(const std::vector<std::string>& v, const char* open, const char* close) {
    std::string out = open;
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + q(v[i]);
    return out + close;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s <seed> <steps> <out.tla> [--faulty-<fault>]\n", argv[0]);
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    const std::string out = argv[3];
    std::string faulty;
    static const std::set<std::string> kFaults = {"no-persist", "clear-reason", "no-sweep", "malformed",
                                                  "cancel-unstarted", "finish-any-stop"};
    for (int i = 4; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.rfind("--faulty-", 0) == 0 && kFaults.count(arg.substr(9))) {
            faulty = arg.substr(9);
        } else {
            std::fprintf(stderr, "grok_batch_walk: unknown argument %s\n", arg.c_str());
            return 2;
        }
    }
#if !defined(_WIN32)
    const std::filesystem::path dir = std::filesystem::absolute(out).parent_path();
    std::string tmpl = (dir / "grok-batch-walk-XXXXXX").string();
    if (!::mkdtemp(tmpl.data())) {
        std::perror("mkdtemp");
        return 1;
    }
    std::FILE* devnull = std::freopen("/dev/null", "w", stderr);  // the runner's own notes
    (void)devnull;
#else
    // Only remove a directory this walk created. Windows has no mkdtemp or /dev/null.
    const std::string tmpl = std::filesystem::absolute(out).string() + ".walk";
    if (!std::filesystem::create_directory(tmpl)) {
        std::fprintf(stderr, "Cannot create walk directory %s\n", tmpl.c_str());
        return 1;
    }
#endif
    Walk walk(seed, steps, faulty, tmpl);
    walk.run();
    std::filesystem::remove_all(tmpl);

    std::ofstream f(out);
    f << "----------------------- MODULE GrokChildBatchTraceData -----------------------\n"
         "\\* Written by app/drivers/tests/grok_batch_walk.cpp: a trace of the C++ Grok child batch, for\n"
         "\\* GrokChildBatchTrace.tla.\n"
         "EXTENDS TLC\n";
    f << "TraceTasks == " << seq_of(task_names(), "{", "}") << "\nTraceCap == " << kCap
      << "\nTraceMaxSubmits == " << kMaxSubmits << "\nTraceMaxRestarts == " << kMaxRestarts << "\nTrace == <<\n";
    const auto& recs = walk.records();
    std::map<std::string, int> kinds;
    int lost = 0;
    for (std::size_t i = 0; i < recs.size(); ++i) {
        const Record& r = recs[i];
        f << "    [op |-> " << q(r.op) << ", a |-> " << q(r.a) << ", up |-> " << (r.up ? "TRUE" : "FALSE")
          << ", mem |-> " << fn(r.mem) << ", why |-> " << fn(r.why) << ", queue |-> " << seq_of(r.queue, "<<", ">>")
          << ", stopped |-> " << (r.stopped ? "TRUE" : "FALSE") << ", seq |-> " << r.seq
          << ", procs |-> " << seq_of(r.procs, "{", "}") << ", read |-> " << fn(r.read) << "]"
          << (i + 1 < recs.size() ? ",\n" : "\n");
        ++kinds[r.op == "end" ? "end-" + r.a : r.op];
        for (const auto& [_, w] : r.why) lost += w == "lost";
    }
    f << ">>\n=============================================================================\n";
    f.close();
    std::printf("{\"faulty\": \"%s\", \"lost-seen\": %d, \"records\": %zu, \"steps\": {", faulty.c_str(), lost,
                recs.size());
    bool first = true;
    for (const auto& [k, n] : kinds) {
        std::printf("%s\"%s\": %d", first ? "" : ", ", k.c_str(), n);
        first = false;
    }
    std::printf("}}\nrecords %zu\n", recs.size());
    return 0;
}
