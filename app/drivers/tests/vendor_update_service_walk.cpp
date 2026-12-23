// A seeded random walk of the real server half of the vendor CLI updater (app/drivers/vendor_update_service.h: Service,
// with a real Engine and the real steps, over a fake machine, store and job coordinator), written as a TLA+ trace for
// models/VendorUpdateServiceTrace.tla, which checks that it is a behaviour of models/VendorUpdateService.tla.
//
// The world: two harnesses, claude (its program a link to a file per version: installed beside, the link switched)
// and antigravity (its program one file, replaced in place). The vendor publishes newer versions; the fake canary
// says the AIs are not ready on some (the update goes back). The loop ticks the service with both harnesses in use
// (quiet or not); the coordinator runs each job's work on a thread of its own and hands its end back to the loop; the
// work may throw part way (at any port it calls: it ends there, and its end still comes back, as the coordinator's
// fail_worker); the store may refuse a save, and the coordinator a job; the server may stop at any point: between
// steps, in the middle of a job's work (at any port), just after a step's book is saved, or just before its job is
// submitted. A stop destroys the Service and drops its jobs; the stored text and the machine stay, and the next
// Service opens what is stored. While the server is down the stored book may stop reading, and be repaired.
//
// Each record is the state after one step of the model: the service (down, up, broken; running), each book's phase
// in memory, the saved book (the stored text's "updating" lines), what a start runs (Service::start), the loop's
// place in a tick (seen from the hooks: a step's save, its submit), the jobs out, and the machine (whether each
// program answers a version not judged good: one a step installed that no end of a step took as kept). Records that
// change nothing are not written.
//
//   app_drivers_vendor_update_service_walk <seed> <steps> <out.tla> [--faulty-<fault>]
//
// The faulty walks plant a bug in the walk's own hooks and fakes (none in Service), and the un-faulted model must
// reject each: submitfirst's store says a step's book is saved but writes it only after the job is submitted;
// pinlate's start gate is read through a cache that sees a step's pin only after its job is submitted; inplacepin's
// table says antigravity installs beside (its program a link) while its updater replaces the file in place, so starts
// are pinned to the very file being replaced; freshbook's store answers a book that does not read as no book. No real
// time, files, processes or network.

#include "vendor_update_service.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nexus::app::drivers::vendor_update;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "vendor_update_service_walk: %s\n", why.c_str());
    std::exit(1);
}

enum class Fault { None, SubmitFirst, PinLate, InPlacePin, FreshBook };

const std::map<std::string, Fault> kFaults = {
    {"submitfirst", Fault::SubmitFirst}, {"pinlate", Fault::PinLate}, {"inplacepin", Fault::InPlacePin},
    {"freshbook", Fault::FreshBook},
};

const std::string kClaude = "claude";
const std::string kAgy = "antigravity";
const std::vector<std::string> kHarnesses = {kClaude, kAgy};
const std::string kClaudeProgram = "/h/bin/claude";
const std::string kKeep = "/keep";

// The server stopping (thrown from a port or a hook; nothing after it runs).
struct Stop {};
// A job's work ending part way (the coordinator's worker catches it, and hands the job's end back).
struct Abort : std::runtime_error {
    Abort() : std::runtime_error("the work ended part way") {}
};

std::string ver(int n) { return "1.0." + std::to_string(n); }
bool starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
std::string q(const std::string& s) { return "\"" + s + "\""; }

struct Entry {
    std::string h;
    std::string k;       // probe, look, check, update, recover
    std::string s = "queued";   // queued, ok, abort
    std::function<void()> work;
    std::function<void()> done;
};

struct PC {
    std::string h = "none", k = "none", s = "none";
    bool free() const { return s == "none"; }
};

