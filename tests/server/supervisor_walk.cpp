// Trace walk: drives the real driver supervisor (src/server/supervisor.h) with a seeded random walk and writes the
// trace as SupervisorTraceData.tla, for TLC to check against models/Supervisor.tla (models/SupervisorTrace.tla). No
// processes, no clock: the walk plays the driver and the person, keeps the time itself, and commits each step's
// durable state as the server's store does, so that a restart starts from exactly what was committed.
//
//   supervisor_walk <seed> <steps> [--ais-churn] [--reports] [--swaps] [--compactions] [--restarts] [--faulty-turn | --faulty-resume | --faulty-queue |
//                                   --faulty-setting | --faulty-account | --faulty-activity | --faulty-dir |
//                                   --faulty-limit | --faulty-interrupt | --faulty-recover | --faulty-remove |
//                                   --faulty-unknown | --faulty-continue | --faulty-switch] <out.tla>
//
// The steps it records, each with the supervisor's whole state after it, the sends it wrote so far, and the entries
// the step appended to the tab:
//   prompt    the person sends the next prompt ("p1", "p2", ...)
//   queue     the person queues the next prompt for later (no limit holds the queue, nor what waits: TraceMaxWaiting
//             is the walk's whole number of prompts, so the model's instance bound never stops a step of the code)
//   stop      the person stops the AI's work
//   message   the driver writes a message: mostly what the protocol allows where it is (hello, a turn's text, tools
//             and done, a session id, the credential, an error), and at times what it does not (a message before
//             hello, a wrong protocol, a message for a turn other than the open one, an API key's credential)
//             with --reports, also the driver's reports: child agents running (ChildAgents, 0 to 2), the
//             harness's own work (Busy), and a usage or model limit (an error of code usage-limit or model-limit) for
//             the open turn, for none, or for another; a limit that hands the work on makes the prompt the session's
//             continuation, written again by the next driver with the continuation's prefix
//             with --compactions, also its harness's compactions: a start, or an end, ok or failed, in a turn or between
//             turns (an ok end appends the one compaction entry, "C"; models/Compaction.tla has their own rules)
//   broken    a line the server refuses, or the driver's output closing
//   exit      the driver exits
//   timeout   the clock reaches the supervisor's deadline (hello, a stop's done, a grace period); before each, the
//             walk ticks one millisecond early and requires that nothing happens
//   recover   the clock reaches a recovery owed (a broken session, Config::maxRecoveries 2, backoff 10, 20, 40 ms)
//   later     the clock reaches the end of the window of the recoveries run (1000 ms), the AI well
//   shutdown  the server stops
//   restart   the server starts again from the durable state committed last, the driver of the old one gone
//   setting, account, place, configure, limit
//             the person changes the model and effort, or the account; an edit moves the session's instance
//             (/work, the model's "", or /work/d, its "d"; on this machine or another); the drivers file loses the
//             AI's driver, or gives it back; the session's limit is tightened or loosened ("on", "off")
//   remove, back
//             with --ais-churn only: the AI is taken out of ais.json, and put back (a reload,
//             Supervisor::setPresent); while it is out the person sends nothing (the server refuses a send first)
//   adopt     with --swaps only: a swap to a newer build adopts the driver alive (Supervisor::snapshot, adopt,
//             adoptedFromSwap: the supervisor built again from its snapshot, as the image swapped to builds it),
//             its harness drawn as one that reports all its live work or not ("reports", kept while the driver
//             stays stale, as the harness is the same) and its AI held or not ("hold")
//   hold      with --swaps only: the AI's retire_at_idle is flipped in ais.json while its driver is stale
//             (Supervisor::setRetireAtIdle, as Drivers::retireStale reads it)
//   retire-stale
//             with --swaps only: the driver adopted from the build before, at an idle point, is retired
//             (Supervisor::retireStale, as Drivers takes it)
//   restart-ai
//             with --restarts only: the person restarts the AI's driver (/restart, `nexus-server restart-ai`;
//             Supervisor::restart), in whatever state the walk is in: a turn open or stopping (stopped, the driver
//             ended at its end), a driver starting, idle or ending, none, held back or down; where no driver can
//             start (no driver configured, the place elsewhere, the AI out, the server stopping), only what runs ends
//   restart-unknown, learn
//             with --ais-churn only: a restart whose committed AIs list does not read, so the server holds
//             none and the AI reads out (Drivers::listed); then the first list applied, with the AI in it
//             ("in") or not ("out")
//
// The faults, for the tests that show the check can fail:
//   --faulty-turn    a restart finds the next turn number as 1, as if the store had not kept it
//   --faulty-resume  a restart finds no session id, as if the store had not kept it
//   --faulty-queue   a restart finds the queue empty, as if the store had not kept it
//   --faulty-setting a restart finds the model and effort empty, as if the store had not kept them
//   --faulty-account a restart finds the account empty, as if the store had not kept it
//   --faulty-activity the activity it records reads a crashed driver as idle, as a cursor that forgot the crash would
//   --faulty-dir     a restart finds no directory for the harness session, as if the store had not kept it
//   --faulty-limit   a restart starts the session unlimited, as if the limit were not decided at the start
//   --faulty-interrupt a restart finds no working mark, as if the store had not kept it: an AI the server stopped
//                    while it worked is not told to go on
//   --faulty-recover the supervisor runs no recovery (maxRecoveries 0): a broken session stays broken, red at once
//   --faulty-remove  (with --ais-churn) the supervisor is never told the AI was taken out, so a turn open
//                    runs on, as a server that only moved the session to no account would leave it
//   --faulty-unknown (with --ais-churn) a restart holding no list starts the supervisor with its AI in it, as
//                    Drivers::listed did when it read no registry as every AI listed
//   --faulty-continue (with --reports) a restart finds no continuation, as if the store had not kept it: the work a
//                    limit handed on is lost
//   --faulty-switch  the person's switch of account tells the AI nothing (accountSwitched never called), as the code
//                    before 2026-12-04
//
// The walk plays one step of the server's own beside the supervisor: a restart while the AI has no driver configured
// drops the prompts that waited, with a notice, as Drivers::start does before the supervisor starts (Supervisor.tla
// Unresolved).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "driver/protocol.h"
#include "fake_mosh.h"
#include "server/supervisor.h"

