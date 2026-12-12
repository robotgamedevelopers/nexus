// The out-of-credits walk, for OutOfCreditsTrace.tla: the real driver supervisor (src/server/supervisor.h, with
// server/credits.h), what reaches the transcript of its effects (shownInTranscript) and the window's cursor over it
// (sync::withCredits, cursorFrom, cursorLook), driven by a seeded random walk: the person's prompts and stops, turns
// answered, ended in an error or at the account's usage limit with no account to take the work (Drivers then calls
// rotationExhausted), turns the person did not type (a wake, a prompt of the server's: a bus message or a goal
// reminder), turns ended in a rate limit or an overload with or without a wait the provider stated (and what came
// during it kept: a wake the supervisor keeps, a bus message left in its inbox and tried again, sent once the wait
// passes), the reset time the harness gave or the stated wait coming, a switch of the session's account (the person's /account or the
// server's rotation, pinned or automatic: an automatic one stops the work at the limit and holds starting), and the
// server restarting. No real time, no process, no socket: the driver's lines are given to the supervisor as messages,
// both clocks are made up.
//
// And the hub over it (src/sync/hub.h with sync/credit_checks.h), as Drivers and the server wire the two: the check of
// an account's credits at a person's switch (Glenn, 2026-12-01). The session is the hub's, in a MemoryStore; a switch
// is the person's SetAccount (pinned, or the choice of Auto) or the hub's own rotation, and the supervisor is told the
// account as the hub tells the driver layer (Responder::configured). What the supervisor says of a turn's limit and of
// a turn answered reaches the hub as Drivers passes it (Output::limitResetAt, Output::answeredOn), with its activity
// and its credits. The walk plays the server's lookups: each account the hub hands over (takeUsageAsked) is in flight
// until the walk answers it, in any order and however late (Hub::usageLooked: out with or without a reset time,
// available, nothing readable, extra usage, failed), or is answered at once as one that could not start. The person
// asks /usage; time passes to a known reset time and past the reuse time (Hub::creditsTick). The record's bubble and
// look are what the hub sends a window (Hub::state).
//
//   credits_walk <seed> <steps> <out.tla> [--faulty-stack | --faulty-said | --faulty-stays | --faulty-sent |
//                                          --faulty-lost | --faulty-switch | --faulty-grey | --faulty-mail |
//                                          --faulty-stale |
//                                          --faulty-blind | --faulty-reset | --faulty-modelout |
//                                          --faulty-modelkept | --faulty-waitsent | --faulty-forget]
//
// A restart carries an account out of credits with a reset time ahead over to the next server's supervisor, as the
// credits book does (server/credits_book.h, Config::outAtStart); --faulty-forget plants the server before it, which
// kept the credits in memory only, so a restart while held ended the hold (Studio, 2026-12-03).
//
// And the model limit (Glenn, 2026-12-02): Fable's own limit on the Claude account, reported as the driver now reports
// it (a model-limit error, or a usage-limit error while its own reading shows Fable alone used up, which the
// supervisor takes as Fable's), the interrupted work held for a choice of model, the server's switch to Opus
// (Hub::switchModelAfterLimit, as Drivers calls it once the hold is committed; sometimes not called, as with a policy
// that says no), and the person's /model or /effort. --faulty-modelout plants the driver before the fix, which read
// "Switch to another model to continue" as the account's usage limit; --faulty-modelkept a /model that kept the hold.
//
// Writes OutOfCreditsTraceData.tla: one record per step, the state after it. Each --faulty mode plants one of the bugs
// OutOfCredits.tla's witnesses reproduce (a bubble per limit; the limit told in the transcript while out; the bubble
// kept once a turn is answered; a prompt of the server's taken as the person's while held, as the server before the
// hold took a bus message; a limit with no time writing 0 over the known reset time, as Credits::limitReported did,
// planted by adopting the supervisor's snapshot with the time cleared; a switch keeping the old account's credits and
// hold, as Supervisor::setAccount did, planted the same way); the grey pip at rest while out, as the window drew it from
// 2026-12-10 until Glenn's "back to the same red cursor" (2026-12-12; RedWhileOut); a lookup's result given to whatever account the session is on by then (stale); the
// window before the check, which drew no bubble from what was known (blind); the reset times never looked at, so an
// "out" answer and its bubble stay past theirs (reset); a prompt of the server's taken as the person's while only
// a provider's stated wait was ahead (waitsent). TLC rejects each.

#include <algorithm>

#include "accounts/registry.h"
#include "cursor.h"
#include "driver/protocol.h"
#include "server/credits_book.h"
#include "server/supervisor.h"
#include "sync/actions.h"
#include "sync/client.h"
#include "sync/credit_checks.h"
#include "sync/hub.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::driver;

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

// The system clock the walk makes up, in milliseconds since 1970 (Config::wallMs): it moves only when a reset time
// comes.
std::uint64_t gWall = 1796090000ull * 1000;

Config config(const std::string& account, bool automatic, const std::string& model) {
    Config c;
    c.model = model;            // the session's model, as Drivers gives it (setOptions)
    c.name = "ada";
    c.command = {"drv"};
    c.cwd = "/w";
    c.configured = "the walk";
    c.timing = Timing{100, 200, 50, 60};
    c.maxFailedStarts = 3;
    c.maxEntryBytes = 64;
    c.limited = false;
    c.account = account;        // no other account takes the work, so a usage limit is out of credits
    c.autoAccount = automatic;  // automatic: the limit stops the work for the rotation, which finds none
    c.maxRecoveries = 0;        // no recovery of a broken session (Supervisor.tla has them)
    c.wallMs = [] { return gWall; };
    return c;
}

const char* lookName(CursorLook l) {
    switch (l) {
        case CursorLook::Grey: return "grey";
        case CursorLook::Pulse: return "pulse";
        case CursorLook::Red: return "red";
        case CursorLook::Outline: return "outline";
        case CursorLook::None: return "none";
    }
    return "?";
}

std::string flag(bool b) { return b ? "TRUE" : "FALSE"; }

const char* const kAccounts[] = {"first", "second"};

// The driver layer, as the hub tells it: the session's settings as last configured, for the walk to give its supervisor.
struct Layer : sync::Responder {
    std::optional<sync::SessionInfo> told;
    sync::SessionInfo defaults(const std::string& aiName) const override {
        return sync::SessionInfo{aiName, sync::kDefaultHarness, "", "", ""};
    }
    std::vector<sync::SessionChange> send(sync::SessionId, const std::string&) override { return {}; }
    std::vector<sync::SessionChange> queue(sync::SessionId, const std::string&) override { return {}; }
    std::vector<sync::SessionChange> stop(sync::SessionId) override { return {}; }
    void sent(sync::SessionId, bool) override {}
    void configured(sync::SessionId, const sync::SessionInfo& info) override { told = info; }
};

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "credits_walk: %s\n", why.c_str());
    std::exit(1);
}

} // namespace

