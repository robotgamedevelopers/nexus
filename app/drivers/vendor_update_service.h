// The server's half of keeping each vendor CLI up to date (vendor_update.h is the book and the steps): which harness
// takes a step and when, the start of a driver held to the version before while one runs, the book kept, and each
// step run as a job off the engine's loop. v1.0.80: src/server/server.cpp Server::updateHarnesses (2540-2620),
// loadUpdates/saveUpdates (2448-2475), Drivers::pinPrograms.
//
// Everything here runs on the engine's loop and returns at once: nothing runs a program, touches a file or waits.
// What does is a job's work (Hooks::submit runs it on a worker of the async job coordinator) and the Ports it gets
// (Hooks::ports: the walled runner and the file ports). The loop's part of a step is one tick: the safe moment checked
// (next()), the start pin set, the book saved as in the step, and only then the job submitted; its end comes back to
// the loop (done), which hands it to the book, saves it and lifts the pin.
//
// Starts during a step (TurnsOnGood): one updated beside its old version runs the file the program resolved to before
// the step (its real file, which the install never writes); one updated in place (Antigravity, whose updater replaces
// the file) is held until the step ends; after a stop in the middle of a step, until it has gone back, a start runs
// the copy the book names, or is held when it names none.
//
// A book that is there but does not read is never replaced by a new one (v1.0.80 started afresh, losing its refused
// versions): no step is taken for any harness until it reads, and that is said once, loudly.

#pragma once

#include "vendor_update.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace nexus::app::drivers::vendor_update {

// One harness some AI's sessions use now: the program they run, the AIs on it (sorted), and whether it is quiet (no
// turn open and no background work on any of them).
struct InUse {
    std::string harness;
    std::string program;
    std::vector<std::string> ais;
    bool quiet = false;
};

// What a probe of a program found (off the loop): its version, the file it resolves to, whether it resolves through
// its updater's own directory or any link, and where a step from this version would keep its copy.
struct Probe {
    std::string program;
    std::string version;
    std::string real;
    bool linked = false;       // through its updater's own directory (through_own_dir())
    bool behind_link = false;  // through any link
    Kept kept;
    // Read back in the middle of a step: the copy a start runs until it has gone back (pin_for); "" for none.
    std::string pin;
};

// What a start of a driver on `harness` running `binary` runs: `program`, or nothing while `held` says why.
struct StartGate {
    std::string program;
    Note held;
};

class Service {
public:
    struct Hooks {
        // Runs `work` off the loop as a job of the async job coordinator, and `done` on the loop when it ends (also
        // when it was cancelled or failed: done runs with the work's result left as it was, ok false). False with why
        // when the job could not be submitted; then neither runs.
        std::function<bool(const std::string& harness, std::function<void()> work, std::function<void()> done,
                           Note* why)> submit;
        // The ports a step on `harness` gets, for `program` and the AIs on it: run (the walled runner), the file
        // ports and the canary. Called off the loop, inside a job. The service narrows run itself (allowed()).
        std::function<Ports(const std::string& harness, const std::string& program,
                            const std::vector<std::string>& ais)> ports;
        // The book's text as last saved; present false when there is none yet. False with why when it cannot be read.
        std::function<bool(std::string* text, bool* present, Note* why)> load;
        // Saves the book's text. False with why when it cannot be saved.
        std::function<bool(const std::string& text, Note* why)> save;
        // A line for the server's log (scripts/policy/vendor_updates.star words it).
        std::function<void(const std::string& harness, const Note& line)> log;
    };

    // `keep_dir`: where copies are kept (each harness under keep_dir/<harness>, as v1's harness-keep). `server_dir`:
    // where nexus places its own copies (harness_binaries()); a program there is updated as nexus placed it
    // (own_copy()); empty: none is.
    Service(Hooks hooks, std::string keep_dir, std::string server_dir = {}, Engine engine = Engine());

    // Reads the book (on the loop, once, before any tick). False with why when it is there and does not read: the
    // service then takes no step until a later open() reads it.
    bool open(Note* why);
    bool broken() const { return broken_; }

    // One look of the loop at `now`: for each harness in use, its step if one is due. At most one step runs at a time
    // over every harness (as v1.0.80). `requested`: harnesses the person asked to check now.
    void tick(std::uint64_t now, const std::vector<InUse>& in_use, const Policy& policy,
              const std::set<std::string>& requested = {});

    // What a start of `harness` running `binary` runs now.
    StartGate start(const std::string& harness, const std::string& binary) const;

    // An AI on `harness` was refused a start for a version too old.
    void refused_start(const std::string& harness) { engine_.refused_start(harness); }

    const Engine& engine() const { return engine_; }
    bool running() const { return running_; }
    // The harnesses a check or a look of which ended well since this was last asked.
    std::set<std::string> take_checked() { return std::exchange(checked_, {}); }

    // The run port as a step gets it: `/usr/bin/curl` (a check, a fetch) and the book's program (its version, its
    // updater) only; anything else is not started. A call on the loop is refused (the steps block).
    static Ports narrowed(Ports p, const std::string& program, std::thread::id loop);

private:
    struct Job;
    void submit_probe(const InUse& u);
    void submit_step(const InUse& u, const Step& s, std::uint64_t now);
    void say(const std::string& harness, const Note& n) const;
    bool save_book(const std::string& harness);
    // A step that may have changed the machine and did not end: its book as after a stop in the middle of it.
    void go_back_later(const std::string& harness, const Note& why);

    Updater updater_for(const std::string& harness, const Probe& p) const;
    Hooks hooks_;
    std::string keep_dir_;
    std::string server_dir_;
    Engine engine_;
    std::thread::id loop_;
    bool opened_ = false;
    bool broken_ = false;
    bool said_broken_ = false;
    bool running_ = false;                       // a probe or a step is out (one at a time)
    std::map<std::string, Probe> probes_;        // harness: the last probe of its program
    std::map<std::string, std::string> pinned_;  // harness: the file its starts run while a step runs
    std::set<std::string> checked_;              // take_checked()
    std::set<std::string> held_;                 // harnesses whose starts are held while a step runs
};

} // namespace nexus::app::drivers::vendor_update