namespace {

using namespace nexus;
using namespace nexus::server;
using test::Rng;

constexpr std::size_t kPrompts = 100;
constexpr int kMaxFailed = 2;
constexpr std::size_t kMaxRestarts = 3;
constexpr std::size_t kMaxSwitches = 12;
constexpr std::size_t kMaxRemovals = 12;
constexpr std::size_t kMaxHolds = 4;     // retire_at_idle flips in a walk
constexpr std::size_t kMaxAdopts = 6;    // swaps in a walk (the model's MaxAdopts is the walk's count)
constexpr int kMaxRecoveries = 2;   // the walk's recoveries in a window (Config::maxRecoveries; the model's MaxRecoveries)

enum class Fault { None, Turn, Resume, Queue, Setting, Account, Activity, Dir, Limit, Remove, Unknown, Interrupt,
                   Recover, Continue, Switch };

// The prefix a continuation's send carries before its prompt (Supervisor::sendWaiting), after its context: the
// walk's continuationContext is the summary, as Drivers::config gives the conversation so far.
const char* const kContinuePrefix = "[nexus: Continue the unfinished request below";

// The walk's directories: /work (where the session starts, the model's "") and /work/d (its "d").
const char* const kWork = "/work";
const char* const kWorkD = "/work/d";

// A directory as the model names it: "" for /work (and for none), "d" for /work/d.
std::string dirName(const std::string& dir) {
    return dir == kWorkD ? "d" : "";
}

// What Config::summarize gives here: a send carrying it starts with it.
const char* const kSummary = "S|";

// A model and effort as the spec writes a setting: a record of the two, "" for the harness's default.
std::string settingName(const std::string& model, const std::string& effort) {
    return "[m |-> \"" + model + "\", e |-> \"" + effort + "\"]";
}

std::string str(const std::string& s) {
    return "\"" + s + "\"";
}

const char* phaseName(Phase p) {
    switch (p) {
        case Phase::None: return "none";
        case Phase::Starting: return "starting";
        case Phase::Idle: return "idle";
        case Phase::Working: return "working";
        case Phase::Stopping: return "stopping";
        case Phase::Ending: return "ending";
    }
    return "?";
}

const char* stageName(Stage s) {
    switch (s) {
        case Stage::None: return "none";
        case Stage::Closed: return "closed";
        case Stage::Termed: return "termed";
        case Stage::Killed: return "killed";
    }
    return "?";
}

const char* activityName(sync::Activity a) {
    switch (a) {
        case sync::Activity::Idle: return "idle";
        case sync::Activity::Busy: return "busy";
        case sync::Activity::Down: return "down";
        case sync::Activity::Working: return "working";
    }
    return "?";
}

const char* effectKind(Effect::What w) {
    switch (w) {
        case Effect::What::Prompt: return "P";
        case Effect::What::Reply: return "F";
        case Effect::What::Tool: return "T";
        case Effect::What::Error: return "E";
        case Effect::What::Stopped: return "K";
        case Effect::What::Cut: return "X";
        case Effect::What::Compacted: return "C";
        case Effect::What::Notice: return "N";
    }
    return "?";
}

// The id of the server's prompt that waits (Supervisor.tla ServerPrompts): the restart, the limit stop, the recovery or
// the person's switch of account that wrote it. At most one waits at a time (OneResumeAtATime), so the text names it;
// one may run while another waits (a limit stop of a turn that runs one), and the one that runs is named by its turn
// (Walk::openId).
long long resumeId = 0;

// "p7" is prompt 7; the server's own prompt (kInterruptedPrompt, kSwitchedPrompt) the step's that wrote it; anything
// else 0.
long long promptId(const std::string& text) {
    if (isServerPrompt(text)) {
        return resumeId;
    }
    return text.size() > 1 && text[0] == 'p' ? static_cast<long long>(std::strtoull(text.c_str() + 1, nullptr, 10)) : 0;
}

// How many of the server's prompts wait: a system prompt makes no effect (Supervisor::putFirst), so the walk sees the
// one a step wrote by this count rising.
std::size_t resumesWaiting(const sync::DriverState& d) {
    return static_cast<std::size_t>(std::count_if(d.waiting.begin(), d.waiting.end(), isServerPrompt));
}

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "supervisor_walk: %s\n", why.c_str());
    std::exit(1);
}

Config config() {
    Config c;
    c.name = "ada";
    c.command = {"driver"};
    c.cwd = kWork;
    c.summarize = [](const std::string&) { return std::string(kSummary); };
    c.continuationContext = [] { return std::string(kSummary); };
    c.configured = "the walk";
    c.timing = Timing{100, 200, 50, 50};
    c.maxFailedStarts = kMaxFailed;
    c.maxRecoveries = kMaxRecoveries;
    c.recoveryWindow = 1000;
    c.recoveryBackoff = {10, 20, 40};
    return c;
}

class Walk {
public:
    Walk(Fault fault, bool churn, bool reports, bool swaps, bool compactions = false, bool restartsAI = false)
        : fault_(fault), churn_(churn), reports_(reports), swaps_(swaps), compactions_(compactions),
          restartsAI_(restartsAI) {
        Output out;
        sup_.emplace(configured(), committed_, now_, &out);
        carryOut(out);
        records_.push_back(record("init", "", 0, "", out));
        if (reports_) {
            // The session on an account from its first step, so a limit can hand its work on.
            ++switches_;
            switchAccount("x");
        }
    }

    bool step(Rng& rng) {
        Supervisor& s = *sup_;
        const bool alive = procs_ > 0 && s.phase() != Phase::None;
        const bool ending = s.phase() == Phase::Ending;
        const std::size_t r = rng.below(1000);
        // The AI taken out of ais.json, or put back: drawn from the top of the range, which no other step
        // below takes first, so a walk without churn draws as it did.
        if (churn_ && r >= 960 && (absent_ || removals_ < kMaxRemovals)) {
            return aiChurn(rng);
        }
        // With --swaps: a stale driver at its idle point is retired before anything else, as Drivers takes it (at the
        // adoption, and at each pass before a prompt); a swap adopts the driver alive (never one starting:
        // Drivers::swappable), from a range no other step draws first.
        if (swaps_ && s.staleQuiet()) {
            return take("retire-stale", "", 0, "", s.retireStale(now_));
        }
        if (swaps_ && r >= 940 && r < 960 && alive && s.phase() != Phase::Starting && !s.shuttingDown() &&
                adopts_ < kMaxAdopts) {
            return adopt(rng);
        }
        if (swaps_ && r >= 930 && r < 940 && s.staleBuild() && holds_ < kMaxHolds) {
            ++holds_;
            s.setRetireAtIdle(s.staleHeld());
            return take("hold", "", 0, "", Output{});
        }
        // A recovery owed, its backoff passed; the window of the recoveries run passing (not past a phase deadline,
        // which the clock would reach first).
        if (s.recoveryDue() && r % 4 == 0) {
            return recover();
        }
        if (s.forgetDue() && r % 8 == 1 && (!s.phaseDeadline() || *s.phaseDeadline() > std::max(now_, *s.forgetDue()))) {
            return later();
        }
        // With --restarts, the person restarts the AI's driver, whatever runs (Supervisor.tla PersonRestart).
        if (restartsAI_ && r % 8 == 5 && switches_ < kMaxSwitches) {
            return restartAI(rng);
        }
        // With --reports, the person picks an account sooner than the other switches come while a turn works (a usage
        // limit then hands its work to the one picked) and while a continuation waits for another account.
        if (reports_ && (s.phase() == Phase::Working || !s.state().continuationPrompt.empty()) && r % 16 == 3 &&
            switches_ < kMaxSwitches) {
            return account(rng);
        }
        if (s.phaseDeadline() && (r < 30 || (ending && r < 300))) {
            return timeout();
        }
        if (r < 100 && sent_ < kPrompts && !s.shuttingDown() && !unconfigured_ && !absent_) {
            return prompt();
        }
        if (r < 130 && sent_ < kPrompts && !s.shuttingDown()) {
            return queue();
        }
        if (r < 160) {
            return take("stop", "", 0, "", s.stop(now_));
        }
        if (r < 170 && alive && !ending) {
            if (rng.chance(2)) {
                return take("broken", "", 0, "", s.refused("line 3: not JSON", now_));
            }
            return take("broken", "", 0, "", s.closed("output", now_));
        }
        if (alive && (r < 185 || (ending && r < 500))) {
            return exit(rng);
        }
        if (r < 190 && !s.shuttingDown()) {
            return take("shutdown", "", 0, "", s.shutdown(now_));
        }
        if ((r < 194 || (s.shuttingDown() && !alive)) && restarts_ < kMaxRestarts) {
            return restart(rng);
        }
        if (r < 215 && switches_ < kMaxSwitches) {
            const std::size_t which = rng.below(5);
            return which == 0 ? setting(rng) : which == 1 ? account(rng) : which == 2 ? place(rng) : which == 3 ? limit()
                : configure();
        }
        // While starting is held back, the account's login may arrive (the secret dialog): it lifts the hold.
        if (r < 400 && s.held() && switches_ < kMaxSwitches) {
            return signin();
        }
        // While it shows down for a reason a start mends, an AI with fleet admin may start it again (nexus_bus_status
        // start; Supervisor.tla AdminStart): never past a hold for a sign-in (adminStartable). Not in the walks with
        // swaps, whose seeds are chosen for the stale drivers they retire.
        if (r < 460 && !swaps_ && s.adminStartable() && switches_ < kMaxSwitches) {
            return admin();
        }
        if (alive) {
            return message(rng);
        }
        if (sent_ < kPrompts && !s.shuttingDown() && !unconfigured_ && !absent_) {
            return prompt();
        }
        if (unconfigured_ && switches_ < kMaxSwitches) {
            return configure();
        }
        if (absent_) {
            return aiChurn(rng);
        }
        if (s.recoveryDue()) {
            return recover();
        }
        if (s.phaseDeadline()) {
            return timeout();
        }
        return restarts_ < kMaxRestarts && restart(rng);
    }