class Walk {
public:
    Walk(std::uint64_t seed, Fault fault) : rng_(seed), fault_(fault) {
        agyLinked_ = fault_ == Fault::InPlacePin;
        agyProgram_ = agyLinked_ ? "/h/bin/agy" : "/h/agy";
        agyFile_ = agyLinked_ ? "/h/agy-real" : "/h/agy";
        if (agyLinked_) links_[agyProgram_] = agyFile_;
        links_[kClaudeProgram] = "/h/v/" + ver(1);
        files_["/h/v/" + ver(1)] = ver(1);
        files_[agyFile_] = ver(1);
        for (const std::string& h : kHarnesses) {
            latest_[h] = 2;
            good_[h].insert(ver(1));
        }
        Updater c;
        c.harness = kClaude;
        c.program = "claude";
        c.check = {"/usr/bin/curl", kClaude};
        c.install = {"{program}", "install", "{version}"};
        c.beside = true;
        Updater a;
        a.harness = kAgy;
        a.program = "agy";
        a.check = {"/usr/bin/curl", kAgy};
        a.install = {"{program}", "install", "{version}"};
        a.beside = fault_ == Fault::InPlacePin;   // the fault: the table says beside; its updater replaces in place
        table_ = {c, a};
        policy_.every_ms = 1000;
        record("init");   // the model's Init: not a record (the first record is a step from it)
        trace_.clear();
    }

    void run(std::size_t steps) {
        for (std::size_t n = 0; trace_.size() < steps && n < steps * 64; ++n) step();
    }

    std::size_t records() const { return trace_.size(); }
    std::size_t firedAt() const { return firedAt_; }

    bool fired() const {
        switch (fault_) {
            case Fault::None: return kept_ > 0 && recovered_ > 0 && unended_ > 0 && broken_ > 0 && refused_ > 0;
            case Fault::SubmitFirst: return deferredSubmitted_;
            case Fault::PinLate: return lateChanging_;
            case Fault::InPlacePin: return agyPinned_;
            case Fault::FreshBook: return freshOpen_;
        }
        return false;
    }

