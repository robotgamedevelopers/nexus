// A seeded random walk of the real harness update code (src/server/harness_update.h: Engine, check, look, update,
// besideInstall, over a fake machine) and the server's use of it (a step asked at each look of the server's, safe at
// any moment for a harness that installs beside running turns, else only with no turn open on the harness, the program
// pinned to its real file while an update runs), written as a TLA+ trace for models/HarnessUpdateTrace.tla, which
// checks that it is a behaviour of models/HarnessUpdate.tla.
//
// The world: the vendor publishes versions 1.0.1 to 1.0.<MaxVersion> in order; the harness's program links to its
// versions/ file, flipped by a fake updater (`install <version>` for a harness that can check, `update` for its newest
// for one that cannot); the clock ticks; two AIs start and end turns, on the version their start ran; an AI's start is
// refused as too old; the fake canary says the AI that was ready is not on the versions in Breaks. Each record names
// the step and the state after it, the book's and the world's (each version's file, as the fake disk holds it). Seeds
// 2, 5, 8, 11 and 14 take the harness as not Beside (it waits for a quiet moment); the others install beside the turns
// running, and their walks begin a step with a turn open at least once.
//
//   harness_update_walk <seed> <steps> <out.tla> [--faulty-busy | --faulty-keep | --faulty-nopin | --faulty-rate |
//                                                 --faulty-inplace]
//
// The faulty walks plant a bug in the server's use of the code: busy asks a step as if every moment were safe (an
// update during a turn); keep's canary ignores what it found (a version that stops an AI is kept); nopin leaves the
// program unpinned during the update (a start runs the version under trial); rate reads the policy's seconds as
// milliseconds (a check far more often than the interval); inplace's updater, on a harness taken as Beside, rewrites the
// file the program resolves to (the install replaces the binary a running turn uses). Each must be rejected (a
// deadlock). No real time, files, processes or network.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "server/harness_update.h"

namespace {

using namespace nexus;
using namespace nexus::server::harness;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "harness_update_walk: %s\n", why.c_str());
    std::exit(1);
}

enum class Fault { None, Busy, Keep, NoPin, Rate, InPlace };

constexpr int kMaxVersion = 5;
constexpr int kInterval = 2;      // ticks
constexpr int kMaxTime = 8;
constexpr std::uint64_t kTick = 1000;   // ms
const std::set<int> kBreaks = {3};
const std::vector<std::string> kAIs = {"a1", "a2"};
const std::string kProgram = "/h/bin/h";

std::string ver(int n) { return n == 0 ? std::string() : "1.0." + std::to_string(n); }
int num(const std::string& v) {
    if (v.empty()) return 0;
    const auto dot = v.find_last_of('.');
    return std::atoi(v.c_str() + dot + 1);
}

class Walk {
public:
    Walk(std::uint64_t seed, Fault fault) : rng_(seed), fault_(fault) {
        canCheck_ = seed % 2 == 0;
        ceiling_ = canCheck_ && seed % 3 == 0 ? 4 : 0;
        personPin_ = seed % 11 == 5;
        wantBack_ = seed % 4 == 3;
        // A residue of 3 (132, the attempts' stride, keeps it); busy is a fault only where the install is not beside.
        beside_ = fault_ == Fault::Busy ? false : fault_ == Fault::InPlace ? true : seed % 3 != 2;
        const std::string harness = canCheck_ ? "claude" : "grok";
        harness_ = harness;
        Updater u;
        u.harness = harness;
        u.program = "h";
        if (canCheck_) {
            u.check = {"fake-check"};
            u.install = {"{program}", "install", "{version}"};
        } else {
            u.install = {"{program}", "update"};
        }
        if (ceiling_ > 0) u.ceiling = ver(ceiling_);
        u.manual = "by hand";
        u.beside = beside_;
        engine_ = Engine({u});
        policy_.everyMs = fault_ == Fault::Rate ? 1 : kInterval * kTick;
        if (personPin_) policy_.pins[harness] = ver(1);
        installed_ = 1;
        files_[file(1)] = 1;
        link_ = file(1);
        for (const std::string& a : kAIs) turns_[a] = 0;
        // The server's first step on a harness: its version read. The trace starts after it.
        engine_.use(harness_, kProgram);
        Ports p = ports();
        const auto s = engine_.next(harness_, 0, policy_, true);
        if (!s || s->kind != StepKind::Look) fail("the first step of a harness is not a look");
        engine_.checked(harness_, 0, look(kProgram, p));
    }