    const std::vector<std::string>& records() const { return records_; }
    std::size_t sent() const { return sent_; }
    std::size_t queued() const { return queued_; }
    std::size_t taken() const { return taken_; }
    std::size_t stops() const { return stops_.size(); }
    std::size_t restarts() const { return restarts_; }
    std::size_t written() const { return written_.size(); }
    std::size_t count(Effect::What w) const { return counts_[static_cast<int>(w)]; }
    std::size_t removals() const { return removals_; }
    std::size_t unknowns() const { return unknowns_; }
    std::size_t resumes() const { return resumes_; }
    std::size_t marked() const { return marked_; }
    std::size_t recovered() const { return recovered_; }
    std::size_t switchTold() const { return switchTold_; }
    std::size_t switchesUntold() const { return switchesUntold_; }
    std::size_t unreachables() const { return unreachables_; }
    std::size_t told() const { return told_; }
    std::size_t broken() const { return broken_; }
    std::size_t continued() const { return continued_; }
    std::size_t lost() const { return lost_; }
    std::size_t agentStops() const { return agentStops_; }
    std::size_t adopts() const { return adopts_; }
    std::size_t retiredStale() const { return retiredStale_; }
    std::size_t restartsIdle() const { return restartsIdle_; }
    std::size_t restartsDown() const { return restartsDown_; }
    std::size_t restartsBusy() const { return restartsBusy_; }
    std::size_t restartsFailed() const { return restartsFailed_; }
    std::size_t restartsAdmin() const { return restartsAdmin_; }

private:
    // The session's model and effort, and its account, as the store keeps them: a restart starts from them.
    Config configured() const {
        Config c = config();
        c.model = model_;
        c.effort = effort_;
        c.account = account_;
        c.cwd = dir_;
        c.here = here_;
        c.limited = limited_;
        c.present = !absent_;   // ais.json, which a restart reads again
        if (unconfigured_) {
            c.command.clear();
        }
        if (fault_ == Fault::Recover) {
            c.maxRecoveries = 0;    // a broken session stays broken, while the model owes it a recovery
        }
        return c;
    }

    // The AI taken out of ais.json, or put back (Drivers::present, from the hub's settle). With the remove
    // fault the supervisor is never told. While the server holds no list, the first one applied instead (learn): the
    // AI in it ("in") or not ("out"), from that list alone.
    bool aiChurn(Rng& rng) {
        if (!known_) {
            known_ = true;
            const bool in = rng.chance(2);
            absent_ = !in;
            return take("learn", "", 0, in ? "in" : "out", sup_->setPresent(in, now_));
        }
        absent_ = !absent_;
        if (absent_) {
            ++removals_;
        }
        const char* op = absent_ ? "remove" : "back";
        if (fault_ == Fault::Remove) {
            return take(op, "", 0, "", Output{});
        }
        return take(op, "", 0, "", sup_->setPresent(!absent_, now_));
    }

    // A swap: the image swapped to builds the supervisor again from its snapshot, under the configuration as the
    // store and the files hold it, and marks the driver alive as running the build before. Nothing is written,
    // started or shown (Supervisor::adopt), and adopted() holds it to a configuration that has not changed here.
    bool adopt(Rng& rng) {
        ++adopts_;
        // The harness is the same across swaps: a driver still stale keeps what its harness reports (Supervisor.tla
        // Adopt keeps reports while stale; Drivers reads it from the session's harness each time).
        const bool reports = sup_->staleBuild() ? sup_->staleReportsWork() : rng.below(2) == 0;
        const Supervisor::Snapshot snap = sup_->snapshot();
        sup_.emplace(Supervisor::adopt(configured(), snap));
        if (sup_->snapshot() != snap) {
            fail("the adopted supervisor is not the one swapped from");
        }
        Output out = sup_->adopted(now_);
        if (!(out == Output{})) {
            fail("an adoption under the same configuration did something");
        }
        sup_->adoptedFromSwap(reports, rng.below(4) == 0);
        return take("adopt", "", 0, "", std::move(out));
    }

    // The drivers file loses the AI's driver, or gives it back (the server's Drivers::showResolved): no prompt
    // is sent to the supervisor while it has none, as the server refuses it for want of a driver.
    bool configure() {
        ++switches_;
        unconfigured_ = !unconfigured_;
        Config c = configured();
        return take("configure", "", 0, unconfigured_ ? "none" : "driver", sup_->configure(c.command, c.cwd,
            c.configured, now_));
    }

    // The session's account signed in while starting is held back (its login arrived through the secret dialog).
    bool signin() {
        ++switches_;
        return take("signin", "", 0, "", sup_->signedIn(now_));
    }

    // The person restarts the AI's driver (/restart; Drivers::restartAI), never refused; one time in four it is an admin
    // AI's `nexus-server restart-ai` ("admin"), which keeps a hold for a sign-in.
    bool restartAI(Rng& rng) {
        ++switches_;
        const bool person = rng.below(4) != 0;
        if (!person) ++restartsAdmin_;
        const Phase phase = sup_->phase();
        if (!sup_->restartCannotStart().empty()) {
            ++restartsFailed_;
        } else if (phase == Phase::Working || phase == Phase::Stopping) {
            ++restartsBusy_;
        } else if (phase == Phase::Idle) {
            ++restartsIdle_;
        } else {
            ++restartsDown_;
        }
        return take("restart-ai", "", 0, person ? "person" : "admin", sup_->restart(now_, person));
    }

    // An AI with fleet admin asks nexus to start the driver again (Drivers::adminStart).
    bool admin() {
        ++switches_;
        return take("admin", "", 0, "", sup_->adminStart(now_));
    }

    bool place(Rng& rng) {
        ++switches_;
        dir_ = rng.chance(2) ? kWork : kWorkD;
        here_ = rng.below(4) != 0;
        return take("place", "", 0, dirName(dir_), sup_->setPlace(dir_, here_, now_));
    }

    // The session's limit changes (its AI's "limit", or its account's billing, on a reload): tightened, an open
    // turn on a driver started without it is stopped, and the server's prompt to go on put first, the model's
    // LimitStopOf(switches); loosened, the turn finishes as it started.
    bool limit() {
        ++switches_;
        limited_ = !limited_;
        const std::size_t before = resumesWaiting(sup_->state());
        Output out = sup_->setLimited(limited_, now_);
        if (resumesWaiting(sup_->state()) > before) {
            resumeId = -static_cast<long long>(kMaxRestarts + switches_);
        }
        return take("limit", "", 0, limited_ ? "on" : "off", std::move(out));
    }

