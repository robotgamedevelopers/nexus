// Drives the real nexus::housekeeping::Run and Schedule (src/server/housekeeping.h) with a seeded random walk and writes
// the trace as a TLA+ module (HousekeepingTraceData.tla) for models/HousekeepingTrace.tla, under which TLC checks that
// the trace is a behaviour of models/Housekeeping.tla.
//
//   housekeeping_walk <seed> <steps> <out.tla> [--faulty-recheck | --faulty-dirty | --faulty-outside |
//                                               --faulty-unscheduled]
//
// The world is an in-memory Fs: a build tree (b), a Go cache past its size (c), nexus's temporary directory (t), a
// clone (g) and a source tree (s), all under the managed roots, and a build tree outside them (o). The walk stands in for processes starting and stopping in them, files written, a clock moving by steps drawn from the seed,
// commits nobody pushed, rebuilds of what was removed, and a disk filling; the run starts when Schedule says it is due
// (the timer, or the disk low) or when asked, dry or not. The server stops (its run cut, as Server::houseEnd cuts it)
// and starts again, at most twice, each time under a test harness (Settings::scheduled false, NEXUS_HOUSEKEEPING=off)
// or not; a new server is a new Schedule. No time, no files but the trace.
//
// Each fault is an Fs that lies to the code, as broken code would see the world; TLC must reject their traces:
//   --faulty-recheck  at a claim the Fs answers what it answered at the scan (a run that never judges again)
//   --faulty-dirty    a clone is always clean and pushed (a run that never asks git)
//   --faulty-outside  the root above o is managed too (settings that grant a directory outside the roots)
//   --faulty-unscheduled  the first server is a test harness's, and Schedule is asked as if it were not (a server that
//                     ignores NEXUS_HOUSEKEEPING=off): a timer or pressure run starts where the spec has none

#include "server/housekeeping.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::housekeeping;

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::uint64_t below(std::uint64_t n) { return next() % n; }
};

constexpr std::int64_t kQuiet = 1000;
const std::vector<std::string> kNames = {"b", "c", "t", "g", "s", "o"};
const std::map<std::string, std::string> kPaths = {{"b", "/w/b"}, {"c", "/w/c"}, {"t", "/t/nx-work-1"}, {"g", "/w/g"},
    {"s", "/w/s"}, {"o", "/out/b"}};

enum class Fault { None, Recheck, Dirty, Outside, Unscheduled };

// The world as the walk knows it: the ground truth the trace records.
struct World {
    std::set<std::string> gone, busy, dirty;
    std::map<std::string, std::int64_t> newest;
    std::int64_t now = 100000;
    bool low = false;
    bool quiet(const std::string& d) const { return now - newest.at(d) >= kQuiet; }
};

class WalkFs : public Fs {
public:
    WalkFs(World& w, Fault fault) : w_(w), fault_(fault) {}
    bool frozen = false;   // --faulty-recheck: answer the scan's facts

    std::vector<std::string> dirs(const std::string& dir) override {
        std::vector<std::string> out;
        for (const auto& d : kNames) {
            if (w_.gone.count(d)) continue;
            const std::string& p = kPaths.at(d);
            const auto slash = p.rfind('/');
            if (p.substr(0, slash) == dir) out.push_back(p.substr(slash + 1));
        }
        return out;
    }
    Facts facts(const std::string& path, bool, bool) override {
        if (frozen) {
            const auto it = seen_.find(path);
            if (it != seen_.end()) return it->second;
        }
        Facts f;
        std::string d;
        for (const auto& [name, p] : kPaths)
            if (p == path) d = name;
        if (d.empty() || w_.gone.count(d)) return f;
        f.exists = true;
        f.resolved = path;
        f.newest = w_.newest.at(d);
        f.bytes = d == "c" ? 30 * kGiB : kGiB;
        f.busy = w_.busy.count(d) != 0;
        if (d == "b" || d == "o") {
            f.cmakeCache = true;
            f.cmakeHome = "/src/" + d;
        }
        if (d == "c") f.goCache = true;
        if (d == "g") {
            f.git = true;
            f.clean = fault_ == Fault::Dirty || !w_.dirty.count(d);
            f.pushed = true;
        }
        if (!frozen) seen_[path] = f;
        return f;
    }
    bool setAside(const std::string& path, const std::string&, std::string*) override {
        for (const auto& [name, p] : kPaths)
            if (p == path) w_.gone.insert(name);
        return true;
    }
    bool erase(const std::string&, std::string*) override { return true; }

private:
    World& w_;
    Fault fault_;
    std::map<std::string, Facts> seen_;
};

std::string nameOf(const std::string& path) {
    for (const auto& [name, p] : kPaths)
        if (p == path) return name;
    return "?";
}

