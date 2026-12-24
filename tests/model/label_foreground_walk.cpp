// Drives the title wait of src/terminal_watch.h (waitTitle, titleRoundDone), commitPollForeground and nexus::TabLabel
// (src/remote.h) as PraxTerminals does (src/terminals.cpp observe and run), with a seeded random walk standing in for
// the terminal, the poll thread and the frames, and writes the trace as a TLA+ module (TabLabelForegroundTraceData.tla)
// for models/TabLabelForegroundTrace.tla, under which TLC checks that the trace is a behaviour of
// models/TabLabelForeground.tla.
//
//   label_foreground_walk <seed> <steps> <out.tla> [--faulty-ungated]
//
// The walk is a pure function of its arguments: its random numbers come from the seed (splitmix64) and its clock is
// made up, never the system's. Each step is one of the model's: ssh starts or ends, a title is set (the shell's while
// the shell is in the foreground, the remote side's while ssh is), a poll round begins, reads the foreground or commits,
// or a frame comes. The walk keeps the model's assumptions about time: a session that set a title ends only once the
// tab names its remote, and the next starts once the tab saw it end; and the clock does not move while a title the
// remote side set is owed to the label (so it reaches the label within the session's tail).
//
// What it binds: the walk calls the real helpers (waitTitle, titleRoundDone, commitPollForeground,
// takeForegroundWatch, pollNeedsArguments and TabLabel), but the glue around them, terminals.cpp's observe, take and
// run (which locks, which counters are handed over, when a round begins), is re-implemented here, not run. A fault in
// that glue is outside this check (the rekey hole of #1990's review was one); window_terminal runs the glue itself.
//
// --faulty-ungated has each frame take the program's title at once, as terminals.cpp did before waitTitle: TLC must
// reject its traces (TraceMatches), the negative check that shows the binding can fail.

#include "remote.h"
#include "terminal_watch.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus;

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::size_t below(std::size_t n) { return std::size_t(next() % n); }
};

std::string str(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\')
            out += '\\';
        out += c;
    }
    return out + "\"";
}

const char* boolean(bool b) { return b ? "TRUE" : "FALSE"; }

const std::vector<std::string> kLocalTitles = {"", "sh", "make"};
const std::vector<std::string> kRemoteTitles = {"nova@space: ~", "vim notes.txt", "nova@remote: left behind"};
const std::vector<std::string> kRemotes = {"space", "hetzner2"};
constexpr int kShell = 100;

bool isRemoteTitle(const std::string& t) {
    for (const std::string& r : kRemoteTitles)
        if (r == t)
            return true;
    return false;
}

struct Walk {
    bool faulty = false;
    // The terminal.
    int group = kShell;
    int nextGroup = 200;
    std::string fg;             // the remote label of the foreground's arguments
    std::string prog;
    bool titled = false;
    bool owedTitle = false;     // the model's history variable `owed`: prog is the remote side's, not yet waited
    // The poll thread's, under the lock (terminals.cpp watch_, watchAsked_, watchDone_), and its round in flight.
    ForegroundSeen shared;
    std::uint64_t watchAsked = 0, watchDone = 0;
    enum class Phase { Idle, Begun, Read } phase = Phase::Idle;
    ForegroundSeen snap;
    std::uint64_t covers = 0;
    int polledGroup = -1;
    std::string polled;
    // The frame thread's.
    ForegroundSeen seen;
    TitleWait wait;
    std::uint64_t asked = 0;
    TabLabel label;
    long ms = 0;
    double ended = -1;          // when the label last saw a session end

    double time() const { return 1000.0 + double(ms) / 1000.0; }
    bool owed() const { return owedTitle || (wait.round != 0 && isRemoteTitle(wait.waiting)); }
    void begin() {
        snap = shared;
        covers = watchAsked;
        phase = Phase::Begun;
    }
    void read() {
        polledGroup = group;
        polled = pollNeedsArguments(snap, group, kShell) ? fg : snap.remote;
        phase = Phase::Read;
    }
    void commit() {
        const PollCommit c = commitPollForeground(shared, snap, polledGroup, polled);
        titleRoundDone(watchDone, covers, c.recheck);
        phase = Phase::Idle;
        polled.clear();
    }
    // Returns `late` as the record gives it.
    bool frame(long stepMs) {
        if (!owed())
            ms += stepMs;
        takeForegroundWatch(shared, seen);
        const std::uint64_t done = watchDone;
        if (faulty) {
            wait = TitleWait{prog, {}, 0};
        } else if (waitTitle(wait, prog, done, asked)) {
            watchAsked = asked;
            owedTitle = false;          // it waits
        }
        const bool late = ended >= 0 && !(time() < ended + kSessionTailSeconds);
        const bool named = !label.remote().empty();
        label.observe(seen.remote, wait.taken, time());
        if (named && label.remote().empty())
            ended = time();
        return late;
    }