    bool setting(Rng& rng) {
        ++switches_;
        const char* models[] = {"", "m", "n"};
        model_ = models[rng.below(3)];
        effort_ = rng.chance(2) ? "high" : "";
        return take("setting", "", 0, settingName(model_, effort_), sup_->setOptions(model_, effort_, now_));
    }

    bool account(Rng& rng) {
        ++switches_;
        const char* accounts[] = {"", "x", "y"};
        return switchAccount(accounts[rng.below(3)]);
    }

    // The person's switch of account, as Drivers is given it once the hub committed it: setAccount (configured), then,
    // when the account changed (Hub::set's `switched`), accountSwitched, in one step (Supervisor.tla SetAccount,
    // Switched). The server's prompt it puts first is the model's SwitchOf(switches).
    bool switchAccount(const std::string& account) {
        const bool changed = account != account_;
        if (changed && fault_ == Fault::Switch && sup_->state().openTurn == 0 && sup_->state().waiting.empty() &&
                sup_->state().continuationPrompt.empty() && !sup_->shuttingDown() && sup_->present()) {
            ++switchesUntold_;
        }
        account_ = account;
        Output out = sup_->setAccount(account_, now_);
        if (changed && fault_ != Fault::Switch) {
            const std::size_t before = resumesWaiting(sup_->state());
            Output told = sup_->accountSwitched(now_);
            if (resumesWaiting(sup_->state()) > before) {
                resumeId = -static_cast<long long>(kMaxRestarts + switches_);
                ++switchTold_;
            }
            for (Effect& e : told.effects) out.effects.push_back(std::move(e));
            for (Command& c : told.commands) out.commands.push_back(std::move(c));
            out.durable = out.durable || told.durable;
            out.taken += told.taken;
            out.staleRetired = out.staleRetired || told.staleRetired;
        }
        return take("account", "", 0, account_, std::move(out));
    }

    bool prompt() {
        ++sent_;
        return take("prompt", "", 0, "", sup_->prompt("p" + std::to_string(sent_), now_));
    }

    bool queue() {
        ++sent_;
        const std::string text = "p" + std::to_string(sent_);
        committedQueue_.push_back(text);
        ++queued_;
        return take("queue", "", 0, "", sup_->queued(text, now_));
    }

    bool timeout() {
        const Millis at = *sup_->phaseDeadline();
        const std::optional<Millis> forget = sup_->forgetDue();
        if (at > now_ + 1 && !(forget && *forget < at)) {
            now_ = at - 1;
            Output early = sup_->tick(now_);
            if (!early.effects.empty() || !early.commands.empty() || early.durable || sup_->phaseDeadline() != at) {
                fail("a tick one millisecond before the deadline did something");
            }
        }
        now_ = std::max(now_, at);
        return take("timeout", "", 0, "", sup_->tick(now_));
    }

    // The recovery owed, at its time: its prompt, when it writes one, is the model's RecoverOf(rcs).
    bool recover() {
        now_ = std::max(now_, *sup_->recoveryDue());
        const std::size_t before = resumesWaiting(sup_->state());
        Output out = sup_->tick(now_);
        ++recovered_;
        if (resumesWaiting(sup_->state()) > before) {
            resumeId = -static_cast<long long>(kMaxRestarts + kMaxSwitches + recovered_);
            ++told_;
        }
        return take("recover", "", 0, "", std::move(out));
    }

    // The window of the recoveries run passes, the AI well: they are forgotten.
    bool later() {
        now_ = std::max(now_, *sup_->forgetDue());
        return take("later", "", 0, "", sup_->tick(now_));
    }

    bool exit(Rng& rng) {
        const char* how[] = {"exited with status 0", "exited with status 1", "was killed by signal 9"};
        Output out = sup_->exited(how[rng.below(3)], now_);
        --procs_;
        toldModel_.clear();
        toldEffort_.clear();
        return take("exit", "", 0, "", std::move(out));
    }

    // With --ais-churn, one restart in three finds the committed AIs list unreadable (restart-unknown): the
    // server holds none, and the AI reads out (Drivers::listed) until one is applied. A restart that reads the list
    // after one that did not may find the AI in it or not.
    bool restart(Rng& rng) {
        const bool unread = churn_ && rng.chance(3);
        if (unread) {
            known_ = false;
            absent_ = true;
            ++unknowns_;
        } else if (!known_) {
            known_ = true;
            absent_ = rng.chance(2);
        }
        ++restarts_;
        procs_ = 0;     // the old server's driver reads the end of its input and exits
        toldModel_.clear();
        toldEffort_.clear();
        sync::DriverState state = committed_;
        if (fault_ == Fault::Turn) {
            state.nextTurn = 1;
        }
        if (fault_ == Fault::Resume) {
            state.session.clear();
        }
        std::vector<std::string> queue = committedQueue_;
        if (fault_ == Fault::Queue) {
            queue.clear();
        }
        Config c = configured();
        if (fault_ == Fault::Setting) {
            c.model.clear();
            c.effort.clear();
        }
        if (fault_ == Fault::Account) {
            c.account.clear();
        }
        if (fault_ == Fault::Limit) {
            c.limited = false;
        }
        if (fault_ == Fault::Dir) {
            state.sessionDir.clear();
        }
        if (fault_ == Fault::Unknown && unread) {
            c.present = true;   // no list held read as "every AI is in it"
        }
        if (state.working && state.openTurn == 0) {
            ++marked_;
        }
        if (fault_ == Fault::Continue && !state.continuationPrompt.empty()) {
            state.continuationPrompt.clear();     // the work a limit handed on, lost
            ++lost_;
        }
        // Drivers::start: no driver resolves, so what waited cannot be sent; dropped, with a notice.
        const bool dropped = unconfigured_ && !state.waiting.empty();
        if (dropped) {
            state.waiting.clear();
        }
        if (fault_ == Fault::Interrupt) {
            state.working = false;   // the mark lost: an interrupted AI not told to go on
        }
        Output out;
        const std::size_t before = resumesWaiting(state);
        sup_.emplace(std::move(c), state, now_, &out, std::move(queue));
        if (resumesWaiting(sup_->state()) > before) {
            resumeId = -static_cast<long long>(restarts_);
            ++resumes_;
        }
        if (dropped) {
            out.effects.push_back(Effect{Effect::What::Notice, "dropped", 0});
            out.durable = true;
        }
        return take(unread ? "restart-unknown" : "restart", "", 0, "", std::move(out));
    }

    // The turns a driver may name here (the model's Turns): about the open one, and the last and next written.
    std::uint64_t someTurn(Rng& rng) const {
        const std::uint64_t open = sup_->state().openTurn;
        const std::uint64_t next = sup_->state().nextTurn;
        std::vector<std::uint64_t> turns;
        for (std::uint64_t t : {open - 1, open, open + 1, next - 1, next}) {
            if (t >= 1 && t <= next) {
                turns.push_back(t);
            }
        }
        return turns[rng.below(turns.size())];
    }