    void write(const std::string& path, std::uint64_t seed, const std::string& flag) const {
        std::ofstream out(path);
        out << "---- MODULE VendorUpdateServiceTraceData ----\n"
            << "\\* Written by app/drivers/tests/vendor_update_service_walk.cpp, seed " << seed
            << (flag.empty() ? "" : ", ") << flag << ".\n"
            << "EXTENDS Naturals, Sequences\n"
            << "TraceHarnesses == {\"claude\", \"antigravity\"}\nTraceBeside == {\"claude\"}\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    int roll(int n) { return static_cast<int>(rng_() % static_cast<std::uint64_t>(n)); }
    bool chance(int percent) { return roll(100) < percent; }

    const std::string& program(const std::string& h) const { return h == kClaude ? kClaudeProgram : agyProgram_; }

    std::string end(std::string p) const {
        for (int i = 0; i < 8; ++i) {
            const auto l = links_.find(p);
            if (l == links_.end()) break;
            p = l->second;
        }
        return p;
    }
    std::string version(const std::string& h) const {
        const auto f = files_.find(end(program(h)));
        return f == files_.end() ? std::string() : f->second;
    }
    std::string machine(const std::string& h) const {
        return good_.at(h).count(version(h)) != 0 ? "good" : "trial";
    }

    // ---- the fake machine, as a job's work sees it -----------------------------------------------------------------

    // Each port a job's work calls: where the walk's plan stops the server or ends the work part way.
    void point() {
        if (planAt_ < 0) return;
        if (calls_++ != planAt_) return;
        planAt_ = -1;
        if (planStop_) throw Stop{};
        throw Abort{};
    }

    Ports ports() {
        Ports p;
        p.run = [this](const std::vector<std::string>& argv, int) {
            point();
            Run r;
            if (argv.size() == 2 && argv[1] == "--version") {
                const auto f = files_.find(end(argv[0]));
                if (f == files_.end()) r.end = Run::End::NotFound;
                else r.out = f->second + " (fake)\n";
            } else if (argv.size() == 2 && argv[0] == "/usr/bin/curl") {
                r.out = ver(latest_[argv[1]]) + "\n";
            } else if (argv.size() == 3 && argv[1] == "install") {
                if (installFails_) {
                    r.code = 1;
                    r.err = "the vendor's server said no";
                    return r;
                }
                if (argv[0] == kClaudeProgram) {
                    files_["/h/v/" + argv[2]] = argv[2];
                    links_[kClaudeProgram] = "/h/v/" + argv[2];
                } else {
                    files_[agyFile_] = argv[2];   // replaced in place
                }
                changed("install");
            } else {
                r.end = Run::End::NotFound;
            }
            return r;
        };
        p.chain = [this](const std::string& path) {
            point();
            std::vector<Link> out;
            std::string at = path;
            for (int i = 0; i < 8; ++i) {
                const auto l = links_.find(at);
                if (l == links_.end()) break;
                out.push_back(Link{at, l->second});
                at = l->second;
            }
            return out;
        };
        p.real = [this](const std::string& path) {
            point();
            const std::string e = end(path);
            return files_.count(e) != 0 ? e : std::string();
        };
        p.exists = [this](const std::string& path) {
            point();
            return files_.count(path) != 0 || links_.count(path) != 0;
        };
        p.relink = [this](const std::string& link, const std::string& target, std::string*) {
            point();
            links_[link] = target;
            changed("back");
            return true;
        };
        p.keep = [this](const std::string& what, const std::string& dir, const std::string& name, std::string* kept,
                        std::string* detail) {
            point();
            const auto f = files_.find(what);
            if (f == files_.end()) {
                *detail = "nothing to keep";
                return false;
            }
            *kept = dir + "/" + name;
            files_[*kept] = f->second;
            return true;
        };
        p.restore = [this](const std::string& kept, const std::string& at, std::string* detail) {
            point();
            const auto f = files_.find(kept);
            if (f == files_.end()) {
                *detail = "no kept copy";
                return false;
            }
            files_[at] = f->second;
            changed("back");
            return true;
        };
        p.prune = [this](const std::string&, const std::string&) { point(); };
        p.entries = [this](const std::string& dir) {
            point();
            std::vector<std::string> out;
            for (const auto& [path, v] : files_) {
                (void)v;
                if (starts(path, dir + "/")) out.push_back(path.substr(dir.size() + 1));
            }
            return out;
        };
        p.canary = [this](const std::string& harness, std::vector<Ready>* ais, Note*) {
            point();
            const bool ready = breaks_.count(harness + " " + version(harness)) == 0;
            ais->push_back(Ready{"ai1", ready, ready ? "" : "its tools step failed"});
            return true;
        };
        return p;
    }

    // The machine changed under a job's work (from the worker's thread; the loop waits for it).
    void changed(const std::string& op) { record(op); }

    // ---- the store, the coordinator and the gate, as the hooks ---------------------------------------------------

    // Which harness's book a tick began a step on, and the step's kind, from the books before the tick.
    void begun() {
        for (const auto& [h, b] : svc_->engine().books()) {
            const auto w = before_.find(h);
            const Book* was = w == before_.end() ? nullptr : &w->second;
            std::string k;
            if (b.phase == Phase::Checking && (was == nullptr || was->phase != Phase::Checking)) k = "check";
            else if (b.phase == Phase::Updating && (was == nullptr || was->phase != Phase::Updating))
                k = b.interrupted ? "recover" : "update";
            else if (was == nullptr ? b.read : (b.read != was->read || b.last_check != was->last_check)) k = "look";
            if (k.empty()) continue;
            pc_ = PC{h, k, "begun"};
            return;
        }
        fail("a save in a tick with no step begun");
    }

    Service::Hooks hooks() {
        Service::Hooks hk;
        hk.submit = [this](const std::string& harness, std::function<void()> work, std::function<void()> done,
                           Note* why) {
            const bool step = !pc_.free();
            if (submitFails_) {
                why->kind = "job-refused";
                if (step) ++refused_;
                return false;
            }
            if (step && stopAtSubmit_) throw Stop{};
            Entry e;
            e.h = harness;
            e.k = step ? pc_.k : "probe";
            e.work = std::move(work);
            e.done = std::move(done);
            queue_.push_back(std::move(e));
            if (!step) {
                record("probe");
                return true;
            }
            const bool changing = pc_.k == "update" || pc_.k == "recover";
            if (fault_ == Fault::SubmitFirst && deferred_) {
                if (!deferredSubmitted_) firedAt_ = trace_.size() + 1;
                deferredSubmitted_ = true;
                pc_.s = "tosave";
                record("submit");
                store(*deferred_);
                deferred_.reset();
                pc_ = PC{};
                record("save");
                return true;
            }
            pc_ = PC{};
            record("submit");
            if (frozen_) {
                if (changing && !lateChanging_) firedAt_ = trace_.size();
                if (changing) lateChanging_ = true;
                frozen_.reset();
                record("pin");
            }
            return true;
        };
        hk.ports = [this](const std::string&, const std::string&, const std::vector<std::string>&) { return ports(); };
        hk.load = [this](std::string* text, bool* present, Note*) {
            if (corrupt_) {
                if (fault_ == Fault::FreshBook) {
                    *present = false;   // the fault: a book that does not read answered as none
                    return true;
                }
                *text = "not a book\n";
                *present = true;
                return true;
            }
            *text = book_;
            *present = !book_.empty();
            return true;
        };
        hk.save = [this](const std::string& text, Note* why) {
            if (inTick_ && pc_.free()) {
                begun();
                if (fault_ == Fault::PinLate && (pc_.k == "update" || pc_.k == "recover")) frozen_ = gates_;
                if (fault_ == Fault::InPlacePin && pc_.h == kAgy && pc_.k == "update") {
                    const StartGate g = svc_->start(kAgy, agyProgram_);
                    if (g.held.empty() && g.program != agyProgram_ && !agyPinned_) firedAt_ = trace_.size() + 1;
                    if (g.held.empty() && g.program != agyProgram_) agyPinned_ = true;
                }
                record("begin");
                if (saveFails_) {
                    why->kind = "store-refused";
                    return false;
                }
                if (fault_ == Fault::SubmitFirst) {
                    deferred_ = text;   // the fault: said saved, written only after the submit
                    return true;
                }
                store(text);
                pc_.s = "saved";
                record("save");
                if (stopAfterSave_) throw Stop{};
                return true;
            }
            if ((inTick_ && saveFails_) || (!inTick_ && doneSaveFails_)) {
                why->kind = "store-refused";
                return false;
            }
            store(text);
            return true;
        };
        hk.log = [](const std::string&, const Note&) {};
        return hk;
    }

    void store(const std::string& text) {
        if (corrupt_) overwrote_ = true;
        corrupt_ = false;
        book_ = text;
    }

    // ---- the walk's steps ----------------------------------------------------------------------------------------

    void open() {
        svc_ = std::make_unique<Service>(hooks(), kKeep, std::string(), Engine(table_));
        Note why;
        if (svc_->open(&why)) {
            state_ = "up";
            if (corrupt_ && !freshOpen_) firedAt_ = trace_.size() + 1;
            if (corrupt_) freshOpen_ = true;
        } else {
            state_ = "broken";
            ++broken_;
        }
        record("open");
    }

    void stop() {
        svc_.reset();
        queue_.clear();
        pc_ = PC{};
        deferred_.reset();
        frozen_.reset();
        state_ = "down";
        record("stop");
    }

    void tick() {
        before_ = svc_->engine().books();
        std::vector<InUse> use;
        for (const std::string& h : kHarnesses) use.push_back(InUse{h, program(h), {"ai1"}, chance(60)});
        if (chance(50)) std::swap(use[0], use[1]);
        saveFails_ = chance(6);
        submitFails_ = chance(6);
        stopAfterSave_ = chance(4);
        stopAtSubmit_ = chance(3);
        inTick_ = true;
        now_ += 1000;
        try {
            svc_->tick(now_, use, policy_);
        } catch (const Stop&) {
            inTick_ = false;
            stop();
            return;
        }
        inTick_ = false;
        saveFails_ = submitFails_ = stopAfterSave_ = stopAtSubmit_ = false;
        // A step begun that was not submitted ended in the tick (its book not saved, or its job refused).
        pc_ = PC{};
        frozen_.reset();
        record("tick");
    }

    void work(Entry& e) {
        calls_ = 0;
        planAt_ = -1;
        planStop_ = false;
        if (chance(14)) {
            planAt_ = roll(8);
            planStop_ = chance(45);
        }
        installFails_ = chance(10);
        bool stopped = false;
        bool aborted = false;
        const std::string was = machine(e.h);
        std::thread t([&] {
            try {
                e.work();
            } catch (const Stop&) {
                stopped = true;
            } catch (const Abort&) {
                aborted = true;
            }
        });
        t.join();
        planAt_ = -1;
        if (stopped) {
            stop();
            return;
        }
        e.s = aborted ? "abort" : "ok";
        if (aborted && e.k == "update" && machine(e.h) == "trial") ++unended_;
        (void)was;
        record("ended");
    }

    void done(std::deque<Entry>::iterator it) {
        Entry e = std::move(*it);
        queue_.erase(it);
        doneSaveFails_ = chance(5);
        e.done();
        doneSaveFails_ = false;
        if (e.s == "ok" && e.k == "update") {
            const Book* b = svc_->engine().book(e.h);
            if (b != nullptr && b->installed == version(e.h) && good_[e.h].insert(version(e.h)).second) ++kept_;
        }
        if (e.s == "ok" && e.k == "recover") ++recovered_;
        record("done");
    }

    void step() {
        if (state_ == "down") {
            const int r = roll(100);
            if (!corrupt_ && r < (fault_ == Fault::FreshBook ? 40 : 12)) {
                corrupt_ = true;
                record("corrupt");
            } else if (corrupt_ && r < 45) {
                corrupt_ = false;
                record("repair");
            } else {
                open();
            }
            return;
        }
        if (chance(3)) {
            stop();
            return;
        }
        if (state_ == "broken") return;
        if (chance(8)) {
            const std::string& h = kHarnesses[static_cast<std::size_t>(roll(2))];
            if (latest_[h] < 9) ++latest_[h];
            if (chance(40)) breaks_.insert(h + " " + ver(latest_[h]));
            return;
        }
        for (auto it = queue_.begin(); it != queue_.end(); ++it) {
            if (it->s == "queued") {
                if (chance(70)) work(*it);
                return;
            }
            if (chance(80)) done(it);
            return;
        }
        tick();
    }

    // ---- the record ----------------------------------------------------------------------------------------------

    std::map<std::string, std::string> gates() const {
        std::map<std::string, std::string> g;
        for (const std::string& h : kHarnesses) {
            if (!svc_) {
                g[h] = "run";
                continue;
            }
            const StartGate s = svc_->start(h, program(h));
            if (!s.held.empty() || s.program.empty()) g[h] = "held";
            else if (s.program == program(h)) g[h] = "run";
            else if (starts(s.program, kKeep + "/")) g[h] = "copy";
            else g[h] = "oldfile";
        }
        return g;
    }

    std::string phase(const std::string& h) const {
        if (state_ != "up") return "none";
        const Book* b = svc_->engine().book(h);
        if (b == nullptr) return "idle";
        if (b->interrupted) return b->phase == Phase::Updating ? "recovering" : "interrupted";
        switch (b->phase) {
            case Phase::Idle: return "idle";
            case Phase::Checking: return "checking";
            case Phase::Waiting: return "waiting";
            case Phase::Updating: return "updating";
        }
        return "?";
    }

    // The saved book's "updating" lines, per harness.
    std::string saved(const std::string& h) const {
        std::istringstream in(book_);
        std::string line, at;
        while (std::getline(in, line)) {
            if (starts(line, "harness ")) at = line.substr(8);
            else if (at == h && starts(line, "updating ")) return "updating";
        }
        return "idle";
    }

    template <class F> static std::string fn(F f) {
        std::string out = "[";
        bool first = true;
        for (const std::string& h : kHarnesses) {
            out += (first ? "" : ", ") + h + " |-> " + q(f(h));
            first = false;
        }
        return out + "]";
    }

    void record(const std::string& op) {
        gates_ = frozen_ ? *frozen_ : gates();
        const std::map<std::string, std::string> g = gates_;
        std::ostringstream r;
        r << "svc |-> " << q(state_) << ", stored |-> " << q(corrupt_ ? "corrupt" : "ok") << ", overwrote |-> "
          << (overwrote_ ? "TRUE" : "FALSE") << ", saved |-> " << fn([this](const std::string& h) { return saved(h); })
          << ", mem |-> " << fn([this](const std::string& h) { return phase(h); }) << ", gate |-> "
          << fn([&g](const std::string& h) { return g.at(h); }) << ", pc |-> [h |-> " << q(pc_.h) << ", k |-> "
          << q(pc_.k) << ", s |-> " << q(pc_.s) << "], running |-> "
          << (state_ == "up" && svc_->running() ? "TRUE" : "FALSE") << ", jobs |-> {";
        bool first = true;
        for (const Entry& e : queue_) {
            r << (first ? "" : ", ") << "[h |-> " << q(e.h) << ", k |-> " << q(e.k) << ", s |-> " << q(e.s) << "]";
            first = false;
        }
        r << "}, machine |-> " << fn([this](const std::string& h) { return machine(h); });
        const std::string state = r.str();
        if (state == last_) return;
        last_ = state;
        trace_.push_back("[op |-> " + q(op) + ", " + state + "]");
    }

    std::mt19937_64 rng_;
    Fault fault_;
    bool agyLinked_ = false;
    std::string agyProgram_, agyFile_;
    std::map<std::string, std::string> links_;
    std::map<std::string, std::string> files_;
    std::map<std::string, int> latest_;
    std::set<std::string> breaks_;                      // "<harness> <version>": the canary's AI is not ready on it
    std::map<std::string, std::set<std::string>> good_; // versions judged good (the first, and each kept)
    std::vector<Updater> table_;
    Policy policy_;
    std::uint64_t now_ = 0;

    std::unique_ptr<Service> svc_;
    std::string state_ = "down";
    std::string book_;                  // the stored text (the last saved; kept while it does not read)
    bool corrupt_ = false;
    bool overwrote_ = false;
    std::deque<Entry> queue_;
    PC pc_;
    std::map<std::string, Book> before_;
    std::optional<std::string> deferred_;
    std::optional<std::map<std::string, std::string>> frozen_;
    std::map<std::string, std::string> gates_;

    bool inTick_ = false, saveFails_ = false, submitFails_ = false, stopAfterSave_ = false, stopAtSubmit_ = false;
    bool doneSaveFails_ = false, installFails_ = false;
    int calls_ = 0, planAt_ = -1;
    bool planStop_ = false;

    int kept_ = 0, recovered_ = 0, unended_ = 0, broken_ = 0, refused_ = 0;
    bool deferredSubmitted_ = false, lateChanging_ = false, agyPinned_ = false, freshOpen_ = false;

    std::string last_;
    std::size_t firedAt_ = 0;   // a faulty walk: the record (from 1) its fault first shows in
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    Fault fault = Fault::None;
    std::string flag;
    if (argc == 5) {
        flag = argv[4];
        const std::string prefix = "--faulty-";
        const auto f = flag.compare(0, prefix.size(), prefix) == 0 ? kFaults.find(flag.substr(prefix.size()))
                                                                    : kFaults.end();
        if (f == kFaults.end()) argc = 0;
        else fault = f->second;
    }
    if (argc != 4 && argc != 5) {
        std::fprintf(stderr, "usage: app_drivers_vendor_update_service_walk <seed> <steps> <out.tla> "
                             "[--faulty-submitfirst | --faulty-pinlate | --faulty-inplacepin | --faulty-freshbook]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does (for the spec's walks: an update kept, a way back after a stop, an update ended part way after its
    // install, a book that did not read, a step's job refused; for a faulty one, the planted bug's effect).
    for (std::uint64_t attempt = 0; attempt < 2000; ++attempt) {
        Walk walk(seed + attempt * 7919, fault);
        walk.run(steps);
        if (walk.fired() && walk.records() >= steps) {
            walk.write(argv[3], seed, flag);
            std::printf("vendor_update_service_walk: seed %llu attempt %llu records %zu\n",
                        static_cast<unsigned long long>(seed), static_cast<unsigned long long>(attempt),
                        walk.records());
            if (fault != Fault::None) std::printf("vendor_update_service_walk: the fault first shows in record %zu\n",
                                                  walk.firedAt());
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 2000 attempts");
}
