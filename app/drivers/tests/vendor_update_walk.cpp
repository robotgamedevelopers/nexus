// A seeded random walk of the real vendor update code (app/drivers/vendor_update.h: Engine, look, check, update,
// recover, kept_copy, over a fake machine) and the server's use of it (a step asked at each look of the server's, quiet
// only with no turn open on the harness, the program pinned while a step runs and, after a stop in the middle of one,
// to the copy kept of the version before), written as a TLA+ trace for models/VendorUpdateTrace.tla, which checks
// that it is a behaviour of models/VendorUpdate.tla. Ported from v1.0.80's tests/server/harness_update_walk.cpp.
//
// The world: the vendor publishes versions 1.0.1 to 1.0.<MaxVersion> in order; the harness's program links to its
// versions/ file, flipped by a fake updater (`install <version>` for a harness that can check, `update` for its newest
// for one that cannot), which may fail or leave a broken link (no version at all); on some seeds the install has
// Codex's shape (the program links to current/bin/h, and current to a release directory, kept whole), on others
// Claude's on macOS since 2.1.353 (two links: the program to versions/<v>, that to the program inside its bundle,
// bundles/<v>/h.app/Contents/MacOS/h; the updater switches the first);
// (mod 4620) it is nexus's own copy (own_copy: no program runs; the fake fetch places version v at own/h-<v>/h, and
// update() switches the program's link to it; on even ones the program starts as a file of its own, made a link by the
// first switch, and starts are pinned to the copy kept once there is one, pin_for, as the server does); the clock
// ticks; two AIs start and end turns, on the version their start ran; an AI's start is refused as too old; the fake
// canary says the AIs are not ready on the versions in Breaks; the server may stop in the middle of a step: while
// the copy is kept (a half-written copy is left under its temporary name), in the install (before or after it flips
// the link), at the canary, or on the way back (before or after a link is flipped back). The walk drops the book
// there and reads its text back, the machine as it is. Each record names the step and the state after it.
//
//   app_drivers_vendor_update_walk <seed> <steps> <out.tla> [--faulty-<fault>]
//
// The faulty walks plant a bug in the server's use of the code, and the un-faulted model must reject each (a step it
// cannot take: a deadlock): busy asks a step as if every moment were safe (an update during a turn); keep's canary
// ignores what it found (a version that stops an AI is kept); nopin leaves the program unpinned during the update;
// rate reads the policy's seconds as milliseconds; noback's machine lies that a broken link was flipped back (a failed
// update that leaves no working version); crashpin lifts the pin at a stop, as v1.0.80 does; anylink tells the book
// that any link is the link its updater switches (a program behind npm's link, its file replaced in place, then
// begins while turns run). On some seeds an updater that installs beside meets a program outside its own directory
// (its own file, or behind another installer's link, which the install replaces in place): the model's Beside is
// FALSE there, and the code must wait for no turn. An install beside may remove the version before; update() puts it
// back from the copy, and the walk checks at every record that each running turn's file is still there, on its
// version. No real time, files, processes or network.

#include "vendor_update.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers::vendor_update;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "vendor_update_walk: %s\n", why.c_str());
    std::exit(1);
}

enum class Fault { None, Busy, Keep, NoPin, Rate, NoBack, CrashPin, AnyLink };

const std::map<std::string, Fault> kFaults = {
    {"busy", Fault::Busy}, {"keep", Fault::Keep}, {"nopin", Fault::NoPin}, {"rate", Fault::Rate},
    {"noback", Fault::NoBack}, {"crashpin", Fault::CrashPin}, {"anylink", Fault::AnyLink},
};

constexpr int kMaxVersion = 5;
constexpr int kInterval = 2;      // ticks
constexpr int kMaxTime = 8;
constexpr std::uint64_t kTick = 1000;   // ms
const std::set<int> kBreaks = {3};
const std::vector<std::string> kAIs = {"a1", "a2"};
const std::string kProgram = "/h/bin/h";
const std::string kKeep = "/keep";

// The server stopping in the middle of a step (thrown from the canary's call; nothing in the step runs after it).
struct Stop {};

std::string ver(int n) { return n == 0 ? std::string() : "1.0." + std::to_string(n); }
int num(const std::string& v) {
    if (v.empty() || v[0] < '0' || v[0] > '9') return 0;
    const auto dot = v.find_last_of('.');
    return std::atoi(v.c_str() + dot + 1);
}