std::string setText(const std::set<std::string>& s) {
    std::string out = "{";
    for (const auto& d : s) out += std::string(out.size() > 1 ? ", " : "") + "\"" + d + "\"";
    return out + "}";
}

const char* whatOf(Outcome o) {
    switch (o) {
    case Outcome::Removed: return "removed";
    case Outcome::Would: return "would";
    case Outcome::Listed: return "listed";
    case Outcome::Kept: return "kept";
    case Outcome::Failed: return "failed";
    }
    return "?";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: housekeeping_walk <seed> <steps> <out.tla> [--faulty-recheck|--faulty-dirty|"
            "--faulty-outside|--faulty-unscheduled]\n");
        return 2;
    }
    char* end = nullptr;
    const auto seed = std::strtoull(argv[1], &end, 10);
    if (*end != 0) return 2;
    const auto steps = std::strtoull(argv[2], &end, 10);
    if (*end != 0 || steps == 0) return 2;
    Fault fault = Fault::None;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-recheck") == 0) fault = Fault::Recheck;
        else if (std::strcmp(argv[i], "--faulty-dirty") == 0) fault = Fault::Dirty;
        else if (std::strcmp(argv[i], "--faulty-outside") == 0) fault = Fault::Outside;
        else if (std::strcmp(argv[i], "--faulty-unscheduled") == 0) fault = Fault::Unscheduled;
        else {
            std::fprintf(stderr, "housekeeping_walk: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    Rng rng{seed};
    World w;
    for (const auto& d : kNames) w.newest[d] = w.now;
    WalkFs fs(w, fault);
    Settings settings;
    settings.home = "/h";
    settings.roots = {"/w"};
    settings.hostRoots = {"/w"};   // the walk's clone g is the host's: its clean and pushed come from git
    if (fault == Fault::Outside) settings.roots.push_back("/out");
    settings.temps = {"/t"};
    settings.quietSeconds = settings.cloneQuietSeconds = kQuiet;
    settings.clones = true;
    settings.everySeconds = 5000;
    settings.firstSeconds = 2000;
    settings.pressureRepeatSeconds = 500;
    // The server: running, scheduled (no harness) unless the fault says otherwise, and how often it stopped.
    bool up = true;
    settings.scheduled = fault != Fault::Unscheduled;
    int stops = 0;
    constexpr int kStopsBound = 2;   // Housekeeping.tla StopsBound
    Schedule schedule(w.now);
    std::unique_ptr<Run> run;
    std::string ld = "none", lw = "none";
    // The model's dry: the last run's, kept after it ends (Finish leaves it).
    bool curDry = false;

    std::vector<std::string> records;
    auto record = [&](const std::string& op, const std::string& d, const std::string& r, bool b,
                      const std::set<std::string>& q) {
        std::set<std::string> quiet, pending;
        for (const auto& n : kNames)
            if (w.quiet(n)) quiet.insert(n);
        if (run)
            for (const auto& p : run->pending()) pending.insert(nameOf(p));
        const char* phase = !run ? "idle" : run->phase() == Run::Phase::Scan ? "scan" : "claim";
        records.push_back("[op |-> \"" + op + "\", d |-> \"" + d + "\", r |-> \"" + r + "\", b |-> " +
            (b ? "TRUE" : "FALSE") + ", q |-> " + setText(q) + ", gone |-> " + setText(w.gone) + ", busy |-> " +
            setText(w.busy) + ", quiet |-> " + setText(quiet) + ", dirty |-> " + setText(w.dirty) + ", phase |-> \"" +
            phase + "\", pending |-> " + setText(pending) + ", dry |-> " + (curDry ? "TRUE" : "FALSE") +
            ", low |-> " + (w.low ? "TRUE" : "FALSE") + ", ld |-> \"" + ld + "\", lw |-> \"" + lw + "\", up |-> " +
            (up ? "TRUE" : "FALSE") + ", sc |-> " + (settings.scheduled ? "TRUE" : "FALSE") + "]");
    };
    record("init", "none", "none", false, {});
    std::size_t removed = 0, would = 0, keptAgain = 0, pressure = 0, ran = 0;
    auto pick = [&](auto pred) -> std::string {
        std::vector<std::string> ok;
        for (const auto& d : kNames)
            if (pred(d)) ok.push_back(d);
        return ok.empty() ? std::string() : ok[rng.below(ok.size())];
    };
    while (records.size() <= steps) {
        if (run && rng.below(2) == 0) {
            run->setNow(w.now);
            const auto before = run->phase();
            fs.frozen = fault == Fault::Recheck && before == Run::Phase::Claim;
            const bool stepped = run->step();
            fs.frozen = false;
            if (before == Run::Phase::Scan) {
                ld = lw = "none";
                record("scan", "none", "none", false, {});
            } else if (stepped) {
                const Line l = *run->last();
                ld = nameOf(l.path);
                lw = whatOf(l.outcome);
                removed += l.outcome == Outcome::Removed;
                would += l.outcome == Outcome::Would;
                keptAgain += l.outcome == Outcome::Kept;
                record("claim", ld, "none", false, {});
            } else {
                run.reset();
                schedule.ended();
                w.low = false;
                ld = lw = "none";
                record("finish", "none", "none", false, {});
                ++ran;
            }
            continue;
        }
        if (!up) {
            if (rng.below(3) != 0) continue;
            // A server starts again: a new Schedule, under a test harness one time in three.
            up = true;
            settings.scheduled = rng.below(3) != 0;
            schedule = Schedule(w.now);
            ld = lw = "none";
            record("up", "none", "none", false, {});
            continue;
        }
        if (stops < kStopsBound && rng.below(300) == 0) {
            // The server stops: the run going is cut with it (Server::houseEnd), the disk as it is.
            run.reset();
            up = false;
            ++stops;
            ld = lw = "none";
            record("stop", "none", "none", false, {});
            continue;
        }
        if (!run && rng.below(5) == 0) {
            const Space space{"/w", w.low ? kGiB : 900 * kGiB, 1000 * kGiB};
            Settings asked = settings;
            if (fault == Fault::Unscheduled) asked.scheduled = true;
            const auto due = schedule.due(w.now, {space}, asked);
            std::string reason;
            bool dry = false;
            if (due) {
                reason = due->rfind("pressure", 0) == 0 ? "pressure" : "timer";
            } else if (rng.below(2) == 0) {
                reason = "asked";
                dry = rng.below(2) == 0;
            }
            if (!reason.empty()) {
                schedule.started(w.now, reason == "pressure");
                pressure += reason == "pressure";
                run = std::make_unique<Run>(fs, settings, w.now, dry, due ? *due : reason);
                curDry = dry;
                ld = "none";
                lw = "start";
                record("start", "none", reason, dry, {});
                continue;
            }
        }
        // The world.
        switch (rng.below(9)) {
        case 0: {
            const auto d = pick([&](const std::string& n) { return !w.gone.count(n) && !w.busy.count(n); });
            if (d.empty()) break;
            w.busy.insert(d);
            record("use", d, "none", false, {});
            continue;
        }
        case 1: {
            const auto d = pick([&](const std::string& n) { return w.busy.count(n) != 0; });
            if (d.empty()) break;
            w.busy.erase(d);
            record("leave", d, "none", false, {});
            continue;
        }
        case 2: {
            const auto d = pick([&](const std::string& n) { return !w.gone.count(n); });
            if (d.empty()) break;
            w.newest[d] = w.now;
            record("touch", d, "none", false, {});
            continue;
        }
        case 3:
        case 4: {
            std::set<std::string> before;
            for (const auto& n : kNames)
                if (w.quiet(n)) before.insert(n);
            w.now += static_cast<std::int64_t>(rng.below(1200));
            std::set<std::string> after;
            for (const auto& n : kNames)
                if (w.quiet(n)) after.insert(n);
            if (after == before) record("tick", "none", "none", false, {});
            else record("age", "none", "none", false, after);
            continue;
        }
        case 5:
            if (!w.gone.count("g") && !w.dirty.count("g")) {
                w.dirty.insert("g");
                record("dirty", "g", "none", false, {});
                continue;
            }
            if (w.dirty.count("g")) {
                w.dirty.erase("g");
                record("clean", "g", "none", false, {});
                continue;
            }
            break;
        case 6: {
            const auto d = pick([&](const std::string& n) { return w.gone.count(n) != 0; });
            if (d.empty()) break;
            w.gone.erase(d);
            w.newest[d] = w.now;
            record("remake", d, "none", false, {});
            continue;
        }
        case 7:
            if (!w.low) {
                w.low = true;
                record("fill", "none", "none", false, {});
                continue;
            }
            break;
        default:
            break;
        }
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE HousekeepingTraceData ----\nEXTENDS Sequences\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << "    " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) {
        std::fprintf(stderr, "housekeeping_walk: writing %s failed\n", argv[3]);
        return 1;
    }
    // A walk that never removed, never said a dry run's, never kept one judged again, never ran for a low disk, checks
    // too little.
    if (fault == Fault::None && (removed == 0 || would == 0 || keptAgain == 0 || pressure == 0 || stops == 0)) {
        std::fprintf(stderr, "housekeeping_walk: seed %llu reached too little (removed %zu, would %zu, kept again %zu, "
            "pressure %zu, stops %d): use more steps\n", static_cast<unsigned long long>(seed), removed, would,
            keptAgain, pressure, stops);
        return 1;
    }
    std::printf("housekeeping_walk: %zu steps, %zu runs; removed %zu, would %zu, kept again %zu, pressure %zu, "
        "stops %d\n", records.size() - 1, ran, removed, would, keptAgain, pressure, stops);
    return 0;
}