    void run(std::size_t steps) {
        for (std::size_t n = 0; n < steps; ++n) step();
    }

    bool fired() const {
        switch (fault_) {
            case Fault::None:
                return personPin_ || (updates_ > 0 && (!wantBack_ || rolledBack_) && (!beside_ || besideBegun_));
            case Fault::Busy: return cut_;
            case Fault::Keep: return keptBreaker_;
            case Fault::NoPin: return onTrial_;
            case Fault::Rate: return early_;
            case Fault::InPlace: return rewroteUnderTurn_;
        }
        return false;
    }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        const char* f = fault_ == Fault::Busy ? ", --faulty-busy" : fault_ == Fault::Keep ? ", --faulty-keep"
                      : fault_ == Fault::NoPin ? ", --faulty-nopin" : fault_ == Fault::Rate ? ", --faulty-rate"
                      : fault_ == Fault::InPlace ? ", --faulty-inplace" : "";
        out << "---- MODULE HarnessUpdateTraceData ----\n"
            << "\\* Written by tests/server/harness_update_walk.cpp, seed " << seed << f << ".\n"
            << "EXTENDS Naturals, Sequences\n"
            << "TraceMaxVersion == " << kMaxVersion << "\nTraceInitial == 1\nTraceBreaks == " << setText(kBreaks)
            << "\nTraceCeiling == " << ceiling_ << "\nTraceInterval == " << kInterval << "\nTraceMaxTime == "
            << kMaxTime << "\nTraceAIs == {\"a1\", \"a2\"}\nTraceCanCheck == " << (canCheck_ ? "TRUE" : "FALSE")
            << "\nTracePersonPin == " << (personPin_ ? "TRUE" : "FALSE") << "\nTraceBeside == "
            << (beside_ ? "TRUE" : "FALSE") << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    static std::string file(int v) { return "/h/versions/" + ver(v); }

    static std::string setText(const std::set<int>& s) {
        std::string out = "{";
        for (int v : s) out += (out.size() > 1 ? ", " : "") + std::to_string(v);
        return out + "}";
    }

    bool chance(int in) { return std::uniform_int_distribution<int>(0, in - 1)(rng_) == 0; }

    // The version a path runs: the program through its link, or a versions/ file named directly (a pin).
    int versionAt(const std::string& path) const {
        const std::string real = path == kProgram ? link_ : path;
        const auto f = files_.find(real);
        return f == files_.end() ? 0 : f->second;
    }

    Ports ports() {
        Ports p;
        p.run = [this](const Command& c, int) {
            CommandResult r;
            r.end = CommandResult::End::Exited;
            if (c.arguments.size() == 1 && c.arguments[0] == "--version") {
                const int v = versionAt(c.program);
                if (v == 0) r.end = CommandResult::End::NotFound;
                r.out = ver(v) + " (fake)\n";
                return r;
            }
            if (c.program == "fake-check") {
                if (checkFails_) {
                    r.code = 6;
                    r.err = "could not resolve host";
                } else {
                    r.out = ver(latest_) + "\n";
                }
                return r;
            }
            // The updater: a named version, or the newest.
            if (installFails_) {
                r.code = 1;
                r.err = "download failed";
                return r;
            }
            const int v = c.arguments.size() >= 2 && c.arguments[0] == "install" ? num(c.arguments[1]) : latest_;
            if (v > installed_ && fault_ == Fault::InPlace) {
                // The planted updater: the new version written over the file the program resolves to.
                for (const auto& [a, t] : turns_) {
                    if (t != 0 && t == files_[link_]) rewroteUnderTurn_ = true;
                }
                files_[link_] = v;
                installed_ = v;
                installedNow_ = true;
                record("install");
            } else if (v > installed_) {
                files_[file(v)] = v;
                link_ = file(v);
                installed_ = v;
                installedNow_ = true;
                record("install");
            }
            return r;
        };
        p.chain = [this](const std::string& path) {
            std::vector<Link> out;
            if (path == kProgram) out.push_back(Link{kProgram, link_});
            return out;
        };
        p.real = [this](const std::string& path) { return path == kProgram ? link_ : path; };
        p.exists = [this](const std::string& path) { return files_.contains(path) || path == kProgram; };
        p.relink = [this](const std::string& link, const std::string& target, std::string*) {
            if (link != kProgram) return false;
            link_ = target;
            installed_ = versionAt(kProgram);
            return true;
        };
        p.keep = [this](const std::string& what, const std::string& dir, const std::string& name, std::string* k,
                        std::string*) {
            *k = dir + "/" + name;
            kept_[*k] = files_.at(what);
            return true;
        };
        p.restore = [this](const std::string& k, const std::string& at, std::string*) {
            files_[at] = kept_.at(k);
            return true;
        };
        p.prune = [](const std::string&, const std::string&) {};
        p.entries = [](const std::string&) { return std::vector<std::string>{}; };
        p.canary = [this](const std::string&, std::vector<Ready>* ais, std::string*) {
            // While the step runs, the AIs go on starting and ending turns.
            for (int n = std::uniform_int_distribution<int>(0, 2)(rng_); n > 0; --n) startOrEnd();
            ais->clear();
            const bool broken = kBreaks.contains(installed_) && fault_ != Fault::Keep;
            for (const std::string& a : kAIs) ais->push_back(Ready{a, !broken, broken ? "its tools step failed" : ""});
            return true;
        };
        return p;
    }