int main(int argc, char** argv) {
    bool stack = false, said = false, stays = false, sentFault = false, lost = false, switchFault = false, grey = false;
    bool staleFault = false, blind = false, resetFault = false, modelOutFault = false, modelKeptFault = false,
         waitSentFault = false, forgetFault = false, tryingFault = false, mailFault = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-stack") == 0) stack = true;
        else if (std::strcmp(argv[i], "--faulty-said") == 0) said = true;
        else if (std::strcmp(argv[i], "--faulty-stays") == 0) stays = true;
        else if (std::strcmp(argv[i], "--faulty-sent") == 0) sentFault = true;
        else if (std::strcmp(argv[i], "--faulty-lost") == 0) lost = true;
        else if (std::strcmp(argv[i], "--faulty-switch") == 0) switchFault = true;
        else if (std::strcmp(argv[i], "--faulty-grey") == 0) grey = true;
        else if (std::strcmp(argv[i], "--faulty-mail") == 0) mailFault = true;
        else if (std::strcmp(argv[i], "--faulty-stale") == 0) staleFault = true;
        else if (std::strcmp(argv[i], "--faulty-blind") == 0) blind = true;
        else if (std::strcmp(argv[i], "--faulty-reset") == 0) resetFault = true;
        else if (std::strcmp(argv[i], "--faulty-modelout") == 0) modelOutFault = true;
        else if (std::strcmp(argv[i], "--faulty-modelkept") == 0) modelKeptFault = true;
        else if (std::strcmp(argv[i], "--faulty-waitsent") == 0) waitSentFault = true;
        else if (std::strcmp(argv[i], "--faulty-forget") == 0) forgetFault = true;
        else if (std::strcmp(argv[i], "--faulty-trying") == 0) tryingFault = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: credits_walk <seed> <steps> <out.tla> [--faulty-stack | --faulty-said | "
            "--faulty-stays | --faulty-sent | --faulty-lost | --faulty-switch | --faulty-grey | --faulty-mail | --faulty-stale | "
            "--faulty-blind | --faulty-reset | --faulty-modelout | --faulty-modelkept | --faulty-waitsent]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "credits_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    // Separate stream for mid-turn progress (Text/Tool/ChildAgents) so existing seeds and --faulty walks keep their
    // exact event sequences while exercising ProgressWith and mid-turn re-exhaustion.
    Rng progressRng{seed ^ 0x517CC1B727220A95ull};
    // Which of a turn's answers is a nexus tool called from it rather than its text (its own stream, so the walks of
    // the seeds above keep their steps).
    Rng calledRng{seed ^ 0x2545F4914F6CDD1Dull};
    // Another AI's message (Supervisor::bus): its own draws, so the walk's other steps keep theirs.
    Rng mailRng{seed ^ 0x9E3779B97F4A7C15ull};
    Millis now = 1000;
    Output o;
    std::string account = "first";
    bool automatic = false;
    std::string model = "fable";       // the session's model (OutOfCredits' model)
    // The hub, over a store that outlives it: a restart makes it again, knowing nothing of any account's credits.
    sync::MemoryStore store;
    Layer layer;
    std::unique_ptr<sync::Hub> hub;
    sync::SessionId sid = 0;
    const auto makeHub = [&] {
        hub = std::make_unique<sync::Hub>(store, sync::Limits{}, &layer);
        hub->goalsWith([] { return gWall; });
        std::string why;
        if (store.ids().empty()) {
            sync::Action ensure;
            ensure.kind = sync::ActionKind::Ensure;
            ensure.aiName = "ada";
            if (!hub->apply(ensure, &why)) fail("ensure: " + why);
            sync::Action fable;
            fable.kind = sync::ActionKind::SetModel;
            fable.session = store.ids().front();
            fable.text = "fable";
            if (!hub->apply(fable, &why)) fail("the first model: " + why);
        }
        // first is a verified Claude subscription, whose usage is looked up at a switch; second is a Grok one, which
        // has no lookup and shows only what its own turns said.
        accounts::Registry registry;
        registry.accounts.push_back(accounts::Account{"first", "claude"});
        registry.accounts.back().email = "first@example.test";
        registry.accounts.push_back(accounts::Account{"second", "grok"});
        registry.ais = {accounts::AI{"ada", {"first", "second"}, "first"}};
        hub->probeSignInWith([](const accounts::Account&) { return true; });
        hub->useAccounts(registry, nullptr);
        hub->adoptDefaults();
        for (const char* name : kAccounts) hub->reportSignedIn(name, true);
        sid = store.ids().front();
        if (store.find(sid)->info.account != account) fail("the hub's session is on " + store.find(sid)->info.account);
        layer.told.reset();
    };
    makeHub();
    std::optional<Supervisor> sup;
    sup.emplace(config(account, automatic, model), sync::DriverState{}, now, &o);
    // The lookups the walk, as the server, has in flight.
    std::set<std::string> inFlight;
    int asks = 0, refusedStarts = 0, reused = 0, resultsOut = 0, resultsHave = 0, resultsNone = 0, lateResults = 0,
        painted = 0, knownResets = 0, aged = 0, rotations = 0, rotationsRefused = 0, personSwitches = 0, usages = 0,
        keptPastReuse = 0;
    // A fault planted in the real supervisor: its snapshot, changed by plant, adopted in its place.
    const auto adoptChanged = [&](const std::function<void(Supervisor::Snapshot&)>& plant) {
        Supervisor::Snapshot snap = sup->snapshot();
        plant(snap);
        sup.reset();
        sup.emplace(Supervisor::adopt(config(account, automatic, model), std::move(snap)));
    };
    // A model limit's hold as the store has it: the supervisor's durable state committed when it changes, as Drivers
    // commits it, so that the hub reads the hold the supervisor put on (Hub::set, Hub::switchModelAfterLimit).
    const auto commitHold = [&] {
        const sync::StoredSession* stored = store.find(sid);
        if (stored->driver.modelLimitPending == sup->state().modelLimitPending) return;
        if (!store.commit(sid, {sync::SessionChange{nullptr, {}, sup->state()}}, std::string(), 0, nullptr))
            fail("the store did not take the supervisor's state");
    };
    // The times a model limit marked the account out of credits (OutOfCredits' modelOut).
    unsigned modelOut = 0;
    int modelLimits = 0, fableReadings = 0, autoSwitches = 0, modelChoices = 0, effortsHeld = 0, heldRestarts = 0,
        heldStops = 0;
    // The newest reset time the harness gave since the account ran out (Unix seconds, 0: none): OutOfCredits' given.
    std::uint64_t givenAt = 0;

    // What the window shows: the bubbles drawn (one while the server says out, view.cpp), and the transcript entries
    // about credits added while out (each effect shownInTranscript lets through).
    // And the turns the person did not type that opened while held.
    unsigned bubbles = 0, told = 0, sent = 0;
    // And other AIs' messages that reached the account while out against the rule (OutOfCredits.tla mailed).
    unsigned mailed = 0;
    const auto take = [&](const Output& out, bool wasOut) {
        for (const Effect& e : out.effects) {
            const bool aboutCredits = e.problemCode == "usage-limit";
            // --faulty-said: the server before the rotation's notice went to the log, which told every limit.
            if (wasOut && aboutCredits && (said || shownInTranscript(e))) ++told;
            // A rate limit or an overload never shows in the transcript, out or not: the log and the red cursor.
            if (e.problemCode == "rate-limit" && shownInTranscript(e)) ++told;
        }
        // What a turn says of its account's credits, as Drivers passes it to the hub.
        if (out.usageLimit) hub->reportLimit(out.account, out.limitResetAt);
        if (out.answeredOn) hub->reportAnswered(sid, *out.answeredOn);
    };
    // The bubble the hub sends a window: the supervisor's own, or the one drawn from what is known of the account.
    const auto sentCredits = [&] {
        const auto view = hub->state().find(sid);
        return view ? view->credits : sync::Credits{};
    };
    // After each step, as the server's pass does: the supervisor's activity and credits to the hub, and the lookups
    // the hub handed over started, or answered at once as ones that could not start.
    const auto pass = [&] {
        commitHold();
        hub->setActivity(sid, sup->shownActivity(), 0);
        hub->setCredits(sid, sup->credits());
        for (const std::string& name : hub->takeUsageAsked()) {
            ++asks;
            // second has no lookup (Server::usageCommand gives none for Grok): answered at once, as one that could
            // not start is.
            if (name != "first" || rng.below(5) == 0) {
                ++refusedStarts;
                hub->usageLooked(name, std::nullopt);
            } else {
                inFlight.insert(name);
            }
        }
    };
    const auto running = [&] {
        const sync::Activity a = sup->shownActivity();
        return a == sync::Activity::Busy || a == sync::Activity::Working;
    };
    const auto cursorState = [&] {
        const sync::Credits shown = blind ? sup->credits() : sentCredits();
        const sync::Activity a = sup->shownActivity();
        const CursorState base = sync::cursorFrom(sync::LinkPhase::Connected, 0, &a);
        // --faulty-trying: the rule before 2026-12-06, hiding the blue working cursor while an out-of-credits turn tried.
        if (tryingFault && (sup->credits().out || (!blind && hub->creditChecks().shownRaw(sid).has_value())) &&
            (base == CursorState::Busy || base == CursorState::Working)) {
            return CursorState::None;
        }
        return sync::withCredits(base, shown);
    };
    const auto look = [&] {
        // --faulty-blind: the window before the check, which knew only the supervisor's own bubble.
        const sync::Credits shown = blind ? sup->credits() : sentCredits();
        // --faulty-grey: the window of 2026-12-10 to 2026-12-12, the grey pip at rest while out (RedWhileOut).
        if (grey && shown.out && !running()) return std::string("grey");
        return std::string(lookName(cursorLook(cursorState())));
    };
    const auto bubbleShown = [&] {
        if (tryingFault) return sup->credits().out || (!blind && hub->creditChecks().shownRaw(sid).has_value());
        const sync::Credits shown = blind ? sup->credits() : sentCredits();
        return sync::showsOutOfCredits(cursorState(), shown);
    };
    const auto resetName = [&](std::uint64_t at) { return at == 0 ? "none" : at * 1000 > gWall ? "ahead" : "past"; };
    // The account the bubble names, and the one whose limit holds starting: "none", or a name the spec does not know
    // (TLC refuses it) when the code holds one with no credits out.
    const auto outOn = [&] {
        const sync::Credits& c = sup->credits();
        return c.out ? c.account : c.account.empty() ? std::string("none") : "stray " + c.account;
    };
    const auto blockedOn = [&] {
        if (!sup->held()) return std::string("none");
        return sup->credits().out ? sup->credits().account : std::string("stray");
    };
    // What the hub knows, watches, draws and has in flight, and the accounts a /usage waits on (OutOfCredits' known,
    // kreset, fresh, watch, shownOn, flying, asking), as it holds them: nothing here is checked against the time but the names "ahead" and "past".
    const auto hubRecord = [&] {
        const sync::CreditChecks& c = hub->creditChecks();
        const auto verdict = [&](const char* name) {
            switch (c.known(name).verdict) {
                case sync::CreditVerdict::Available: return "have";
                case sync::CreditVerdict::Out: return "out";
                case sync::CreditVerdict::Unknown: break;
            }
            return "unknown";
        };
        const auto kreset = [&](const char* name) {
            const auto k = c.known(name);
            return k.verdict == sync::CreditVerdict::Out ? resetName(k.resetAt) : "none";
        };
        const auto setOf = [&](const std::function<bool(const char*)>& in) {
            std::string out = "{";
            for (const char* name : kAccounts) {
                if (in(name)) out += std::string(out.size() > 1 ? ", " : "") + "\"" + name + "\"";
            }
            return out + "}";
        };
        const std::string watch = c.watching(sid);
        // --faulty-blind: the window before the check drew nothing from what was known.
        const auto shown = blind ? std::nullopt : c.shownRaw(sid);
        std::ostringstream r;
        r << ", known |-> [first |-> \"" << verdict("first") << "\", second |-> \"" << verdict("second")
          << "\"], kreset |-> [first |-> \"" << kreset("first") << "\", second |-> \"" << kreset("second")
          << "\"], fresh |-> " << setOf([&](const char* name) { return c.fresh(name, gWall); })
          << ", watch |-> \"" << (watch.empty() ? "none" : watch) << "\", shownOn |-> \""
          << (shown ? shown->account : "none") << "\", shownReset |-> \"" << (shown ? resetName(shown->resetAt) : "none")
          << "\", flying |-> " << setOf([&](const char* name) { return c.flying().contains(name); })
          << ", asking |-> " << setOf([&](const char* name) { return hub->usageWaiting().contains(name); });
        return r.str();
    };
    // A bus message Drivers refused while held: it stays in its inbox and is tried again (OutOfCredits' due, with a
    // wake the supervisor keeps).
    bool busDue = false;
    const auto record = [&] {
        std::ostringstream r;
        r << "[credits |-> \"" << (sup->credits().out ? "out" : "have") << "\", held |-> " << flag(sup->outHeld())
          << ", open |-> " << flag(running()) << ", errored |-> "
          << flag((sup->turnErrored() && !sup->limitErrored()) || sup->state().modelLimitPending)
          << ", bubbles |-> "
          << bubbles << ", said |-> " << told << ", sent |-> " << sent << ", reset |-> \""
          << resetName(sup->credits().resetAt) << "\", given |-> \"" << resetName(givenAt) << "\", account |-> \""
          << account << "\", outOn |-> \"" << outOn() << "\", blockedOn |-> \"" << blockedOn() << "\", look |-> \""
          << look() << "\", shown |-> " << flag(bubbleShown()) << hubRecord() << ", model |-> \"" << model << "\", pending |-> "
          << flag(sup->state().modelLimitPending) << ", modelOut |-> " << modelOut << ", waits |-> "
          << flag(sup->throttleHeld()) << ", due |-> " << flag(busDue || sup->wakeHeld()) << ", mailed |-> " << mailed
          << ", checked |-> " << flag(sup->mailChecked()) << "]";
        return r.str();
    };
    // The hub told the driver layer the session's account (a person's switch, or the rotation): the supervisor takes
    // it, as Drivers::configured gives it. True when the account changed.
    const auto configure = [&](bool wasOut) {
        if (!layer.told) return false;
        const sync::SessionInfo info = *std::exchange(layer.told, std::nullopt);
        const bool moved = info.account != account;
        const Supervisor::Snapshot before = sup->snapshot();
        account = info.account;
        automatic = info.autoAccount;
        model = info.model;
        // As Drivers::syncSlot gives them: the model and effort, a model choice the hub committed, then the account.
        take(sup->setOptions(info.model, info.effort, now), wasOut);
        sup->acceptModelChoice(store.find(sid)->driver);
        take(sup->setAccount(account, now, automatic), wasOut);
        // --faulty-switch: Supervisor::setAccount before the fix, which kept the old account's credits, the limit's
        // hold on starting and its red.
        if (moved && switchFault)
            adoptChanged([&](Supervisor::Snapshot& s) {
                s.creditsShown = before.creditsShown;
                s.creditsReported = before.creditsReported;
                s.creditsAccount = before.creditsAccount;
                s.held = before.held;
                s.turnErrored = before.turnErrored;
            });
        return moved;
    };
    const auto other = [&] { return account == "first" ? std::string("second") : std::string("first"); };
    // A driver ended quietly (an account changed, a limit stopped the work for the rotation) exits, and one starting
    // says hello: what the server's loop does between the walk's steps.
    const auto settle = [&] {
        for (int i = 0; i < 4; ++i) {
            if (sup->phase() == Phase::Ending) take(sup->exited("exited with status 0", now), sup->credits().out);
            else if (sup->phase() == Phase::Starting) take(sup->message(Hello{1, "h"}, now), sup->credits().out);
            else break;
        }
    };
    const auto idle = [&] {
        const auto& s = sup->state();
        return s.openTurn == 0 && s.waiting.empty() && sup->phase() != Phase::Starting;
    };
    // At rest with no work held by a model limit: a prompt or a switch of account would wait behind the hold.
    const auto free = [&] { return idle() && !sup->state().modelLimitPending; };

    pass();
    std::vector<std::string> trace{record()};
    bool forgotHold = false;    // --faulty-forget: a restart while held, its hold forgotten
    int keptAcross = 0;         // restarts that carried the credits over by the book (Config::outAtStart)
    int limits = 0, outLimits = 0, answers = 0, restarts = 0, heldTries = 0, resets = 0, kept = 0, switches = 0,
        switchesOut = 0, blocked = 0, throttles = 0, waitTries = 0, keptTicks = 0, wakesDelivered = 0, wakesKept = 0,
        busDelivered = 0, midTurnCleared = 0, midTurnRelimited = 0, calledCleared = 0, mailSent = 0, mailChecks = 0,
        mailRefused = 0, mailIntoChecks = 0;
    const bool anyFaultEarly = stack || said || stays || sentFault || lost || switchFault || grey || mailFault || staleFault ||
        blind || resetFault || modelOutFault || modelKeptFault || waitSentFault || forgetFault || tryingFault;
    for (long k = 0; k < steps; ++k) {
        ++now;
        const std::uint64_t open = sup->state().openTurn;
        bool wasOut = sup->credits().out;
        switch (rng.below(21)) {
            case 0: case 1:
                // A prompt to an AI at rest opens a turn: its driver starts and says hello at once.
                if (free()) {
                    take(sup->prompt("p" + std::to_string(k % 10), now), wasOut);
                    settle();
                }
                break;
            case 2:
                if (open != 0) {
                    if ((!anyFaultEarly || stays) &&
                        (progressRng.below(2) == 0 || (wasOut && midTurnCleared == 0))) {
                        const std::size_t how = progressRng.below(3);
                        // A nexus tool called from the open turn (a bus send or query, the ledger, the house), as
                        // Drivers passes it (Supervisor::progressed): no transcript line, and progress all the same,
                        // the only progress an Antigravity turn shows the server (rough edge 21).
                        const bool called = (wasOut && calledCleared == 0) || (how == 0 && calledRng.below(2) == 0);
                        if (called) take(sup->progressed(open, now), wasOut);
                        else if (how == 0) take(sup->message(Text{open, "ok"}, now), wasOut);
                        else if (how == 1) take(sup->message(Tool{open, "Bash", "ls"}, now), wasOut);
                        else take(sup->message(ChildAgents{1, {"worker"}}, now), wasOut);
                        if (wasOut && !sup->credits().out) ++midTurnCleared;
                        if (called && wasOut && !sup->credits().out) ++calledCleared;
                        if (!stays) bubbles = sup->credits().out ? 1 : 0;
                        if (!sup->credits().out) givenAt = 0;
                        pass();
                        trace.push_back(record());
                        if (stays && (bubbles > 0) != sup->credits().out) break;
                        wasOut = sup->credits().out;
                        if (how == 2 && !called) take(sup->message(ChildAgents{0}, now), wasOut);
                    }
                    take(sup->message(Done{open, Outcome::Ok, std::nullopt, std::nullopt}, now), wasOut);
                    ++answers;
                    // --faulty-stays: the window before it kept the bubble once the credits were back.
                    if (!stays) bubbles = sup->credits().out ? 1 : 0;
                }
                break;
            case 3:
                if (open != 0) {
                    take(sup->message(Error{"it broke", "try again", open, ErrorCode::Harness}, now), wasOut);
                    take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                }
                break;
            case 4: case 5:
                if (open != 0) {
                    if (!anyFaultEarly && progressRng.below(4) == 0) {
                        const bool text = progressRng.below(2) == 0;
                        // The first time out: the step is a nexus tool called from the turn (Supervisor::progressed).
                        const bool called = wasOut && calledCleared == 0;
                        if (called) take(sup->progressed(open, now), wasOut);
                        else if (text) take(sup->message(Text{open, "step 1"}, now), wasOut);
                        else take(sup->message(Tool{open, "Bash", "ls"}, now), wasOut);
                        if (wasOut && !sup->credits().out) ++midTurnCleared;
                        if (called && !sup->credits().out) ++calledCleared;
                        bubbles = sup->credits().out ? 1 : 0;
                        if (!sup->credits().out) givenAt = 0;
                        pass();
                        trace.push_back(record());
                        wasOut = sup->credits().out;
                        ++midTurnRelimited;
                    }
                    // The account's usage limit, sometimes with when it resets; no account can take the work, so the
                    // drivers' rotation finds none and says so (Drivers: rotationExhausted).
                    // The reset time, when given, is ahead of the clock or (rarely) already passed.
                    std::optional<std::uint64_t> resetAt;
                    const std::size_t kind = rng.below(4);
                    if (kind < 2) resetAt = gWall / 1000 + 60 + rng.below(4000);
                    else if (kind == 2) resetAt = gWall / 1000 - 1;
                    const bool knew = wasOut && sup->credits().resetAt != 0;
                    take(sup->message(Error{"usage limit reached", "wait", open, ErrorCode::UsageLimit, resetAt}, now),
                         wasOut);
                    // Automatic: the limit stopped the work for the rotation and ended the driver; pinned: the turn
                    // ends.
                    if (sup->phase() == Phase::Ending) take(sup->exited("exited with status 0", now), wasOut);
                    else take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                    take(sup->rotationExhausted(), wasOut);
                    if (resetAt) givenAt = *resetAt;
                    else if (!wasOut) givenAt = 0;
                    // --faulty-lost: Credits::limitReported before the fix, which wrote the report's 0 over the time.
                    if (lost && !resetAt)
                        adoptChanged([](Supervisor::Snapshot& s) { s.creditsShown.resetAt = 0; s.creditsReported = 0; });
                    ++limits;
                    outLimits += wasOut;
                    kept += knew && !resetAt;
                    blocked += sup->held();
                    // --faulty-stack: a bubble per limit, as a transcript entry would stack.
                    bubbles = stack ? bubbles + 1 : (sup->credits().out ? 1 : 0);
                }
                break;
            case 7:
                // Another AI's message (Supervisor::bus, as Drivers passes it): at rest, or into the person's check
                // of an account out of credits. While out it never goes, but as the one check a reset time that came
                // allows (Supervisor::mailMayCheck). --faulty-mail: the server before it (Emma, 2026-12-12), which
                // took the message as the person's.
                // (The other faulty walks keep the steps they had before it: each plants its own bug as it did.)
                if ((!anyFaultEarly || mailFault) && mailRng.below(3) == 0 &&
                    (free() || (open != 0 && sup->credits().out))) {
                    const bool outBefore = sup->credits().out;
                    const bool mayBefore = sup->mailMayCheck();
                    const std::string mail = "Nexus message from bo (id nx-9-0000000000000000000000000000000" +
                        std::to_string(k % 10) + ")\nbo's note";
                    const Output got = !mailFault ? sup->bus(mail, now)
                        : open != 0 ? sup->steer(mail, now, false, true) : sup->prompt(mail, now, true);
                    bool admitted = std::any_of(got.effects.begin(), got.effects.end(),
                        [](const Effect& e) { return e.what == Effect::What::Prompt; });
                    take(got, wasOut);
                    if (admitted && outBefore && !mayBefore) ++mailed;
                    if (admitted && outBefore && mayBefore) ++mailChecks;
                    if (admitted && !outBefore) ++mailSent;
                    if (!admitted) ++mailRefused;
                    if (open != 0 && outBefore) ++mailIntoChecks;
                    settle();
                    break;
                }
                // A turn the person did not type: the harness's wake to an idle driver, or a prompt of the server's
                // that is no AI's message (a goal reminder: Drivers passes person false; another AI's message is
                // Supervisor::bus, walked above, and OutOfCredits.tla's MailTurnWith), or the server's pass sending a wake
                // kept through a stated wait (Supervisor::tick). --faulty-sent: the server before the hold, which took
                // the server's prompt as the person's. --faulty-waitsent: the server before the stated wait was held,
                // which took the server's prompt as the person's while only that wait was ahead.
                if (free()) {
                    const bool heldBefore = sup->creditsHeld();
                    heldTries += heldBefore;
                    waitTries += sup->throttleHeld();
                    const bool asPerson = sentFault || (waitSentFault && sup->throttleHeld() && !sup->outHeld());
                    const std::size_t kind = rng.below(3);
                    if (kind == 0 && sup->wakeHeld()) {
                        take(sup->tick(now), wasOut);
                        ++keptTicks;
                        if (sup->state().openTurn != 0) ++wakesDelivered;
                    } else if (kind == 1 && sup->phase() == Phase::Idle) {
                        const bool keptBefore = sup->wakeHeld();
                        take(sup->message(Wake{"agents finished"}, now), wasOut);
                        wakesKept += !keptBefore && sup->wakeHeld();
                    } else {
                        take(sup->prompt("bus " + std::to_string(k % 10), now, asPerson), wasOut);
                        // Refused while held, the message stays in its inbox; taken, it (or the one kept before it)
                        // went.
                        if (sup->state().openTurn != 0 || !sup->state().waiting.empty()) {
                            busDelivered += busDue && !heldBefore;
                            busDue = false;
                        } else if (heldBefore) {
                            busDue = true;
                        }
                    }
                    settle();
                    if (heldBefore && sup->state().openTurn != 0) ++sent;
                }
                break;
            case 8:
                // The reset time the harness gave, or the provider's stated wait, comes: the sooner of the two ahead.
                if (sup->creditsHeld()) {
                    std::uint64_t at = 0;
                    if (sup->outHeld()) at = sup->credits().resetAt;
                    if (sup->throttleHeld() && (at == 0 || sup->throttledUntil() < at)) at = sup->throttledUntil();
                    gWall = at * 1000;
                    ++resets;
                    // --faulty-reset: the hub that never looked at the reset times.
                    if (!resetFault) hub->creditsTick();
                    // The server's next pass, as its own step: a wake or limit recovery kept through the wait goes now,
                    // or a limit hold on starting lifts.
                    if (!sup->creditsHeld() && sup->state().openTurn == 0 && !sup->state().modelLimitPending &&
                        sup->phase() != Phase::Starting &&
                        (sup->wakeHeld() || sup->limitWake() || sup->held() || !sup->state().waiting.empty())) {
                        pass();
                        trace.push_back(record());
                        const bool keptWake = sup->wakeHeld();
                        take(sup->tick(now), wasOut);
                        ++keptTicks;
                        if (keptWake && !sup->wakeHeld() && sup->state().openTurn != 0) ++wakesDelivered;
                        settle();
                    }
                } else if (sup->state().openTurn == 0 && !sup->state().modelLimitPending &&
                           sup->phase() != Phase::Starting &&
                           (sup->wakeHeld() || sup->limitWake() || sup->held() || !sup->state().waiting.empty())) {
                    const bool keptWake = sup->wakeHeld();
                    take(sup->tick(now), wasOut);
                    ++keptTicks;
                    if (keptWake && !sup->wakeHeld() && sup->state().openTurn != 0) ++wakesDelivered;
                    settle();
                }
                break;
            case 9: case 10: case 11:
                // The session's account changes while nothing runs. The person's switch (/account, the picker: pinned),
                // the person's choice of Auto (the first signed-in account, which may be the one it is on), or the
                // server's rotation of a session in Auto, which never goes to an account known to be out.
                if (free()) {
                    const std::size_t kind = rng.below(6);
                    const bool otherOut = hub->creditChecks().known(other()).verdict == sync::CreditVerdict::Out;
                    const bool freshOut = hub->creditChecks().fresh(other(), gWall) && otherOut;
                    std::string why;
                    if (kind < 2 && automatic) {
                        bool noEligible = false;
                        if (hub->rotate(sid, &why, {}, &noEligible)) ++rotations;
                        else ++rotationsRefused;
                    } else {
                        sync::Action choose;
                        choose.kind = sync::ActionKind::SetAccount;
                        choose.session = sid;
                        choose.text = kind == 2 || kind == 3 ? std::string(sync::kAutoAccountTarget) : other();
                        if (!hub->apply(choose, &why)) fail("the person's switch: " + why);
                        ++personSwitches;
                    }
                    if (configure(wasOut)) {
                        ++switches;
                        switchesOut += wasOut;
                        if (freshOut && hub->creditChecks().shownRaw(sid)) ++reused;
                        // An account with no lookup, out until a reset time ahead, shown past the reuse time.
                        if (!freshOut && otherOut && hub->creditChecks().shownRaw(sid)) ++keptPastReuse;
                    }
                    settle();
                    bubbles = sup->credits().out ? 1 : 0;
                }
                break;
            case 12: case 13:
                // A lookup in flight ends, in any order and however late: out (the short window used up, with a reset
                // time ahead or none), available, nothing readable, extra usage on (nothing claimed), or failed.
                if (!inFlight.empty()) {
                    auto it = inFlight.begin();
                    std::advance(it, static_cast<long>(rng.below(inFlight.size())));
                    const std::string name = *it;
                    inFlight.erase(it);
                    std::optional<sync::UsageReading> reading;
                    const std::size_t kind = rng.below(8);
                    if (kind < 3) reading = sync::UsageReading{40, -1, 100, false, kind == 0 ? 0 : gWall / 1000 + 30 + rng.below(900)};
                    else if (kind < 5) reading = sync::UsageReading{40, 100, 12, false, 0};
                    else if (kind == 5) reading = sync::UsageReading{-1, -1, -1, false, 0};
                    else if (kind == 6) reading = sync::UsageReading{100, -1, 3, true, gWall / 1000 + 500};
                    const bool wasShown = hub->creditChecks().shownRaw(sid).has_value();
                    hub->usageLooked(name, reading);
                    if (!blind && hub->creditChecks().known(name).verdict == sync::CreditVerdict::Available) {
                        const bool keptWake = sup->wakeHeld();
                        take(sup->creditsAvailable(name, now), wasOut);
                        settle();
                        if (keptWake && !sup->wakeHeld() && sup->state().openTurn != 0) ++wakesDelivered;
                        if (!sup->credits().out) {
                            bubbles = 0;
                            givenAt = 0;
                        }
                    }
                    // --faulty-stale: a result kept per session and applied when it lands, to whatever account the
                    // session is on by then.
                    if (staleFault && name != account && kind < 3) hub->reportLimit(account, reading->resetAt);
                    resultsOut += kind < 3;
                    resultsHave += kind >= 3 && kind < 5;
                    resultsNone += kind >= 5;
                    lateResults += name != account;
                    painted += !wasShown && hub->creditChecks().shownRaw(sid).has_value();
                }
                break;
            case 14:
                // The person asks for the account's usage: one lookup, when the rule lets it start.
                if (idle()) {
                    sync::Action ask;
                    ask.kind = sync::ActionKind::Send;
                    ask.session = sid;
                    ask.text = "/usage";
                    std::string why;
                    if (!hub->apply(ask, &why)) fail("/usage: " + why);
                    ++usages;
                }
                break;
            case 15: {
                // Time passes: to the reset time of an account known to be out, or past the reuse time.
                std::uint64_t at = 0;
                for (const char* name : kAccounts) {
                    const auto k = hub->creditChecks().known(name);
                    if (k.verdict == sync::CreditVerdict::Out && k.resetAt * 1000 > gWall && (at == 0 || k.resetAt < at))
                        at = k.resetAt;
                }
                if (at != 0 && rng.below(4) == 0) {
                    gWall = at * 1000;
                    ++knownResets;
                } else {
                    gWall += hub->creditChecks().reuse();
                    ++aged;
                }
                // --faulty-reset: the hub that never looked at the reset times.
                if (!resetFault) hub->creditsTick();
                break;
            }
            case 16: case 17: case 18:
                // Fable's own limit on the Claude account, its other models' credits left (Glenn, 2026-12-02).
                if (open != 0 && model == "fable" && account == "first") {
                    if (modelOutFault) {
                        // The driver before the fix: "You're out of usage credits. Switch to another model to
                        // continue." read as the account's usage limit, with no reading of Fable's window.
                        take(sup->message(Error{"out of usage credits", "wait", open, ErrorCode::UsageLimit}, now),
                             wasOut);
                        if (sup->phase() == Phase::Ending) take(sup->exited("exited with status 0", now), wasOut);
                        else take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                        take(sup->rotationExhausted(), wasOut);
                        if (!wasOut) givenAt = 0;
                        modelOut += sup->credits().out;
                        bubbles = sup->credits().out ? 1 : 0;
                        break;
                    }
                    if (rng.below(2) == 0) {
                        // The driver's own reading: Fable's week used up, the account's week and short window not.
                        take(sup->message(Quota{10080, 40, ""}, now), wasOut);
                        take(sup->message(Quota{300, 10, ""}, now), wasOut);
                        take(sup->message(Quota{10080, 100, "Fable"}, now), wasOut);
                        take(sup->message(Error{"out of usage credits", "switch", open, ErrorCode::UsageLimit}, now),
                             wasOut);
                        ++fableReadings;
                    } else {
                        take(sup->message(Error{"out of usage credits", "switch", open, ErrorCode::ModelLimit}, now),
                             wasOut);
                    }
                    if (sup->phase() == Phase::Ending) take(sup->exited("exited with status 0", now), wasOut);
                    else take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                    if (!sup->state().modelLimitPending) fail("a Fable limit did not hold the work for a model");
                    ++modelLimits;
                    commitHold();
                    // Drivers, once the hold is committed: the policy's switch, or (as with a policy that says no)
                    // none, and the choice stays the person's.
                    if (rng.below(3) != 0) {
                        // The hold is a state of its own (OutOfCredits' ModelLimit), then the server's switch
                        // (AutoSwitch) is the next step.
                        pass();
                        trace.push_back(record());
                        if (hub->switchModelAfterLimit(sid).empty()) fail("the server did not switch to Opus");
                        ++autoSwitches;
                        configure(wasOut);
                        settle();
                    }
                }
                break;
            case 20:
                if (open != 0) {
                    // A rate limit or an overload, after the harness's own retries: sometimes with a wait the
                    // provider stated, ahead of the clock or (rarely) already passed. Nothing is retried for it.
                    std::optional<std::uint64_t> wait;
                    const std::size_t kind = rng.below(4);
                    if (kind < 2) wait = gWall / 1000 + 30 + rng.below(300);
                    else if (kind == 2) wait = gWall / 1000 - 1;
                    take(sup->message(Error{"too many requests", "wait", open, ErrorCode::RateLimit, wait}, now),
                         wasOut);
                    take(sup->message(Done{open, Outcome::Error, std::nullopt, std::nullopt}, now), wasOut);
                    ++throttles;
                    // What comes during the wait, as its own step: the harness's wake, which the supervisor keeps.
                    if (sup->throttleHeld() && !sup->outHeld() && sup->phase() == Phase::Idle && free() &&
                        rng.below(2) == 0) {
                        pass();
                        trace.push_back(record());
                        ++waitTries;
                        take(sup->message(Wake{"agents finished"}, now), wasOut);
                        wakesKept += sup->wakeHeld();
                    }
                }
                break;
            case 19:
                // The person's /model to the other model, or /effort alone, while nothing runs.
                if (idle()) {
                    const bool heldBefore = sup->state().modelLimitPending;
                    std::string why;
                    if (rng.below(4) == 0) {
                        sync::Action effort;
                        effort.kind = sync::ActionKind::SetEffort;
                        effort.session = sid;
                        effort.text = rng.below(2) == 0 ? "high" : "medium";
                        if (!hub->apply(effort, &why) && why.find("not changed") == std::string::npos)
                            fail("/effort: " + why);
                        configure(wasOut);
                        effortsHeld += heldBefore && sup->state().modelLimitPending;
                        if (heldBefore && !sup->state().modelLimitPending) fail("/effort ended a model limit's hold");
                    } else if (modelKeptFault && heldBefore) {
                        // The server before the fix kept the hold: the model changed under it.
                        sync::SessionInfo info = store.find(sid)->info;
                        info.model = model == "fable" ? "opus" : "fable";
                        if (!store.commit(sid, {sync::infoChange(info)}, std::string(), 0, nullptr))
                            fail("the store did not take the model");
                        model = info.model;
                        take(sup->setOptions(info.model, info.effort, now), wasOut);
                    } else {
                        sync::Action pick;
                        pick.kind = sync::ActionKind::SetModel;
                        pick.session = sid;
                        pick.text = model == "fable" ? "opus" : "fable";
                        if (!hub->apply(pick, &why)) fail("/model: " + why);
                        configure(wasOut);
                        modelChoices += heldBefore;
                    }
                    settle();
                }
                break;
            default:
                if (open != 0) {
                    take(sup->stop(now), wasOut);
                    take(sup->message(Done{open, Outcome::Stopped, std::nullopt, std::nullopt}, now), wasOut);
                } else if (idle() && sup->state().modelLimitPending && rng.below(3) == 0) {
                    // The person stops the work a model limit holds.
                    take(sup->stop(now), wasOut);
                    ++heldStops;
                } else if (idle() && rng.below(3) == 0 && !(sup->limitWake() && !sup->outHeld())) {
                    heldRestarts += sup->state().modelLimitPending;
                    const sync::DriverState durable = sup->state();
                    // The credits book as Drivers keeps it (server/credits_book.h): out with a reset time puts the
                    // account in, and the next server's supervisor takes it at its start (Config::outAtStart).
                    // --faulty-forget: the server before it, which kept the credits in memory only.
                    CreditsBook book;
                    const sync::Credits was = sup->credits();
                    if (was.out && was.resetAt != 0) book.out(was.account, was.resetAt);
                    Config next = config(account, automatic, model);
                    if (const std::uint64_t until = book.until(account, gWall / 1000); until != 0 && !forgetFault) {
                        next.outAtStart = sync::Credits{true, until, account};
                        ++keptAcross;
                    }
                    forgotHold = forgotHold || (forgetFault && sup->creditsHeld() && sup->credits().out);
                    sup.reset();
                    makeHub();
                    inFlight.clear();
                    sup.emplace(next, durable, now, &o);
                    settle();
                    bubbles = sup->credits().out ? 1 : 0;
                    ++restarts;
                }
                break;
        }
        if (!sup->credits().out) givenAt = 0;     // the credits back, a restart or a switch: no time given since
        pass();
        trace.push_back(record());
        // A faulty walk stops once its bug shows: the counters stay within the spec's small bounds.
        const bool faulty = stack || said || stays || sentFault || lost || switchFault || waitSentFault;
        if (forgotHold) break;
        if (modelOutFault && modelOut > 0) break;
        if (modelKeptFault && sup->state().modelLimitPending && model != "fable") break;
        if (faulty && (bubbles > 1 || told > 0 || sent > 0 || (bubbles > 0) != sup->credits().out ||
                       (sup->credits().out && (resetName(sup->credits().resetAt) != std::string(resetName(givenAt)) ||
                                               sup->credits().account != account)))) break;
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "credits_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE OutOfCreditsTraceData ----\n";
    out << "\\* Written by tests/server/credits_walk: seed " << seed << ", " << steps << " steps"
        << (stack ? ", faulty-stack" : "") << (said ? ", faulty-said" : "") << (stays ? ", faulty-stays" : "")
        << (sentFault ? ", faulty-sent" : "") << (lost ? ", faulty-lost" : "")
        << (switchFault ? ", faulty-switch" : "") << (staleFault ? ", faulty-stale" : "")
        << (blind ? ", faulty-blind" : "") << (resetFault ? ", faulty-reset" : "")
        << (modelOutFault ? ", faulty-modelout" : "") << (modelKeptFault ? ", faulty-modelkept" : "")
        << (waitSentFault ? ", faulty-waitsent" : "") << (tryingFault ? ", faulty-trying" : "") << ".\n";
    out << "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("credits_walk: %zu records, %d limits (%d while out, %d keeping a known time with none given), %d "
        "answered, %d restarts, %d server turns held, %d resets, %d switches (%d while out), %d limits holding "
        "starting\n", trace.size(), limits, outLimits, kept, answers, restarts, heldTries, resets, switches, switchesOut,
        blocked);
    std::printf("credits_walk: the check at a switch: %d person's switches (%d drawing the bubble at once from a fresh "
        "answer), %d rotations (%d refused), %d lookups asked for (%d that could not start), results: %d out, %d "
        "available, %d claiming nothing; %d for an account the session had left; %d drew the bubble; %d /usage; %d "
        "known reset times arrived, %d times the reuse time passed; %d switches to an account with no lookup drew "
        "its bubble past the reuse time\n", personSwitches, reused, rotations,
        rotationsRefused, asks, refusedStarts, resultsOut, resultsHave, resultsNone, lateResults, painted, usages,
        knownResets, aged, keptPastReuse);
    std::printf("credits_walk: the model limit: %d Fable limits (%d by the driver's own reading), %d switched to Opus "
        "by the server, %d by the person's /model, %d efforts that kept the hold, %d restarts and %d stops while held\n",
        modelLimits, fableReadings, autoSwitches, modelChoices, effortsHeld, heldRestarts, heldStops);
    const bool anyFault = stack || said || stays || sentFault || lost || switchFault || grey || mailFault || staleFault || blind ||
        resetFault || modelOutFault || modelKeptFault || waitSentFault || forgetFault || tryingFault;
    std::printf("credits_walk: other AIs' messages: %d sent with credits, %d the check a reset time allowed, %d refused "
        "while out, %d tried during the person's check\n", mailSent, mailChecks, mailRefused, mailIntoChecks);
    std::printf("credits_walk: the stated wait: %d throttles, %d server turns tried while a stated wait was ahead, %d "
        "wakes kept, %d sent after it by the server's pass (%d passes with one kept), %d bus messages sent after it\n",
        throttles, waitTries, wakesKept, wakesDelivered, keptTicks, busDelivered);
    if (!anyFault && steps >= 500 && mailSent == 0) {
        std::fprintf(stderr, "credits_walk: the walk reached too little of other AIs' messages\n");
        return 1;
    }
    if (!anyFault && steps >= 500 && (throttles == 0 || waitTries == 0 || wakesKept == 0 || wakesDelivered == 0 ||
            busDelivered == 0)) {
        std::fprintf(stderr, "credits_walk: the walk reached too little of the stated wait\n");
        return 1;
    }
    if (!anyFault && steps >= 500 && (modelLimits == 0 || fableReadings == 0 || autoSwitches == 0 ||
            modelChoices == 0 || heldStops == 0)) {
        std::fprintf(stderr, "credits_walk: the walk reached too little of the model limit\n");
        return 1;
    }
    if (!(stack || said || stays || sentFault || lost || switchFault || grey || mailFault || staleFault || blind || resetFault ||
          modelOutFault || modelKeptFault || waitSentFault || forgetFault || tryingFault) &&
            steps >= 500 && (reused == 0 || rotations == 0 || rotationsRefused == 0 || asks == 0 || refusedStarts == 0 ||
            resultsOut == 0 || resultsHave == 0 || resultsNone == 0 || lateResults == 0 || painted == 0 || usages == 0 ||
            knownResets == 0 || aged == 0 || keptPastReuse == 0)) {
        std::fprintf(stderr, "credits_walk: the walk reached too little of the check at a switch\n");
        return 1;
    }
    if (!anyFault && steps >= 500 && (midTurnCleared == 0 || midTurnRelimited == 0 || calledCleared == 0)) {
        std::fprintf(stderr, "credits_walk: the walk reached too little mid-turn progress (cleared %d, relimited %d, by "
            "a nexus tool call %d)\n", midTurnCleared, midTurnRelimited, calledCleared);
        return 1;
    }
    // A walk that never runs out, checks while out, comes back, restarts, holds a turn of the server's or sees a reset
    // time come checks too little: say so loudly.
    if (!(stack || said || stays || sentFault || lost || switchFault || modelOutFault || modelKeptFault || waitSentFault ||
          forgetFault || mailFault) &&
            steps >= 500 && (limits == 0 ||
            outLimits == 0 || answers == 0 || restarts == 0 || heldTries == 0 || resets == 0 || kept == 0 ||
            switchesOut == 0 || blocked == 0 || keptAcross == 0)) {
        std::fprintf(stderr, "credits_walk: the walk reached too little (limits %d, while out %d, kept %d, answered "
            "%d, restarts %d, held %d, resets %d, switches while out %d, holding starting %d, held across a restart "
            "%d)\n", limits, outLimits, kept, answers, restarts, heldTries, resets, switchesOut, blocked, keptAcross);
        return 1;
    }
    return 0;
}