bool starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }

// Each link met resolving `path`, component by component (as Ports::chain), and the path it ends at.
std::vector<Link> chainIn(const std::map<std::string, std::string>& links, const std::string& path, std::string* end) {
    std::vector<Link> out;
    std::string cur = path;
    for (std::size_t hop = 0; hop <= links.size(); ++hop) {
        bool met = false;
        for (std::size_t at = 1; at <= cur.size();) {
            const std::size_t slash = cur.find('/', at);
            const std::string prefix = cur.substr(0, slash);
            if (const auto l = links.find(prefix); l != links.end()) {
                out.push_back(Link{prefix, l->second});
                cur = l->second + (slash == std::string::npos ? std::string() : cur.substr(slash));
                met = true;
                break;
            }
            if (slash == std::string::npos) break;
            at = slash + 1;
        }
        if (!met) break;
    }
    if (end != nullptr) *end = cur;
    return out;
}

// Paths under `at` (it, or inside it), relative to it ("" for `at` itself).
std::vector<std::string> under(const std::map<std::string, int>& files, const std::string& at) {
    std::vector<std::string> out;
    for (const auto& [path, v] : files) {
        (void)v;
        if (path == at) out.push_back("");
        else if (starts(path, at + "/")) out.push_back(path.substr(at.size()));
    }
    return out;
}

class Walk {
public:
    Walk(std::uint64_t seed, Fault fault) : rng_(seed), fault_(fault) {
        canCheck_ = seed % 2 == 0;
        ceiling_ = canCheck_ && seed % 3 == 0 ? 4 : 0;
        personPin_ = seed % 11 == 5;
        wantBack_ = seed % 4 == 3;
        wantStop_ = seed % 5 == 2 || fault_ == Fault::CrashPin;
        wantDead_ = seed % 7 == 4 || fault_ == Fault::NoBack;
        // A harness updated in place (Antigravity's shape) on seeds 2 mod 3, and always for the busy fault (one updated
        // beside its old version may begin while turns run); else beside, Codex's shape on some seeds.
        beside_ = seed % 3 != 2 && fault_ != Fault::Busy && fault_ != Fault::AnyLink;
        // In place: an updater that installs beside on a program outside its own directory on seeds 2 or 3 mod 4 (its
        // own file, or, on odd residues mod 7, behind another installer's link); else Antigravity's own updater.
        updaterBeside_ = beside_ || fault_ == Fault::AnyLink || (fault_ != Fault::Busy && (seed / 2) % 2 == 1);
        foreignLink_ = fault_ == Fault::AnyLink || (!beside_ && updaterBeside_ && seed % 7 % 2 == 1);
        codex_ = beside_ && !own_ && (seed / 2) % 2 == 1;
        own_ = beside_ && seed % 4620 >= 100;
        ownFile_ = own_ && seed % 2 == 0;
        // Residues kept across the attempts (4620 = 4 * 3 * 5 * 7 * 11): Claude's bundle on seeds 1 mod 3.
        bundle_ = beside_ && !own_ && !codex_ && seed % 3 == 1;
        harness_ = canCheck_ ? "claude" : "grok";
        Updater u;
        u.harness = harness_;
        u.program = "h";
        if (canCheck_) {
            u.check = {"fake-check"};
            u.install = {"{program}", "install", "{version}"};
        } else {
            u.install = {"{program}", "update"};
        }
        if (ceiling_ > 0) u.ceiling = ver(ceiling_);
        u.beside = updaterBeside_;
        u.beside_dir = codex_ ? "/h/releases/" : "/h/versions/";
        if (own_) {
            u.install.clear();   // as own_copy(): nexus's own fetch installs
            u.places = true;
        }
        table_ = {u};
        engine_ = Engine(table_);
        policy_.every_ms = fault_ == Fault::Rate ? 1 : kInterval * kTick;
        if (personPin_) policy_.pins[harness_] = ver(1);
        place(1);
        for (const std::string& a : kAIs) turns_[a] = 0;
        // The server's first step on a harness: its version read, nothing else (FirstLook).
        Ports p = ports();
        engine_.use(harness_, kProgram, linked(p), own_);
        const auto s = engine_.next(harness_, 0, policy_, true);
        if (!s || s->kind != StepKind::Look) fail("the first step of a harness is not a look");
        engine_.checked(harness_, 0, look(kProgram, p));
        record("first");
    }