    bool quiet() const {
        for (const auto& [a, v] : turns_) {
            if (v != 0) return false;
        }
        return true;
    }

    // What the model's Check needs (DueTimer \/ DueOld), from the walk's own record of the book.
    bool due(const Book& b) const {
        const bool timer = !b.lastCheck || now_ * kTick >= *b.lastCheck + kInterval * kTick;
        return timer || (b.tooOld && b.tooOldSeen != b.installed);
    }

    void startOrEnd() {
        const std::string& a = kAIs[std::uniform_int_distribution<std::size_t>(0, kAIs.size() - 1)(rng_)];
        if (turns_[a] == 0) {
            // The start runs the drivers' program, pinned to its real file while a step runs.
            const auto pin = pins_.find(kProgram);
            turns_[a] = versionAt(pin == pins_.end() ? kProgram : pin->second);
            const Book* b = engine_.books().contains(harness_) ? &engine_.books().at(harness_) : nullptr;
            if (b != nullptr && b->phase == Phase::Updating && turns_[a] != num(b->from)) onTrial_ = true;
            record("start", a);
        } else {
            turns_[a] = 0;
            record("end", a);
        }
    }

    void step() {
        switch (std::uniform_int_distribution<int>(0, 7)(rng_)) {
            case 0:
                if (now_ < kMaxTime) {
                    ++now_;
                    record("tick");
                }
                break;
            case 1:
                if (latest_ < kMaxVersion) {
                    ++latest_;
                    record("publish");
                }
                break;
            case 2:
                if (!engine_.books().at(harness_).tooOld) {
                    engine_.refusedStart(harness_);
                    record("refused");
                }
                break;
            case 3:
            case 4: startOrEnd(); break;
            default: server(); break;
        }
    }

    // One look of the server's at the harness: the step running, if one is, goes on; else the next step is asked.
    void server() {
        Book& b = *engine_.book(harness_);
        if (b.phase == Phase::Checking) {
            checkFails_ = chance(4);
            Ports p = ports();
            const CheckResult r = check(*engine_.updater(harness_), kProgram, p);
            engine_.checked(harness_, now_ * kTick, r);
            record("checked");
            return;
        }
        if (pending_) {
            runUpdate();
            return;
        }
        const Phase was = b.phase;
        const bool wasDue = due(b);
        // The server's rule: any moment for an install beside the turns running (besideInstall, from the real code),
        // else a quiet one.
        Ports here = ports();
        const bool beside = besideInstall(*engine_.updater(harness_), here.chain(kProgram));
        const bool q = fault_ == Fault::Busy ? true : quiet() || beside;
        const std::optional<Step> s = engine_.next(harness_, now_ * kTick, policy_, q);
        if (!s) {
            if (was == Phase::Idle && b.phase == Phase::Waiting) {
                if (!wasDue) early_ = true;
                record("check");
            }
            return;
        }
        switch (s->kind) {
            case StepKind::Check:
                if (!wasDue) early_ = true;
                record("check");
                break;
            case StepKind::Look: {
                Ports p = ports();
                engine_.checked(harness_, now_ * kTick, look(kProgram, p));
                record("look");
                break;
            }
            case StepKind::Update:
            case StepKind::Recover:
                if (!quiet() && !beside) cut_ = true;
                if (!quiet()) besideBegun_ = true;
                if (fault_ != Fault::NoPin) pins_[kProgram] = link_;
                pending_ = true;
                target_ = s->target;
                record(quiet() ? "begin" : "begin-beside");
                break;
        }
    }