    bool message(Rng& rng) {
        using namespace nexus::driver;
        const Phase phase = sup_->phase();
        const std::uint64_t open = sup_->state().openTurn;
        if (reports_ && rng.below(4) == 0) {
            return report(rng, open);
        }
        // With --compactions: a compaction's start, or its end, ok or failed (models/Compaction.tla), in a turn or between
        // turns. Drawn only with the flag, so every other walk keeps its seeds' steps.
        if (compactions_ && rng.below(5) == 0) {
            const std::size_t c = rng.below(4);
            return say(Compaction{c < 2, c != 3}, rng);
        }
        const std::size_t r = rng.below(100);
        if (phase == Phase::Starting) {
            if (r < 82) {
                return say(Hello{1, "walk", {"limit"}}, rng);
            }
            if (r < 92) {
                return say(Hello{1, "walk"}, rng);     // without the limit feature: ended if started limited
            }
            if (r < 95) {
                return say(Hello{2, "walk"}, rng);
            }
        } else if (phase == Phase::Idle && r < 90) {
            if (r < 45) {
                return say(Session{rng.chance(2) ? "a" : "b"}, rng);
            }
            return say(Credential{Billing::Subscription, "max"}, rng);
        } else if ((phase == Phase::Working || phase == Phase::Stopping) && r < 95) {
            if (r < 8) {
                return say(Session{rng.chance(2) ? "a" : "b"}, rng);
            }
            if (r < 12) {
                return say(Credential{Billing::Subscription, "max"}, rng);
            }
            if (r < 13) {
                // A harness failure, or a provider not reached (reach.py): one recoverable error to the model (an error
                // of code ""), never a lost login. Told apart by the turn, so that the walk's draws are as before.
                return say(Error{"it failed", "try again", open, open % 2 != 0 ? ErrorCode::Harness :
                    ErrorCode::Unreachable}, rng);
            }
            if (r < 14) {
                // A rate limit or an overload: shown down, and owed no recovery (Supervisor.tla thr).
                return say(Error{"too many requests", "wait", open, ErrorCode::RateLimit}, rng);
            }
            if (r < 15) {
                return say(Error{"not signed in", "sign in", open, ErrorCode::NoCredential}, rng);
            }
            if (r < 50) {
                return say(Text{open, rng.chance(2) ? "x" : "y"}, rng);
            }
            if (r < 65) {
                return say(TextEnd{open}, rng);
            }
            if (r < 75) {
                return say(Tool{open, "Bash", "ls"}, rng);
            }
            const Outcome outcomes[] = {Outcome::Ok, Outcome::Ok, Outcome::Stopped, Outcome::Error};
            return say(Done{open, outcomes[rng.below(4)], 0.01, std::nullopt}, rng);
        }
        // Anything, rarely: what the protocol allows elsewhere and what it does not.
        switch (rng.below(9)) {
            case 0: return say(Session{rng.chance(2) ? "a" : "b"}, rng);
            case 1: return say(Credential{rng.chance(3) ? Billing::ApiKey : Billing::Subscription, "max"}, rng);
            case 2: return say(Credential{rng.chance(3) ? Billing::None : Billing::Subscription, ""}, rng);
            case 3: return say(Error{"it failed", "try again", std::nullopt, rng.chance(4) ? ErrorCode::NoCredential :
                rng.chance(2) ? ErrorCode::SessionNotFound : open % 2 != 0 ? ErrorCode::Other : ErrorCode::Unreachable},
                rng);
            case 4: return say(Error{"it failed", "try again", open != 0 && rng.chance(2) ? open : someTurn(rng),
                ErrorCode::Harness}, rng);
            case 5: return say(Hello{1, "walk"}, rng);
            case 6: return say(Text{someTurn(rng), "z"}, rng);
            case 7: return say(TextEnd{someTurn(rng)}, rng);
            default: return say(Done{someTurn(rng), Outcome::Ok, std::nullopt, std::nullopt}, rng);
        }
    }

    // With --reports: child agents, the harness's own work, or a limit (mostly the open turn's, when one is open).
    bool report(Rng& rng, std::uint64_t open) {
        using namespace nexus::driver;
        const std::size_t r = rng.below(100);
        if (r < (open != 0 ? 20u : 45u)) {
            return say(ChildAgents{static_cast<std::uint32_t>(rng.below(3))}, rng);
        }
        if (r < (open != 0 ? 30u : 75u)) {
            return say(Busy{rng.chance(2)}, rng);
        }
        const ErrorCode code = rng.chance(2) ? ErrorCode::UsageLimit : ErrorCode::ModelLimit;
        std::optional<std::uint64_t> turn;
        if (open != 0 && rng.below(4) != 0) {
            turn = open;
        } else if (rng.chance(2)) {
            turn = someTurn(rng);
        }
        return say(Error{"a limit", "wait", turn, code}, rng);
    }

    bool say(const driver::DriverMessage& m, Rng&) {
        using namespace nexus::driver;
        std::string kind;
        std::uint64_t t = 0;
        std::string v;
        if (const Hello* h = std::get_if<Hello>(&m)) {
            kind = "hello";
            const bool limits = std::find(h->features.begin(), h->features.end(), "limit") != h->features.end();
            v = std::to_string(h->protocol) + (h->protocol == 1 && !limits ? "n" : "");
        } else if (const Credential* c = std::get_if<Credential>(&m)) {
            kind = "credential";
            v = std::string(billingName(c->billing));
        } else if (const Session* s = std::get_if<Session>(&m)) {
            kind = "session";
            v = s->id;
        } else if (const Text* x = std::get_if<Text>(&m)) {
            kind = "text";
            t = x->turn;
        } else if (const TextEnd* e = std::get_if<TextEnd>(&m)) {
            kind = "text-end";
            t = e->turn;
        } else if (const Tool* tool = std::get_if<Tool>(&m)) {
            kind = "tool";
            t = tool->turn;
        } else if (const Done* d = std::get_if<Done>(&m)) {
            kind = "done";
            t = d->turn;
            v = std::string(outcomeName(d->outcome));
        } else if (const Error* e2 = std::get_if<Error>(&m)) {
            if (e2->code == ErrorCode::Unreachable) ++unreachables_;
            const bool limit = e2->code == ErrorCode::UsageLimit || e2->code == ErrorCode::ModelLimit;
            kind = limit ? "limit" : "error";
            t = e2->turn.value_or(0);
            v = limit ? (e2->code == ErrorCode::UsageLimit ? "usage" : "model")
                : e2->code == ErrorCode::NoCredential ? "no-credential"    // Unreachable: "", any harness failure
                : e2->code == ErrorCode::RateLimit ? "rate-limit" : "";
        } else if (const ChildAgents* a = std::get_if<ChildAgents>(&m)) {
            kind = "agents";
            v = a->count != 0 ? "1" : "0";
        } else if (const Busy* busy = std::get_if<Busy>(&m)) {
            kind = "busy";
            v = busy->busy ? "1" : "0";
        } else if (const Compaction* c = std::get_if<Compaction>(&m)) {
            kind = "compaction";
            v = c->start ? "start" : c->ok ? "ok" : "failed";
        }
        return take("message", kind, t, v, sup_->message(m, now_));
    }

    bool take(const char* op, const std::string& kind, std::uint64_t t, const std::string& v, Output out) {
        if (out.staleRetired) {
            ++retiredStale_;
        }
        carryOut(out);
        records_.push_back(record(op, kind, t, v, out));
        if ((sup_->crashed() || sup_->turnErrored()) && !sup_->held() && !sup_->shuttingDown()) {
            ++broken_;
        }
        return true;
    }

