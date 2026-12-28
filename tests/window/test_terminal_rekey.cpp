// Unit test of undo close's rekey on the real desktop terminals (src/terminals.h PraxTerminals::rekey): every map keyed
// by the tab's id moves to the new id, the frame thread's (pids_ and the rest) and the start thread's (shells_, the
// shells whose foreground it polls, and watch_, what it last saw), so the reopened tab's label and foreground follow its
// shell. No shell is started: a probe (a friend of the class) puts entries in the maps for a terminal that is not
// there (a null PrTerminal, which only rekey and the probe read) and takes them out before the terminals end. No
// clock, no socket, no process but the class's own start thread, which waits.

#include <cstdio>

#include "terminals.h"

namespace nexus {

struct PraxTerminalsProbe {
    // A shell's process id no system gives (above every pid_max), so the start thread's poll finds no such process.
    static constexpr int kPid = 0x7ffffff0;

    static void fill(PraxTerminals& t, std::size_t id) {
        t.terminals_[id] = nullptr;
        t.labels_[id] = TabLabel();
        t.pids_[id] = kPid;
        t.seen_[id] = ForegroundSeen{7, 42, "far"};
        t.titles_[id].taken = "vim";
        t.titles_[id].waiting = "nova@remote: ~";
        t.titles_[id].round = 3;
        t.dirs_[id] = "/tmp";
        t.scales_[id] = 1.5f;
        t.held_[id].push_back(PraxTerminals::Held{PrAppEvent{}, "ls"});
        std::lock_guard<std::mutex> lock(t.mutex_);
        t.shells_[id] = kPid;
        t.watch_[id] = ForegroundSeen{9, 43, "near"};
    }

    // Whether `id` is in every map rekey moves (`in`), or in none (`!in`).
    static bool everywhere(PraxTerminals& t, std::size_t id, bool in) {
        const bool frame = t.terminals_.count(id) == in && t.labels_.count(id) == in && t.pids_.count(id) == in &&
            t.seen_.count(id) == in && t.titles_.count(id) == in && t.dirs_.count(id) == in &&
            t.scales_.count(id) == in && t.held_.count(id) == in;
        std::lock_guard<std::mutex> lock(t.mutex_);
        return frame && t.shells_.count(id) == in && t.watch_.count(id) == in;
    }

    static bool movedWhole(PraxTerminals& t, std::size_t id) {
        const bool frame = t.pids_.at(id) == kPid && t.seen_.at(id).seq == 7 && t.seen_.at(id).remote == "far" &&
            t.titles_.at(id).taken == "vim" && t.dirs_.at(id) == "/tmp" && t.scales_.at(id) == 1.5f &&
            t.held_.at(id).size() == 1 && t.held_.at(id)[0].text == "ls";
        std::lock_guard<std::mutex> lock(t.mutex_);
        return frame && t.shells_.at(id) == kPid && t.watch_.at(id).group == 43 && t.watch_.at(id).remote == "near";
    }

    static const TitleWait& title(PraxTerminals& t, std::size_t id) { return t.titles_.at(id); }

    // Takes every entry out, so that ending the terminals ends no terminal that is not there.
    static void clear(PraxTerminals& t) {
        t.terminals_.clear();
        t.labels_.clear();
        t.pids_.clear();
        t.seen_.clear();
        t.titles_.clear();
        t.dirs_.clear();
        t.scales_.clear();
        t.held_.clear();
        std::lock_guard<std::mutex> lock(t.mutex_);
        t.shells_.clear();
        t.watch_.clear();
    }
};

} // namespace nexus

namespace {

using namespace nexus;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

// The terminal of tab 2 becomes tab 5's: every map moves whole, 2 names nothing after, and the title reads through 5.
void rekeyMovesEveryMap() {
    PraxTerminals t(nullptr, nullptr, nullptr, nullptr);
    PraxTerminalsProbe::fill(t, 2);
    CHECK(t.rekey(2, 5));
    CHECK(PraxTerminalsProbe::everywhere(t, 2, false));
    CHECK(PraxTerminalsProbe::everywhere(t, 5, true));
    CHECK(PraxTerminalsProbe::movedWhole(t, 5));
    CHECK(t.held(5) == 1 && t.held(2) == 0);
    PraxTerminalsProbe::clear(t);
}

// A title waiting for a poll round under `from` waits again under `to`: a round in flight skips the moved shell yet
// finishes its asks, and would hand the title the foreground from before it (the TabLabel race,
// models/TabLabelForeground.tla). The title taken moves whole.
void rekeyAsksAgainForAWaitingTitle() {
    PraxTerminals t(nullptr, nullptr, nullptr, nullptr);
    PraxTerminalsProbe::fill(t, 2);
    CHECK(t.rekey(2, 5));
    const TitleWait& w = PraxTerminalsProbe::title(t, 5);
    CHECK(w.round == 0 && w.waiting.empty() && w.taken == "vim");
    PraxTerminalsProbe::clear(t);
}

// No change when `from` names no terminal, when `to` already names one, or when they are the same.
void rekeyRefusesWhatItCannotMove() {
    PraxTerminals t(nullptr, nullptr, nullptr, nullptr);
    CHECK(!t.rekey(2, 5));
    PraxTerminalsProbe::fill(t, 2);
    PraxTerminalsProbe::fill(t, 5);
    CHECK(!t.rekey(2, 5));
    CHECK(!t.rekey(2, 2));
    CHECK(PraxTerminalsProbe::everywhere(t, 2, true) && PraxTerminalsProbe::everywhere(t, 5, true));
    PraxTerminalsProbe::clear(t);
}

} // namespace

int main() {
    rekeyMovesEveryMap();
    rekeyRefusesWhatItCannotMove();
    rekeyAsksAgainForAWaitingTitle();
    if (failures != 0) {
        std::fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    std::printf("terminal_rekey: all passed\n");
    return 0;
}