    void runUpdate() {
        pending_ = false;
        installedNow_ = false;
        installFails_ = chance(5);
        Ports p = ports();
        const Book& b = *engine_.book(harness_);
        const Result r = update(*engine_.updater(harness_), kProgram, target_, "/keep", b.refused, p);
        if (r.end == Result::End::Kept && kBreaks.contains(num(r.to))) keptBreaker_ = true;
        if (r.end == Result::End::RolledBack) rolledBack_ = true;
        engine_.updated(harness_, now_ * kTick, r);
        pins_.clear();
        if (installedNow_) {
            ++updates_;
            record("canary");
        } else {
            record("install");
        }
    }

    void record(const std::string& op, const std::string& ai = {}) {
        const Book& b = engine_.books().at(harness_);
        std::string phase(phaseName(b.phase));
        if (b.phase == Phase::Updating) phase = installed_ != num(b.from) ? "canary" : "updating";
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", ai |-> \"" << ai << "\", now |-> " << now_ << ", latest |-> " << latest_
          << ", installed |-> " << installed_ << ", phase |-> \"" << phase << "\", target |-> " << num(b.target)
          << ", lastCheck |-> " << (b.lastCheck ? *b.lastCheck / kTick : 0) << ", never |-> "
          << (b.lastCheck ? "FALSE" : "TRUE") << ", refused |-> {";
        bool first = true;
        for (const std::string& v : b.refused) {
            r << (first ? "" : ", ") << num(v);
            first = false;
        }
        r << "}, held |-> " << num(b.held) << ", tooOld |-> " << (b.tooOld ? "TRUE" : "FALSE") << ", tooOldSeen |-> "
          << num(b.tooOldSeen) << ", keep |-> " << (b.phase == Phase::Updating ? num(b.from) : 0) << ", turns |-> [";
        first = true;
        for (const std::string& a : kAIs) {
            r << (first ? "" : ", ") << a << " |-> " << turns_.at(a);
            first = false;
        }
        r << "], disk |-> <<";
        for (int v = 1; v <= kMaxVersion; ++v) {
            const auto f = files_.find(file(v));
            r << (v > 1 ? ", " : "") << (f == files_.end() ? 0 : f->second);
        }
        r << ">>]";
        trace_.push_back(r.str());
    }

    std::mt19937_64 rng_;
    Fault fault_;
    bool canCheck_ = false;
    int ceiling_ = 0;
    bool personPin_ = false;
    bool wantBack_ = false;          // this seed's walk must go back from a version once
    bool beside_ = false;            // the harness installs beside the turns running (Updater::beside)
    bool besideBegun_ = false;       // a step began with a turn open
    bool rolledBack_ = false;
    std::string harness_;
    Engine engine_{std::vector<Updater>{}};
    Policy policy_;
    int now_ = 0;
    int latest_ = 1;
    int installed_ = 1;
    std::map<std::string, int> files_;
    std::map<std::string, int> kept_;
    std::string link_;
    std::map<std::string, std::string> pins_;
    std::map<std::string, int> turns_;
    bool pending_ = false;
    std::string target_;
    bool checkFails_ = false;
    bool installFails_ = false;
    bool installedNow_ = false;
    int updates_ = 0;
    bool cut_ = false, keptBreaker_ = false, onTrial_ = false, early_ = false, rewroteUnderTurn_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    Fault fault = Fault::None;
    if (argc == 5) {
        const std::string f = argv[4];
        if (f == "--faulty-busy") fault = Fault::Busy;
        else if (f == "--faulty-keep") fault = Fault::Keep;
        else if (f == "--faulty-nopin") fault = Fault::NoPin;
        else if (f == "--faulty-rate") fault = Fault::Rate;
        else if (f == "--faulty-inplace") fault = Fault::InPlace;
        else argc = 0;
    }
    if (argc != 4 && argc != 5) {
        std::fprintf(stderr, "usage: harness_update_walk <seed> <steps> <out.tla> [--faulty-busy | --faulty-keep | "
                             "--faulty-nopin | --faulty-rate | --faulty-inplace]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does (an update for the spec's walks; the planted bug's effect for a faulty one). The seed's parity and
    // residues choose the harness (one that checks, one that cannot), the ceiling, the person's pin and (every fourth
    // seed from 3) a walk that goes back from a version that stops an AI, kept across the attempts.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed + attempt * 132, fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 1000 attempts");
}