    // As the server does: the durable state committed with the effects, then the commands.
    void carryOut(const Output& out) {
        astop_ = 0;
        if (out.durable) {
            committed_ = sup_->state();
        }
        // The store's queue: the hub put a queued prompt at its end before the supervisor saw it; the output's
        // dequeues take from its head. The supervisor's list must be the same.
        if (out.taken > committedQueue_.size()) {
            fail("the supervisor took more queued prompts than the queue holds");
        }
        committedQueue_.erase(committedQueue_.begin(), committedQueue_.begin() + static_cast<std::ptrdiff_t>(out.taken));
        taken_ += out.taken;
        if (committedQueue_ != sup_->queue() && fault_ != Fault::Queue) {
            fail("the supervisor's queue is not the store's");
        }
        for (const Effect& e : out.effects) {
            const auto what = static_cast<std::size_t>(e.what);
            if (what >= kEffectKinds) {
                fail("an effect of a kind the walk does not count: add it to kEffectKinds");
            }
            ++counts_[what];
        }
        for (const Command& c : out.commands) {
            if (c.kind == Command::Kind::Start) {
                ++procs_;
                resumed_.clear();
                toldModel_.clear();     // a driver starts on the harness's defaults, but for what its start gives
                toldEffort_.clear();
                for (std::size_t i = 0; i + 1 < c.argv.size(); ++i) {
                    if (c.argv[i] == "--resume") {
                        resumed_ = c.argv[i + 1];
                    } else if (c.argv[i] == "--model") {
                        toldModel_ = c.argv[i + 1];
                    } else if (c.argv[i] == "--effort") {
                        toldEffort_ = c.argv[i + 1];
                    }
                }
            } else if (c.kind == Command::Kind::Write) {
                const auto d = driver::decodeServerMessage(std::string_view(c.line).substr(0, c.line.size() - 1));
                if (!d.message) {
                    fail("the supervisor wrote a line that does not decode: " + d.error);
                }
                if (const driver::Send* send = std::get_if<driver::Send>(&*d.message)) {
                    // Ended-work notice (if any), then the summary, if any; then a continuation's prefix, then the
                    // prompt (Supervisor::writeNext, Supervisor.tla WriteNextWith, cont).
                    std::string text = send->prompt;
                    if (text.rfind("[nexus: notice ended-work-", 0) == 0) {
                        const std::size_t end = text.find("]\n\n");
                        if (end == std::string::npos) {
                            fail("an ended-work send without the end of its notice");
                        }
                        text = text.substr(end + 3);
                    }
                    const bool sum = text.rfind(kSummary, 0) == 0;
                    if (sum) {
                        text = text.substr(std::string(kSummary).size());
                    }
                    if (text.rfind(kContinuePrefix, 0) == 0) {
                        const std::size_t end = text.find("]\n\n");
                        if (end == std::string::npos) {
                            fail("a continuation's send without the end of its prefix");
                        }
                        text = text.substr(end + 3);
                        ++continued_;
                    }
                    const std::string& prompt = text;
                    written_.push_back({promptId(prompt), send->turn, settingName(toldModel_, toldEffort_), sum});
                } else if (const driver::Settings* set = std::get_if<driver::Settings>(&*d.message)) {
                    // As the driver applies it: a field left out (empty) stays as it is.
                    if (!set->model.empty()) {
                        toldModel_ = set->model;
                    }
                    if (!set->effort.empty()) {
                        toldEffort_ = set->effort;
                    }
                } else if (const driver::Stop* stop = std::get_if<driver::Stop>(&*d.message)) {
                    // With no turn open, the stop of the last turn that ends what outlived it (Supervisor.tla
                    // StopAgents, astop); else the open turn's.
                    if (sup_->state().openTurn == 0) {
                        astop_ = stop->turn;
                        ++agentStops_;
                    } else {
                        stops_.push_back(stop->turn);
                    }
                }
            }
        }
    }

    // The id of the open turn's prompt: the server's own is the one written for that turn, since a limit stop of it
    // writes the next one while it still runs (Supervisor.tla LimitSet; promptId names only the one that waits).
    long long openId() const {
        const std::string& text = sup_->openPrompt();
        const std::uint64_t open = sup_->state().openTurn;
        if (isServerPrompt(text) && open != 0) {
            for (auto w = written_.rbegin(); w != written_.rend(); ++w) {
                if (w->t == open) {
                    return w->p;
                }
            }
        }
        return promptId(text);
    }

    std::string record(const char* op, const std::string& kind, std::uint64_t t, const std::string& v,
                       const Output& out) const {
        const Supervisor& s = *sup_;
        std::ostringstream o;
        // A setting's value is a record; every other value a string.
        const std::string value = std::string(op) == "setting" ? v : str(v);
        o << "[op |-> " << str(op) << ", kind |-> " << str(kind) << ", t |-> " << t << ", v |-> " << value
          << ", sent |-> " << sent_ << ", restarts |-> " << restarts_ << ", phase |-> " << str(phaseName(s.phase()))
          << ", stage |-> " << str(stageName(s.stage())) << ", open |-> " << s.state().openTurn << ", prompt |-> "
          << openId() << ", next |-> " << s.state().nextTurn << ", waiting |-> <<";
        for (std::size_t i = 0; i < s.state().waiting.size(); ++i) {
            o << (i ? ", " : "") << promptId(s.state().waiting[i]);
        }
        o << ">>, queue |-> <<";
        for (std::size_t i = 0; i < s.queue().size(); ++i) {
            o << (i ? ", " : "") << promptId(s.queue()[i]);
        }
        o << ">>, session |-> " << str(s.state().session) << ", gathered |-> " << (s.gathering() ? "TRUE" : "FALSE")
          << ", finished |-> " << (s.finished() ? "TRUE" : "FALSE") << ", failed |-> " << s.failedStarts()
          << ", blocked |-> " << (s.held() ? "TRUE" : "FALSE") << ", nocred |-> "
          << (s.noCredential() ? "TRUE" : "FALSE") << ", down |-> "
          << (s.shuttingDown() ? "TRUE" : "FALSE") << ", procs |-> " << procs_ << ", written |-> <<";
        for (std::size_t i = 0; i < written_.size(); ++i) {
            o << (i ? ", " : "") << "[p |-> " << written_[i].p << ", t |-> " << written_[i].t << ", v |-> "
              << written_[i].v << ", sum |-> " << (written_[i].sum ? "TRUE" : "FALSE") << "]";
        }
        o << ">>, stops |-> <<";
        for (std::size_t i = 0; i < stops_.size(); ++i) {
            o << (i ? ", " : "") << stops_[i];
        }
        o << ">>, fx |-> <<";
        for (std::size_t i = 0; i < out.effects.size(); ++i) {
            const Effect& e = out.effects[i];
            const bool prompt = e.what == Effect::What::Prompt;
            o << (i ? ", " : "") << "[k |-> " << str(effectKind(e.what)) << ", t |-> " << e.turn << ", p |-> "
              << (prompt ? promptId(e.text) : 0) << "]";
        }
        o << ">>, resumed |-> " << str(resumed_) << ", setting |-> " << settingName(s.model(), s.effort())
          << ", told |-> " << settingName(toldModel_, toldEffort_)
          << ", account |-> " << str(s.account()) << ", drv |-> " << str(s.driverAccount()) << ", retiring |-> "
          << (s.retiring() ? "TRUE" : "FALSE") << ", crashed |-> " << (s.crashed() ? "TRUE" : "FALSE")
          << ", refusing |-> " << (s.refusingLimit() ? "TRUE" : "FALSE")
          << ", unconf |-> " << (s.unconfigured() ? "TRUE" : "FALSE")
          << ", activity |-> " << str(activityName(activity())) << ", dir |-> " << str(dirName(s.cwd()))
          << ", absent |-> " << ((fault_ == Fault::Remove ? absent_ : !s.present()) ? "TRUE" : "FALSE")
          << ", here |-> " << (s.here() ? "TRUE" : "FALSE") << ", ddir |-> " << str(dirName(s.driverCwd())) << ", sdir |-> "
          << str(dirName(s.state().sessionDir)) << ", owner |-> " << str(s.state().sessionAccount.value_or(""))
          << ", summary |-> " << (s.state().summary ? "TRUE" : "FALSE")
          << ", lim |-> " << (s.limited() ? "TRUE" : "FALSE") << ", dlim |-> " << (s.driverLimited() ? "TRUE" : "FALSE")
          << ", errored |-> " << (s.turnErrored() ? "TRUE" : "FALSE") << ", owe |-> " << (s.owed() ? "TRUE" : "FALSE")
          << ", owework |-> " << (s.owedWork() ? "TRUE" : "FALSE") << ", rec |-> " << s.recoveries()
          << ", sh |-> " << (s.signInHeld() ? "TRUE" : "FALSE")
          << ", rl |-> " << (s.relaunchOwed() ? "TRUE" : "FALSE")
          << ", re |-> " << (s.restartEnds() ? "TRUE" : "FALSE")
          // The credits' hold (Supervisor.tla ch): the walk keeps no wall clock, so no reset is ever ahead and it stays
          // FALSE; bound at every step all the same, so the code never holds for credits where the model does not.
          << ", ch |-> " << (s.creditsHold() ? "TRUE" : "FALSE")
          << ", switches |-> " << switches_;
        const Supervisor::Snapshot snap = s.snapshot();
        o << ", agents |-> " << (snap.childAgents != 0 ? "TRUE" : "FALSE") << ", busy |-> "
          << (snap.harnessBusy ? "TRUE" : "FALSE") << ", astop |-> " << astop_
          << ", cont |-> " << promptId(s.state().continuationPrompt) << ", pend |-> "
          << (s.state().modelLimitPending ? "TRUE" : "FALSE") << ", exh |-> {";
        for (std::size_t i = 0; i < s.state().exhaustedAccounts.size(); ++i) {
            o << (i ? ", " : "") << str(s.state().exhaustedAccounts[i]);
        }
        o << "}, mark |-> " << (s.state().working ? "TRUE" : "FALSE") << ", stale |-> "
          << (s.staleBuild() ? "TRUE" : "FALSE") << ", reports |-> " << (s.staleReportsWork() ? "TRUE" : "FALSE")
          << ", hold |-> " << (s.staleHeld() ? "TRUE" : "FALSE") << "]";
        return o.str();
    }