    void run(std::size_t steps) {
        // Steps that change nothing are not records: walk until there are `steps` records (each try is a step).
        for (std::size_t n = 0; trace_.size() < steps && n < steps * 64; ++n) step();
    }

    bool fired() const {
        switch (fault_) {
            case Fault::None:
                return personPin_ || (updates_ > 0 && (!wantBack_ || rolledBack_) && (!wantStop_ || recovered_) &&
                                      (!wantDead_ || dead_));
            case Fault::Busy: return cut_;
            case Fault::Keep: return keptBreaker_;
            case Fault::NoPin: return onTrial_;
            case Fault::Rate: return early_;
            case Fault::NoBack: return deadKept_;
            case Fault::CrashPin: return onTrial_;
            case Fault::AnyLink: return cut_;
        }
        return false;
    }

    std::size_t records() const { return trace_.size(); }

    void write(const std::string& path, std::uint64_t seed, const std::string& flag) const {
        std::ofstream out(path);
        out << "---- MODULE VendorUpdateTraceData ----\n"
            << "\\* Written by app/drivers/tests/vendor_update_walk.cpp, seed " << seed << (flag.empty() ? "" : ", ")
            << flag << ".\n"
            << "EXTENDS Naturals, Sequences\n"
            << "TraceMaxVersion == " << kMaxVersion << "\nTraceInitial == 1\nTraceBreaks == " << setText(kBreaks)
            << "\nTraceCeiling == " << ceiling_ << "\nTraceInterval == " << kInterval << "\nTraceMaxTime == "
            << kMaxTime << "\nTraceAIs == {\"a1\", \"a2\"}\nTraceCanCheck == " << (canCheck_ ? "TRUE" : "FALSE")
            << "\nTracePersonPin == " << (personPin_ ? "TRUE" : "FALSE") << "\nTraceMaxCrashes == 1\nTraceBeside == "
            << (beside_ ? "TRUE" : "FALSE") << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    // Where version v's program file is, and the link the updater flips to it.
    std::string unitOf(int v) const {
        if (bundle_) return "/h/bundles/" + ver(v) + "/h.app/Contents/MacOS/h";
        return codex_ ? "/h/releases/" + ver(v) : "/h/versions/" + ver(v);
    }
    std::string flipped() const { return codex_ ? "/h/current" : kProgram; }
    // As the server reads it from the machine: through its updater's own directory (anylink: any link at all).
    bool linked(Ports& p) const {
        const std::vector<Link> chain = p.chain(kProgram);
        return fault_ == Fault::AnyLink ? !chain.empty() : through_own_dir(table_.front(), chain);
    }
    std::string inPlaceFile() const { return foreignLink_ ? std::string("/opt/other/h") : kProgram; }
    static std::string ownUnit(int v) { return "/h/own/h-" + ver(v) + "/h"; }
    void place(int v) {
        if (own_) {
            // Version 1, as nexus placed it: a file of its own (the program itself), or a link to its own/ file.
            if (ownFile_) files_[kProgram] = v;
            else {
                links_[kProgram] = ownUnit(v);
                files_[ownUnit(v)] = v;
            }
            return;
        }
        if (!beside_) {
            files_[inPlaceFile()] = v;   // replaced in place
            if (foreignLink_) links_[kProgram] = inPlaceFile();
            return;
        }
        if (bundle_) {
            files_[unitOf(v)] = v;
            files_["/h/bundles/" + ver(v) + "/h.app/Contents/Resources/h.dat"] = v;
            links_["/h/versions/" + ver(v)] = unitOf(v);
            links_[kProgram] = "/h/versions/" + ver(v);
            return;
        }
        if (codex_) {
            links_[kProgram] = "/h/current/bin/h";
            files_[unitOf(v) + "/bin/h"] = v;
            files_[unitOf(v) + "/lib/h.so"] = v;
        } else {
            files_[unitOf(v)] = v;
        }
        links_[flipped()] = unitOf(v);
    }
    void breakLink() {
        if (!beside_) files_.erase(inPlaceFile());
        else links_[flipped()] = codex_ ? "/h/releases/broken" : "/h/versions/broken";
    }
    std::string end(const std::string& path) const {
        std::string out;
        chainIn(links_, path, &out);
        return out;
    }
    int installed() const { return versionAt(kProgram); }
    // The server may stop here (once a walk, where this seed wants it).
    void maybeStop() {
        if (wantStop_ && !stopped_ && chance(4)) {
            stopped_ = true;
            throw Stop{};
        }
    }

    static std::string setText(const std::set<int>& s) {
        std::string out = "{";
        for (int v : s) out += (out.size() > 1 ? ", " : "") + std::to_string(v);
        return out + "}";
    }

    bool chance(int in) { return std::uniform_int_distribution<int>(0, in - 1)(rng_) == 0; }

    // The version a path runs: through its links, a program file, or a kept copy's (a pin).
    int versionAt(const std::string& path) const {
        const std::string real = end(path);
        if (const auto f = files_.find(real); f != files_.end()) return f->second;
        if (const auto k = kept_.find(real); k != kept_.end()) return k->second;
        return 0;
    }

    Ports ports() {
        Ports p;
        p.run = [this](const std::vector<std::string>& argv, int) {
            Run r;
            if (argv.size() == 2 && argv[1] == "--version") {
                const int v = versionAt(argv[0]);
                if (v == 0) r.end = Run::End::NotFound;
                else r.out = ver(v) + " (fake)\n";
                return r;
            }
            if (argv[0] == "fake-check") {
                if (checkFails_) {
                    r.code = 6;
                    r.err = "could not resolve host";
                } else {
                    r.out = ver(latest_) + "\n";
                }
                return r;
            }
            // The updater: a named version, or the newest; it may fail, or leave a link to nothing.
            if (installFails_) {
                r.code = 1;
                r.err = "download failed";
                return r;
            }
            maybeStop();   // before the updater changed anything
            if (breakNow_) {
                breakLink();
                installedNow_ = true;
                record("install");
                maybeStop();   // after it flipped the link
                return r;
            }
            const int v = argv.size() >= 3 && argv[1] == "install" ? num(argv[2]) : latest_;
            if (v > installed()) {
                const int before = installed();
                place(v);
                // An installer that keeps no version before (whether `codex update` keeps one is not established).
                if (beside_ && before > 0 && chance(3)) {
                    const std::string old = bundle_ ? "/h/bundles/" + ver(before) : unitOf(before);
                    for (auto it = files_.begin(); it != files_.end();)
                        it = it->first == old || starts(it->first, old + "/") ? files_.erase(it) : std::next(it);
                }
                installedNow_ = true;
                record("install");
                maybeStop();
            }
            return r;
        };
        p.chain = [this](const std::string& path) { return chainIn(links_, path, nullptr); };
        p.real = [this](const std::string& path) {
            const std::string e = end(path);
            return under(files_, e).empty() ? std::string() : e;
        };
        p.exists = [this](const std::string& path) {
            return !under(files_, path).empty() || !under(kept_, path).empty() || links_.count(path) != 0;
        };
        p.relink = [this](const std::string& link, const std::string& target, std::string* detail) {
            if (own_ && placing_) {
                // update()'s switch to the version its fetch placed (a program that is a file becomes a link).
                placing_ = false;
                maybeStop();   // placed, not yet switched
                const int was = installed();
                files_.erase(link);
                links_[link] = target;
                if (installed() != was) {
                    installedNow_ = true;
                    record("install");
                }
                maybeStop();   // after it switched the link
                return true;
            }
            if (links_.count(link) == 0) {
                *detail = "not a link";
                return false;
            }
            if (fault_ == Fault::NoBack && installed() == 0) return true;   // the lie: nothing was flipped back
            maybeStop();   // on the way back, before this link is flipped
            links_[link] = target;
            maybeStop();   // after it
            return true;
        };
        p.keep = [this](const std::string& what, const std::string& dir, const std::string& name, std::string* k,
                        std::string* detail) {
            const std::vector<std::string> inside = under(files_, what);
            if (inside.empty()) {
                *detail = "no such file";
                return false;
            }
            const std::string temp = dir + "/" + name + std::string(kKeepTemp);
            for (const std::string& rel : inside) kept_[temp + rel] = files_[what + rel];
            maybeStop();   // a half-written copy, under its temporary name
            *k = dir + "/" + name;
            for (const std::string& rel : inside) {
                kept_[*k + rel] = kept_[temp + rel];
                kept_.erase(temp + rel);
            }
            return true;
        };
        p.restore = [this](const std::string& k, const std::string& at, std::string* detail) {
            const std::vector<std::string> inside = under(kept_, k);
            if (inside.empty()) {
                *detail = "no kept copy";
                return false;
            }
            links_.erase(at);   // renamed over `at`: a link there is gone
            for (const std::string& rel : inside) files_[at + rel] = kept_[k + rel];   // copied: the kept copy stays
            return true;
        };
        p.fetch = [this](const std::string&, const std::string& version, std::string* placed, Note* why) {
            // nexus's own fetch (own_ only): it may fail, or place a file that answers no version.
            if (!own_) fail("a fetch for an updater that does not place");
            if (installFails_) {
                *why = Note{"fetch-archive", {{"fault", "truncated"}}};
                return false;
            }
            maybeStop();   // before anything was placed
            const int v = version.empty() ? latest_ : num(version);
            *placed = breakNow_ ? "/h/own/broken/h" : ownUnit(v);
            if (!breakNow_) files_[ownUnit(v)] = v;
            placing_ = true;
            return true;
        };
        p.prune = [this](const std::string& dir, const std::string& name) {
            for (auto it = kept_.begin(); it != kept_.end();) {
                const bool in = starts(it->first, dir + "/");
                const bool spared = starts(it->first, dir + "/" + name + "/");
                it = in && !spared ? kept_.erase(it) : std::next(it);
            }
        };
        p.entries = [this](const std::string& dir) {
            std::vector<std::string> out;
            for (const auto& [path, v] : kept_) {
                (void)v;
                if (!starts(path, dir + "/")) continue;
                const std::string rest = path.substr(dir.size() + 1);
                const std::string name = rest.substr(0, rest.find('/'));
                if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
            }
            return out;
        };
        p.canary = [this](const std::string&, std::vector<Ready>* ais, Note*) {
            maybeStop();
            // While the step runs, the AIs go on starting and ending turns.
            for (int n = std::uniform_int_distribution<int>(0, 2)(rng_); n > 0; --n) startOrEnd();
            ais->clear();
            const bool broken = kBreaks.count(installed()) != 0 && fault_ != Fault::Keep;
            for (const std::string& a : kAIs) ais->push_back(Ready{a, !broken, broken ? "its tools step failed" : ""});
            return true;
        };
        return p;
    }

    bool quiet() const {
        for (const auto& [a, v] : turns_) {
            (void)a;
            if (v != 0) return false;
        }
        return true;
    }

    // What the model's Check needs (DueTimer \/ DueOld), from the walk's own record of the book.
    bool due(const Book& b) const {
        const bool timer = !b.last_check || now_ * kTick >= *b.last_check + kInterval * kTick;
        return timer || (b.too_old && b.too_old_seen != b.installed);
    }

    void startOrEnd() {
        const std::string& a = kAIs[std::uniform_int_distribution<std::size_t>(0, kAIs.size() - 1)(rng_)];
        if (turns_[a] == 0) {
            // A start during an in-place install is held (its file is being replaced).
            const Book* held = engine_.book(harness_);
            if (!beside_ && held != nullptr && held->phase == Phase::Updating && !held->interrupted) return;
            // The start runs the program, pinned while a step runs and after a stop in the middle of one.
            const auto pin = pins_.find(kProgram);
            std::string runs = pin == pins_.end() ? kProgram : pin->second;
            if (own_ && pin != pins_.end()) {
                // A program that is its own file is switched to a link by name: the server pins to the copy kept.
                Ports q = ports();
                if (const std::string k = pin_for(*engine_.book(harness_), kKeep, q); !k.empty()) runs = k;
            }
            const int v = versionAt(runs);
            if (v == 0) return;   // a start on a program that answers nothing does not open a turn
            turns_[a] = v;
            turnFile_[a] = end(pin == pins_.end() ? kProgram : pin->second);
            const Book* b = engine_.book(harness_);
            if (b != nullptr && (b->phase == Phase::Updating || b->interrupted) && v != num(b->from)) onTrial_ = true;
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
                if (!engine_.book(harness_)->too_old) {
                    engine_.refused_start(harness_);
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
            runStep();
            return;
        }
        const Phase was = b.phase;
        const bool wasDue = due(b);
        const bool recovering = b.interrupted;
        const bool q = fault_ == Fault::Busy ? true : quiet();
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
                // One updated beside its old version may begin, or go back, while turns run (their files stay).
                if (!quiet() && !beside_) cut_ = true;
                if (s->kind == StepKind::Update) {
                    Ports q = ports();
                    engine_.begin_step(harness_, kept_paths(kProgram, b.from, kKeep, q));
                    // Its real file before the step (pin_for); none recorded: the program as it is now.
                    const std::string pin = pin_for(b, kKeep, q);
                    if (fault_ != Fault::NoPin) pins_[kProgram] = pin.empty() ? end(kProgram) : pin;
                }
                pending_ = true;
                target_ = s->target;
                record(recovering ? "resume" : "begin");
                break;
        }
    }

    void runStep() {
        pending_ = false;
        installedNow_ = false;
        Ports p = ports();
        Book& b = *engine_.book(harness_);
        if (b.interrupted) {
            const Result r = recover(kProgram, b.from, b.kept_unit, kKeep, p, b.before_chain, b.before_real, b.kept_was);
            // A stop after the install, gone back from: what a seed that wants a stop asks for (a stop before the
            // install leaves nothing to go back from, and would not try the way back at all).
            if (r.end == Result::End::RolledBack) recovered_ = recovered_ || !r.back_failed;
            engine_.updated(harness_, now_ * kTick, r);
            pins_.clear();
            record("recover");
            return;
        }
        installFails_ = chance(5);
        placing_ = false;
        breakNow_ = !installFails_ && wantDead_ && chance(3);
        Result r;
        try {
            r = update(*engine_.updater(harness_), kProgram, target_, kKeep, b.refused, p, !quiet());
        } catch (const Stop&) {
            // The server stopped here: what it reads back is the book's text as it was, the machine as it is.
            const std::string text = engine_.text();
            engine_ = Engine(table_);
            Note why;
            if (!engine_.read(text, &why)) fail("the book's own text does not read: " + why.kind);
            Ports again_ports = ports();
            engine_.use(harness_, kProgram, linked(again_ports));   // the server names its program again
            const Book& again = *engine_.book(harness_);
            if (!again.interrupted) fail("a book read back in the middle of a step is not interrupted");
            pins_.clear();
            if (fault_ != Fault::CrashPin) {
                // The copy the book names; none whole: no copy was kept, so the program was never changed.
                Ports q = ports();
                const std::string kept = pin_for(again, kKeep, q);
                pins_[kProgram] = kept.empty() ? end(kProgram) : kept;
            }
            record("crash");
            return;
        }
        if (r.end == Result::End::Kept && kBreaks.count(num(r.to)) != 0) keptBreaker_ = true;
        if (r.end == Result::End::RolledBack) rolledBack_ = true;
        if (breakNow_ && installedNow_) dead_ = !r.back_failed;
        if (breakNow_ && installedNow_ && installed() == 0) deadKept_ = true;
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
        const Book& b = *engine_.book(harness_);
        // TurnsKeepTheirFile, on the machine: each running turn's file is there, on its version. Not inside the
        // install (the step puts back what the installer removed before the canary), nor for a turn on a kept copy
        // (a start after a stop, pinned to the copy: copies are the keep directory's, not the vendor's), nor, after a
        // stop, for a turn on the version before (the way back puts it back).
        for (const auto& [a, v] : turns_) {
            if (v == 0 || op == "install" || starts(turnFile_[a], kKeep + "/")) continue;
            if (b.interrupted && v == num(b.from)) continue;
            const auto f = files_.find(turnFile_[a]);
            if (f == files_.end() || f->second != v)
                fail("a running turn's file was taken from under it: " + turnFile_[a] + " at " + op);
        }
        std::string phase(phase_name(b.phase));
        if (b.interrupted) phase = b.phase == Phase::Updating ? "recovering" : "interrupted";
        else if (b.phase == Phase::Updating) phase = installed() != num(b.from) ? "canary" : "updating";
        const bool stepping = b.phase == Phase::Updating || b.interrupted;
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", ai |-> \"" << ai << "\", now |-> " << now_ << ", latest |-> " << latest_
          << ", installed |-> " << installed() << ", known |-> " << (b.installed.empty() ? "FALSE" : "TRUE")
          << ", phase |-> \"" << phase << "\", target |-> " << num(b.target)
          << ", lastCheck |-> " << (b.last_check ? *b.last_check / kTick : 0) << ", never |-> "
          << (b.last_check ? "FALSE" : "TRUE") << ", refused |-> {";
        bool first = true;
        for (const std::string& v : b.refused) {
            r << (first ? "" : ", ") << num(v);
            first = false;
        }
        r << "}, held |-> " << num(b.held) << ", tooOld |-> " << (b.too_old ? "TRUE" : "FALSE") << ", tooOldSeen |-> "
          << num(b.too_old_seen) << ", keep |-> " << (stepping ? num(b.from) : 0) << ", outcome |-> \""
          << outcome_name(b.outcome) << "\", turns |-> [";
        first = true;
        for (const std::string& a : kAIs) {
            r << (first ? "" : ", ") << a << " |-> " << turns_.at(a);
            first = false;
        }
        r << "]]";
        trace_.push_back(r.str());
    }

    std::mt19937_64 rng_;
    Fault fault_;
    bool canCheck_ = false;
    int ceiling_ = 0;
    bool personPin_ = false;
    bool wantBack_ = false;          // this seed's walk must go back from a version once
    bool wantStop_ = false;          // ... must stop in the middle of a step and recover
    bool wantDead_ = false;          // ... must go back from an install that left no version
    bool rolledBack_ = false, recovered_ = false, dead_ = false, stopped_ = false;
    std::string harness_;
    std::vector<Updater> table_;
    Engine engine_{std::vector<Updater>{}};
    Policy policy_;
    int now_ = 0;
    int latest_ = 1;
    bool beside_ = true;             // its updater installs beside the old version, through its own directory
    bool updaterBeside_ = true;      // its updater installs beside (Updater::beside), wherever the program is
    bool foreignLink_ = false;       // in place: the program is a link of another installer's to the file replaced
    std::map<std::string, std::string> turnFile_;   // each open turn's file, as its start resolved it
    bool codex_ = false;             // the install has Codex's shape
    bool bundle_ = false;            // ... Claude's on macOS: two links, the program inside its bundle
    bool own_ = false;               // nexus's own copy: its fetch places, update() switches the link
    bool ownFile_ = false;           // ... and the program starts as a file of its own
    bool placing_ = false;           // the fetch placed a version: the next relink is update()'s switch to it
    std::map<std::string, std::string> links_;
    std::map<std::string, int> files_;
    std::map<std::string, int> kept_;
    std::map<std::string, std::string> pins_;
    std::map<std::string, int> turns_;
    bool pending_ = false;
    std::string target_;
    bool checkFails_ = false;
    bool installFails_ = false;
    bool breakNow_ = false;
    bool installedNow_ = false;
    int updates_ = 0;
    bool cut_ = false, keptBreaker_ = false, onTrial_ = false, early_ = false, deadKept_ = false;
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
        std::fprintf(stderr, "usage: app_drivers_vendor_update_walk <seed> <steps> <out.tla> [--faulty-busy | "
                             "--faulty-keep | --faulty-nopin | --faulty-rate | --faulty-noback | --faulty-crashpin | "
                             "--faulty-anylink]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does (an update, and what the seed asks of it, for the spec's walks; the planted bug's effect for a faulty
    // one). The seed's residues choose the harness (one that checks, one that cannot), the ceiling, the person's pin,
    // and whether the walk must go back from a version that stops an AI, stop in the middle of a step, or go back from
    // an install that left no version; they are kept across the attempts.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed + attempt * 4620, fault);
        walk.run(steps);
        if (walk.fired() && walk.records() >= steps) {
            walk.write(argv[3], seed, flag);
            std::printf("vendor_update_walk: seed %llu attempt %llu records %zu\n",
                        static_cast<unsigned long long>(seed), static_cast<unsigned long long>(attempt),
                        walk.records());
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 1000 attempts");
}