    std::string state() const {
        const bool inFlight = phase != Phase::Idle;
        const bool roundDone = wait.round != 0 && watchDone >= wait.round;
        const bool covering = inFlight && wait.round != 0 && covers >= wait.round && !roundDone;
        std::ostringstream o;
        o << "[remote |-> " << str(label.remote()) << ", before |-> " << str(label.before()) << ", after |-> "
          << str(label.after()) << ", masking |-> " << boolean(label.masking()) << ", tail |-> "
          << boolean(label.tail()) << ", fg |-> " << str(fg) << ", prog |-> " << str(prog) << ", titled |-> "
          << boolean(titled) << ", owed |-> " << boolean(owedTitle) << ", shared |-> " << str(shared.remote)
          << ", phase |-> "
          << (phase == Phase::Idle ? "\"idle\"" : phase == Phase::Begun ? "\"begun\"" : "\"read\"")
          << ", covers |-> " << boolean(covering) << ", polled |-> " << str(phase == Phase::Read ? polled : "")
          << ", done |-> " << boolean(roundDone) << ", seen |-> " << str(seen.remote) << ", taken |-> "
          << str(wait.taken) << ", waiting |-> " << str(wait.waiting) << ", pending |-> " << boolean(wait.round != 0)
          << "]";
        return o.str();
    }
};

std::string record(const Walk& w, const char* op, const std::string& arg, bool late) {
    return std::string("[op |-> \"") + op + "\", arg |-> " + str(arg) + ", late |-> " + boolean(late) +
        ", state |-> " + w.state() + "]";
}

void set(std::ostream& out, const char* name, const std::vector<std::string>& values) {
    out << name << " == {";
    for (std::size_t i = 0; i < values.size(); ++i)
        out << (i ? ", " : "") << str(values[i]);
    out << "}\n";
}

} // namespace

int main(int argc, char** argv) {
    bool faulty = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-ungated") == 0)
            faulty = true;
        else
            args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: label_foreground_walk <seed> <steps> <out.tla> [--faulty-ungated]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "label_foreground_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    Walk w;
    w.faulty = faulty;
    std::vector<std::string> trace{record(w, "init", "", false)};
    const long kStepMs[] = {17, 17, 17, 100, 600};
    int sessions = 0, waits = 0, remoteTaken = 0;
    for (long k = 0; k < steps; ++k) {
        const std::size_t roll = rng.below(20);
        if (roll < 2 && w.fg.empty() && (!w.titled || w.label.remote().empty())) {
            w.group = w.nextGroup++;
            w.fg = kRemotes[rng.below(kRemotes.size())];
            w.titled = false;
            trace.push_back(record(w, "start", w.fg, false));
        } else if (roll < 4 && !w.fg.empty() && (!w.titled || w.label.remote() == w.fg)) {
            w.group = kShell;
            w.fg.clear();
            ++sessions;
            trace.push_back(record(w, "end", "", false));
        } else if (roll < 7) {
            const std::vector<std::string>& titles = w.fg.empty() ? kLocalTitles : kRemoteTitles;
            const std::string t = titles[rng.below(titles.size())];
            if (t == w.prog)
                continue;
            w.prog = t;
            w.titled = w.titled || !w.fg.empty();
            w.owedTitle = isRemoteTitle(t);
            trace.push_back(record(w, "title", t, false));
        } else if (roll < 13) {
            if (w.phase == Walk::Phase::Idle) {
                w.begin();
                trace.push_back(record(w, "begin", "", false));
            } else if (w.phase == Walk::Phase::Begun) {
                w.read();
                trace.push_back(record(w, "read", "", false));
            } else {
                w.commit();
                trace.push_back(record(w, "commit", "", false));
            }
        } else {
            const std::string before = w.wait.taken;
            const bool late = w.frame(kStepMs[rng.below(5)]);
            if (w.wait.round != 0)
                ++waits;
            if (w.wait.taken != before && isRemoteTitle(w.wait.taken))
                ++remoteTaken;
            trace.push_back(record(w, "frame", "", late));
        }
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "label_foreground_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE TabLabelForegroundTraceData ----\n";
    out << "\\* Written by tests/model/label_foreground_walk: seed " << seed << ", " << steps << " steps"
        << (faulty ? ", faulty-ungated" : "") << ".\n";
    out << "EXTENDS TLC\n";
    std::vector<std::string> titles = kLocalTitles;
    titles.insert(titles.end(), kRemoteTitles.begin(), kRemoteTitles.end());
    set(out, "TraceTitles", titles);
    set(out, "TraceRemoteTitles", kRemoteTitles);
    set(out, "TraceRemotes", kRemotes);
    out << "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i)
        out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("label_foreground_walk: %zu records, %d sessions ended, %d frames with a title waiting, %d remote titles "
                "taken\n", trace.size(), sessions, waits, remoteTaken);
    return 0;
}