    // The code's activity; with the activity fault, a crash reads as idle, as a cursor that forgot it would show.
    sync::Activity activity() const {
        const sync::Activity a = sup_->activity();
        if (fault_ == Fault::Activity && a == sync::Activity::Down && !sup_->held()) {
            return sync::Activity::Idle;
        }
        return a;
    }

    Fault fault_;
    bool churn_ = false;        // the AI is taken out of ais.json and put back
    bool reports_ = false;      // the driver reports child agents, its harness's own work and limits
    bool swaps_ = false;        // swaps adopt the driver alive, and a stale one is retired at its idle point
    bool compactions_ = false;  // the driver reports its harness's compactions
    std::size_t holds_ = 0;
    std::size_t adopts_ = 0;
    std::size_t retiredStale_ = 0;
    bool restartsAI_ = false;   // the person restarts the AI's driver (--restarts)
    std::size_t restartsIdle_ = 0;      // restarts of an idle driver
    std::size_t restartsDown_ = 0;      // restarts with a driver starting or ending, or none alive
    std::size_t restartsBusy_ = 0;      // restarts with a turn open or stopping
    std::size_t restartsFailed_ = 0;    // restarts where no driver can start
    std::size_t restartsAdmin_ = 0;     // restarts asked by `restart-ai`, not the person
    std::size_t continued_ = 0; // sends of a continuation
    std::size_t lost_ = 0;      // restarts that lost a continuation (the continue fault)
    std::uint64_t astop_ = 0;           // the turn of the stop this step wrote with no turn open, 0 for none
    std::size_t agentStops_ = 0;        // such stops, in all
    bool absent_ = false;       // it is out now (always while no list is held)
    bool known_ = true;         // the server holds a AIs list (false after a restart that could not read it)
    std::size_t removals_ = 0;
    std::size_t unknowns_ = 0;  // restarts that held no list
    std::size_t resumes_ = 0;   // restarts that told an interrupted AI to go on
    std::size_t marked_ = 0;    // restarts that found only the working mark (the stop had cut the turn)
    std::size_t recovered_ = 0; // recoveries run (the model's rcs)
    std::size_t switchTold_ = 0;    // switches of account that told the AI to go on (Supervisor::accountSwitched)
    std::size_t switchesUntold_ = 0;    // with --faulty-switch: switches that would have told it
                                        // (Supervisor.tla SwitchTells)
    std::size_t unreachables_ = 0;  // errors of a provider not reached (ErrorCode::Unreachable) the driver said
    std::size_t told_ = 0;      // of them, the ones that told the AI to go on
    std::size_t broken_ = 0;      // steps that left the session broken: crashed or a turn errored
    Millis now_ = 1000;
    sync::DriverState committed_;
    std::optional<Supervisor> sup_;
    std::size_t procs_ = 0;
    std::size_t sent_ = 0;
    std::size_t restarts_ = 0;
    std::vector<std::string> committedQueue_;   // the tab's queue as the store holds it
    struct Written {
        long long p;
        std::uint64_t t;
        std::string v;
        bool sum;
    };
    std::vector<Written> written_;
    std::size_t switches_ = 0;
    bool unconfigured_ = false;         // the AI has no driver configured
    std::string model_;
    std::string effort_;
    std::string account_;
    std::string dir_ = kWork;   // the session's place, as the accounts hold it: a restart starts from it
    bool here_ = true;
    bool limited_ = false;      // the session's limit (its AI's, from the files): a restart starts from it
    std::vector<std::uint64_t> stops_;          // the turn of every stop written
    std::size_t queued_ = 0;
    std::size_t taken_ = 0;
    std::string resumed_;
    std::string toldModel_;     // what the driver alive was told, from the settings lines written to it
    std::string toldEffort_;
    // One count per Effect::What, Compacted the last: a kind past the array wrote into records_ beside it and broke the
    // heap (the compactions walks, from when Compacted was added).
    static constexpr std::size_t kEffectKinds = static_cast<std::size_t>(Effect::What::Compacted) + 1;
    std::size_t counts_[kEffectKinds] = {};
    std::vector<std::string> records_;
};

bool parse(const char* s, std::uint64_t& v) {
    char* end = nullptr;
    v = std::strtoull(s, &end, 10);
    return end != s && *end == '\0';
}

int walk(std::uint64_t seed, std::uint64_t steps, Fault fault, bool churn, bool reports, bool swaps, bool compactions,
         bool restartsAI, const char* path) {
    Rng rng{seed};
    Walk w(fault, churn, reports, swaps, compactions, restartsAI);
    for (std::uint64_t i = 0; i < steps && w.step(rng); ++i) {
    }
    std::ofstream out(path);
    if (!out) {
        std::fprintf(stderr, "supervisor_walk: cannot write %s\n", path);
        return 1;
    }
    const char* faults[] = {"", ", faulty turn", ", faulty resume", ", faulty queue", ", faulty setting",
                            ", faulty account", ", faulty activity", ", faulty dir", ", faulty limit",
                            ", faulty remove", ", faulty unknown", ", faulty interrupt", ", faulty recover",
                            ", faulty continue", ", faulty switch"};
    out << "---- MODULE SupervisorTraceData ----\nEXTENDS Integers   \\* the resume prompts are negative ids (Supervisor.tla Resumes)\n";
    out << "\\* Written by tests/server/supervisor_walk: seed " << seed << ", " << steps << " steps"
        << (churn ? ", AIs churn" : "") << (reports ? ", reports" : "") << (swaps ? ", swaps" : "")
        << (restartsAI ? ", restarts" : "") << faults[static_cast<int>(fault)] << ".\n";
    out << "TracePrompts == " << w.sent() << "\n";
    out << "TraceMaxWaiting == " << kPrompts << "\n";
    out << "TraceMaxFailedStarts == " << kMaxFailed << "\n";
    out << "TraceMaxRestarts == " << kMaxRestarts << "\n";
    out << "TraceSessions == {\"a\", \"b\"}\n";
    out << "TraceModels == {\"m\", \"n\"}\n";
    out << "TraceEfforts == {\"high\"}\n";
    out << "TraceAccounts == {\"x\", \"y\"}\n";
    out << "TraceDirs == {\"d\"}\n";
    out << "TraceMaxSwitches == " << kMaxSwitches << "\n";
    out << "TraceMaxRemovals == " << kMaxRemovals << "\n";
    out << "TraceMaxRecoveries == " << kMaxRecoveries << "\n";
    out << "TraceMaxRecovered == " << w.recovered() + 1 << "\n";   // one past the walk's: never the bound
    out << "TraceMaxAdopts == " << w.adopts() << "\n";
    out << "Trace == <<\n";
    const auto& records = w.records();
    for (std::size_t k = 0; k < records.size(); ++k) {
        out << "  " << records[k] << (k + 1 < records.size() ? ",\n" : "\n");
    }
    out << ">>\n====\n";
    out.close();
    if (!out) {
        std::fprintf(stderr, "supervisor_walk: writing %s failed\n", path);
        return 1;
    }
    std::printf("supervisor_walk: seed %llu, %llu steps%s: %zu records, %zu prompts (%zu queued, %zu taken), "
                "%zu written, %zu stops, %zu replies, "
                "%zu tools, %zu stopped, %zu cut, %zu notices, %zu restarts (%zu resumed, %zu by the mark), %zu removals, "
                "%zu broken, %zu recoveries (%zu told to go on), %zu switches of account told to go on, "
                "%zu unreachable, "
                "%zu stops with no turn open, %zu continued, %zu swaps (%zu stale drivers retired) -> %s\n",
                static_cast<unsigned long long>(seed), static_cast<unsigned long long>(steps),
                faults[static_cast<int>(fault)], records.size(), w.sent(), w.queued(), w.taken(), w.written(), w.stops(),
                w.count(Effect::What::Reply),
                w.count(Effect::What::Tool), w.count(Effect::What::Stopped), w.count(Effect::What::Cut),
                w.count(Effect::What::Notice), w.restarts(), w.resumes(), w.marked(), w.removals(), w.broken(),
                w.recovered(), w.told(), w.switchTold(), w.unreachables(), w.agentStops(), w.continued(), w.adopts(),
                w.retiredStale(), path);
    // The plain walks (tlc_supervisor_trace_seed_*) bind it; the others have their own steps to cover.
    if (fault == Fault::None && !churn && !reports && !swaps && !compactions && w.unreachables() == 0) {
        std::fprintf(stderr, "supervisor_walk: the walk never said a provider was not reached (ErrorCode::Unreachable), "
                     "so its trace binds nothing of it; try another seed\n");
        return 1;
    }
    if (restartsAI) {
        std::printf("supervisor_walk: restarts: %zu with a turn open or stopping, %zu idle, %zu starting, ending or none, "
                    "%zu where no driver can start; %zu by restart-ai\n", w.restartsBusy(), w.restartsIdle(),
                    w.restartsDown(), w.restartsFailed(), w.restartsAdmin());
        if (w.restartsBusy() == 0) {
            std::fprintf(stderr, "supervisor_walk: the walk with restarts never restarted a driver with a turn open; try "
                                 "another seed\n");
            return 1;
        }
    }
    if (swaps && w.retiredStale() == 0) {
        std::fprintf(stderr, "supervisor_walk: the walk with swaps never retired a stale driver; try another seed\n");
        return 1;
    }
    if (fault == Fault::Remove && w.removals() == 0) {
        std::fprintf(stderr, "supervisor_walk: the faulty walk never took the AI out; try more steps\n");
        return 1;
    }
    if (fault == Fault::Interrupt && w.marked() == 0) {
        std::fprintf(stderr, "supervisor_walk: the faulty walk never restarted after a stop that cut a turn; try another "
                             "seed\n");
        return 1;
    }
    if (fault == Fault::Recover && w.broken() == 0) {
        std::fprintf(stderr, "supervisor_walk: the faulty walk never broke the session; try another seed\n");
        return 1;
    }
    if (fault == Fault::Continue && w.lost() == 0) {
        std::fprintf(stderr, "supervisor_walk: the faulty walk never restarted with a continuation owed; try another "
                             "seed\n");
        return 1;
    }
    if (fault == Fault::Switch && w.switchesUntold() == 0) {
        std::fprintf(stderr, "supervisor_walk: the faulty walk never switched the account with nothing running; try "
                             "another seed\n");
        return 1;
    }
    if (fault == Fault::Unknown && w.unknowns() == 0) {
        std::fprintf(stderr, "supervisor_walk: the faulty walk never restarted holding no list; try another seed\n");
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> rest;
    Fault fault = Fault::None;
    int faults = 0;
    bool churn = false;
    bool reports = false;
    bool swaps = false;
    bool compactions = false;
    bool restartsAI = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--ais-churn") {
            churn = true;
        } else if (a == "--reports") {
            reports = true;
        } else if (a == "--swaps") {
            swaps = true;
        } else if (a == "--compactions") {
            compactions = true;
        } else if (a == "--restarts") {
            restartsAI = true;
        } else if (a == "--faulty-continue") {
            fault = Fault::Continue;
            ++faults;
        } else if (a == "--faulty-remove") {
            fault = Fault::Remove;
            ++faults;
        } else if (a == "--faulty-unknown") {
            fault = Fault::Unknown;
            ++faults;
        } else if (a == "--faulty-turn") {
            fault = Fault::Turn;
            ++faults;
        } else if (a == "--faulty-resume") {
            fault = Fault::Resume;
            ++faults;
        } else if (a == "--faulty-setting") {
            fault = Fault::Setting;
            ++faults;
        } else if (a == "--faulty-account") {
            fault = Fault::Account;
            ++faults;
        } else if (a == "--faulty-activity") {
            fault = Fault::Activity;
            ++faults;
        } else if (a == "--faulty-limit") {
            fault = Fault::Limit;
            ++faults;
        } else if (a == "--faulty-dir") {
            fault = Fault::Dir;
            ++faults;
        } else if (a == "--faulty-queue") {
            fault = Fault::Queue;
            ++faults;
        } else if (a == "--faulty-interrupt") {
            fault = Fault::Interrupt;
            ++faults;
        } else if (a == "--faulty-recover") {
            fault = Fault::Recover;
            ++faults;
        } else if (a == "--faulty-switch") {
            fault = Fault::Switch;
            ++faults;
        } else {
            rest.push_back(a);
        }
    }
    std::uint64_t seed = 0, steps = 0;
    if (rest.size() != 3 || !parse(rest[0].c_str(), seed) || !parse(rest[1].c_str(), steps) || faults > 1 ||
        ((fault == Fault::Remove || fault == Fault::Unknown) && !churn) || (fault == Fault::Continue && !reports)) {
        std::fprintf(stderr, "usage: supervisor_walk <seed> <steps> [--ais-churn] [--reports] [--swaps] [--compactions] [--restarts] [--faulty-turn | "
                     "--faulty-resume | --faulty-queue | --faulty-setting | --faulty-account | --faulty-activity | "
                     "--faulty-dir | --faulty-limit | --faulty-interrupt | --faulty-recover | --faulty-remove | "
                     "--faulty-unknown (both "
                     "with --ais-churn) | --faulty-continue (with --reports) | --faulty-switch] "
                     "<out.tla>\n");
        return 2;
    }
    return walk(seed, steps, fault, churn, reports, swaps, compactions, restartsAI, rest[2].c_str());
}
