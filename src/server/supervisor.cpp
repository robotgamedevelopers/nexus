#include "server/supervisor.h"
#include "server/driver_messages.h"
#include "sync/bus_peer.h"
#include "sync/stop_rule.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <type_traits>
#include <utility>
#include <variant>

namespace nexus::server {

namespace {

using namespace nexus::driver;

std::string_view expectedEmail(const std::vector<std::string>& command) {
    const auto flag = std::find(command.begin(), command.end(), "--account-email");
    return flag != command.end() && std::next(flag) != command.end() ? std::string_view(*std::next(flag)) : std::string_view();
}

// The kind a message has on the line.
std::string kindOf(const DriverMessage& message) {
    return std::visit([](const auto& m) -> std::string {
        using M = std::decay_t<decltype(m)>;
        if constexpr (std::is_same_v<M, Hello>) {
            return "hello";
        } else if constexpr (std::is_same_v<M, Credential>) {
            return "credential";
        } else if constexpr (std::is_same_v<M, Session>) {
            return "session";
        } else if constexpr (std::is_same_v<M, Text>) {
            return "text";
        } else if constexpr (std::is_same_v<M, TextEnd>) {
            return "text-end";
        } else if constexpr (std::is_same_v<M, Quota>) {
            return "quota";
        } else if constexpr (std::is_same_v<M, SessionUsage>) {
            return "session-usage";
        } else if constexpr (std::is_same_v<M, ChildAgents>) {
            return "child-agents";
        } else if constexpr (std::is_same_v<M, Tool>) {
            return "tool";
        } else if constexpr (std::is_same_v<M, Done>) {
            return "done";
        } else if constexpr (std::is_same_v<M, Error>) {
            return "error";
        } else if constexpr (std::is_same_v<M, BusQuery>) {
            return "bus-query";
        } else if constexpr (std::is_same_v<M, LedgerQuery>) {
            return "ledger";
        } else if constexpr (std::is_same_v<M, BusSend>) {
            return "bus-send";
        } else if constexpr (std::is_same_v<M, House>) {
            return "house";
        } else if constexpr (std::is_same_v<M, BskyCall>) {
            return "bsky";
        } else if constexpr (std::is_same_v<M, AskSecret>) {
            return "ask-secret";
        } else if constexpr (std::is_same_v<M, Queue>) {
            return "queue";
        } else if constexpr (std::is_same_v<M, Settled>) {
            return "settled";
        } else if constexpr (std::is_same_v<M, Wake>) {
            return "wake";
        } else if constexpr (std::is_same_v<M, Busy>) {
            return "busy";
        } else if constexpr (std::is_same_v<M, GoalReport>) {
            return "goal";
        } else if constexpr (std::is_same_v<M, Compaction>) {
            return "compaction";
        } else if constexpr (std::is_same_v<M, SessionName>) {
            return "name";
        } else if constexpr (std::is_same_v<M, MailCall>) {
            return "mail";
        } else {
            return m.kind;
        }
    }, message);
}

// The turn a message of a turn names.
std::uint64_t turnOf(const DriverMessage& message) {
    return std::visit([](const auto& m) -> std::uint64_t {
        using M = std::decay_t<decltype(m)>;
        if constexpr (std::is_same_v<M, Text> || std::is_same_v<M, TextEnd> || std::is_same_v<M, Tool> ||
                      std::is_same_v<M, Done> || std::is_same_v<M, Queue> || std::is_same_v<M, Settled>) {
            return m.turn;
        } else {
            return 0;
    }
    }, message);
}

// The longest start of `text` at most `max` bytes that ends between two characters (a whole one when the first is
// longer than `max`, which a limit of a few bytes would need).
std::size_t cutAt(const std::string& text, std::size_t max) {
    if (text.size() <= max) {
        return text.size();
    }
    std::size_t cut = max;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    if (cut > 0) {
        return cut;
    }
    cut = 1;
    while (cut < text.size() && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
        ++cut;
    }
    return cut;
}

std::string secondsText(Millis ms) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%g s", static_cast<double>(ms) / 1000.0);
    return buffer;
}

// A sentence, ended by one full stop.
std::string sentence(std::string s) {
    while (!s.empty() && (s.back() == '.' || s.back() == ' ')) {
        s.pop_back();
    }
    return s + ".";
}

bool names(const Hello& hello, std::string_view feature) {
    return std::find(hello.features.begin(), hello.features.end(), feature) != hello.features.end();
}

std::string plural(std::size_t n, const char* one, const char* many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

std::string quoted(const std::vector<std::string>& command) {
    return command.empty() ? std::string("(no program)") : "`" + command.front() + "`";
}

// Whether a usage limit reported on a driver told `model` (empty: the harness's default) is Fable's alone, by the
// windows that driver read out: Fable's weekly window used up, the account's weekly window read and not, and its short
// window not used up. A driver told another model by name hit no Fable limit.
bool fableOnlyLimit(const std::map<std::pair<unsigned, std::string>, unsigned>& quota, const std::string& model) {
    std::string lower = model;
    for (char& c : lower) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (!lower.empty() && lower.find("fable") == std::string::npos) return false;
    const auto used = [&](unsigned minutes, const char* name) -> std::optional<unsigned> {
        const auto it = quota.find({minutes, name});
        return it == quota.end() ? std::nullopt : std::optional<unsigned>(it->second);
    };
    const auto fable = used(10080, "Fable"), weekly = used(10080, ""), shortWindow = used(300, "");
    return fable && *fable >= 100 && weekly && *weekly < 100 && (!shortWindow || *shortWindow < 100);
}

} // namespace

EntryKind entryKind(Effect::What what) {
    switch (what) {
        case Effect::What::Prompt: return EntryKind::Person;
        case Effect::What::Reply: return EntryKind::AI;
        case Effect::What::Tool: return EntryKind::Tool;
        case Effect::What::Error:
        case Effect::What::Stopped:
        case Effect::What::Cut:
        case Effect::What::Compacted:
        case Effect::What::Notice: return EntryKind::Notice;
    }
    return EntryKind::Notice;
}

Supervisor::Supervisor(Config config, sync::DriverState state, Millis now, Output* out, std::vector<std::string> queue)
    : config_(std::move(config)), state_(std::move(state)), queue_(std::move(queue)), lastNow_(now) {
    const bool interrupted = state_.working || state_.openTurn != 0;
    if (state_.openTurn != 0) {
        effect(Effect::What::Cut, "The reply was cut short: nexus-server restarted while " + config_.name +
            " was answering. Whether " + config_.name + " got the prompt is unknown; send it again if you still want "
            "an answer.", state_.openTurn);
        state_.openTurn = 0;
        clearContinuation();     // the interrupted send may already have run in its provider
        out_.durable = true;
    }
    // Working when the server stopped: the AI is told to go on, as a system prompt, before anything else that waits.
    // A continuation still owed goes on by itself, and is the AI's next send already; so does the prompt a recovery
    // put first just before the stop: one is enough (Supervisor.tla Resumed, OneResumeAtATime).
    const bool told = !state_.waiting.empty() && isServerPrompt(state_.waiting.front());
    if (interrupted && state_.continuationPrompt.empty() && !told) {
        putFirst(kInterruptedPrompt);
    }
    if (state_.working) {
        state_.working = false;     // in this step, with the prompt: never told twice for one stop
        out_.durable = true;
    }
    // A driver this session had that no server saw end (the server ended without ending it: a crash, a kill, a power
    // loss, a failed swap): what it ran is unknown, and said so, never guessed (docs/coming-back.md).
    // A notice of ended work written to a driver that never confirmed it: sent again, labelled possibly repeated.
    if (state_.endedWorkTurn != 0) resendEndedWork(1);
    if (state_.driverLive) {
        state_.driverLive = false;
        noteEndedWork({"your previous driver, and the background programs and sub-agents it ran: unknown. nexus did not "
                       "see that driver end (the server ended without ending it: a crash, a kill, a power loss or a "
                       "failed swap), so it cannot say whether any of it still runs, or how it ended; check before "
                       "starting anything again"});
    }
    // Out of credits before the restart (Config::outAtStart): out now, before anything starts, so that nothing but the
    // person's own prompt goes to the account until its reset time. The start is held as after the limit itself
    // (rotationExhausted): work the server owes (the prompt that tells the AI to go on) waits, and the person's prompt,
    // a sign-in or a switch of account lifts it, as do the credits' reset (the next message then goes: prompt).
    if (config_.outAtStart.out && !config_.outAtStart.account.empty() && config_.outAtStart.account == config_.account) {
        credits_.limitReported(config_.outAtStart.resetAt, config_.outAtStart.account);
        credits_.exhausted();
        if (outHeld()) {
            held_ = true;
            creditsHold_ = true;
            if ((interrupted || deliverable()) && credits_.shown().resetAt > lastWokeResetAt_) {
                limitWake_ = true;
                out_.durable = true;
            }
        }
    }
    advance(now);
    *out = finish();
}

Supervisor::Snapshot Supervisor::snapshot() const {
    // A driver alive is not carried as a mark: the adopting image takes it from the phase (adopt).
    sync::DriverState state = state_;
    state.driverLive = false;
    return Snapshot{std::move(state), queue_, phase_, stage_, deadline_, openPrompt_, gathered_, childAgents_, harnessBusy_,
        wakeNext_, joinNext_, finished_, failed_, held_, noCredential_, turnErrored_, crashed_, down_, lastFailure_,
        lastCause_, lastFix_, limitRefusal_, driverEmail_, driverAccount_, driverCwd_, driverLimited_, driverReads_,
        driverKeepsOut_, driverModel_, driverEffort_, driverAdmin_, retiring_, driverSteers_, driverFollowsUp_,
        driverSettles_,
        nextWritten_, written_, reported_, everReported_, settled_, credits_.shown(), credits_.reported(), credits_.reportedAccount(), turnErrorRecovers_, recoveries_, forgetAt_,
        owed_, owedWork_, recoverAt_, continuing_, signInHeld_, signInAccount_,
        creditsHold_, limitWake_, limitInterrupted_, turnAnswered_, lastWokeResetAt_, lastNow_};
}

Supervisor Supervisor::adopt(Config config, Snapshot s) {
    Supervisor sup;
    sup.config_ = std::move(config);
    sup.state_ = std::move(s.state);
    sup.queue_ = std::move(s.queue);
    sup.phase_ = s.phase;
    // A driver adopted alive is one nexus has not seen end (the swap record carries no mark: it is the phase).
    sup.state_.driverLive = s.phase != Phase::None;
    sup.stage_ = s.stage;
    sup.deadline_ = s.deadline;
    sup.openPrompt_ = std::move(s.openPrompt);
    sup.gathered_ = std::move(s.gathered);
    sup.childAgents_ = s.childAgents;
    sup.harnessBusy_ = s.harnessBusy;
    sup.wakeNext_ = s.wakeNext;
    sup.joinNext_ = std::move(s.joinNext);
    sup.finished_ = s.finished;
    sup.failed_ = s.failed;
    sup.held_ = s.held;
    sup.noCredential_ = s.noCredential;
    sup.turnErrored_ = s.turnErrored;
    sup.crashed_ = s.crashed;
    sup.down_ = s.down;
    sup.lastFailure_ = std::move(s.lastFailure);
    sup.lastCause_ = std::move(s.lastCause);
    sup.lastFix_ = std::move(s.lastFix);
    sup.limitRefusal_ = std::move(s.limitRefusal);
    sup.driverEmail_ = std::move(s.driverEmail);
    sup.driverAccount_ = std::move(s.driverAccount);
    sup.driverCwd_ = std::move(s.driverCwd);
    sup.driverLimited_ = s.driverLimited;
    sup.driverReads_ = std::move(s.driverReads);
    sup.driverKeepsOut_ = std::move(s.driverKeepsOut);
    sup.driverModel_ = std::move(s.driverModel);
    sup.driverEffort_ = std::move(s.driverEffort);
    sup.driverAdmin_ = s.driverAdmin;
    sup.retiring_ = s.retiring;
    sup.driverSteers_ = s.driverSteers;
    sup.driverFollowsUp_ = s.driverFollowsUp;
    sup.driverSettles_ = s.driverSettles;
    sup.nextWritten_ = s.nextWritten;
    sup.written_ = std::move(s.written);
    sup.reported_ = std::move(s.reported);
    sup.everReported_ = std::move(s.everReported);
    sup.settled_ = s.settled;
    // The swap record carries no account for the credits (Snapshot::creditsAccount): while out it is the session's.
    if (s.creditsShown.out && s.creditsShown.account.empty()) s.creditsShown.account = sup.config_.account;
    if (s.creditsReported != 0 && s.creditsAccount.empty()) s.creditsAccount = sup.config_.account;
    sup.credits_.restore(s.creditsShown, s.creditsReported, std::move(s.creditsAccount));
    // An idle session whose snapshot carried no Out of credits (for example when another session on the same account
    // wrote the credits book, or only the hub's usage check held it before the swap) takes the book's entry now.
    if (!sup.credits_.out() && (sup.phase_ == Phase::None || sup.phase_ == Phase::Idle) &&
        sup.state_.openTurn == 0 && sup.childAgents_ == 0 && !sup.harnessBusy_ &&
        sup.config_.outAtStart.out && !sup.config_.outAtStart.account.empty() &&
        sup.config_.outAtStart.account == sup.config_.account) {
        sup.credits_.limitReported(sup.config_.outAtStart.resetAt, sup.config_.outAtStart.account);
        sup.credits_.exhausted();
        if (sup.outHeld() && !sup.held_) {
            sup.held_ = true;
            sup.creditsHold_ = true;
        }
    }
    // Not in the snapshot: out of credits, the error the turn ended in was the limit's (shownActivity).
    sup.limitErrored_ = sup.turnErrored_ && sup.credits_.out();
    sup.turnErrorRecovers_ = s.turnErrorRecovers;
    sup.recoveries_ = s.recoveries;
    sup.forgetAt_ = s.forgetAt;
    sup.owed_ = s.owed;
    sup.owedWork_ = s.owedWork;
    sup.recoverAt_ = s.recoverAt;
    sup.continuing_ = s.continuing;
    sup.signInHeld_ = s.signInHeld;
    sup.signInAccount_ = std::move(s.signInAccount);
    sup.creditsHold_ = s.creditsHold;
    sup.limitWake_ = s.limitWake;
    sup.limitInterrupted_ = s.limitInterrupted;
    sup.turnAnswered_ = s.turnAnswered;
    sup.lastWokeResetAt_ = s.lastWokeResetAt;
    sup.lastNow_ = s.lastNow;
    return sup;
}

Output Supervisor::adopted(Millis now) {
    lastNow_ = now;
    if (phase_ != Phase::Working || (config_.present && !weaker())) {
        return Output{};
    }
    if (!config_.present) {
        stopOpen(now);
    } else {
        stopWeaker(now);
    }
    return finish();
}

bool Supervisor::staleQuiet() const {
    return staleBuild_ && staleReportsWork_ && !staleHeld_ && phase_ == Phase::Idle && state_.openTurn == 0 &&
        state_.waiting.empty() && state_.continuationPrompt.empty() && childAgents_ == 0 && !harnessBusy_ && !down_;
}

std::string Supervisor::staleKept() const {
    if (!staleBuild_ || staleQuiet()) return {};
    if (!staleReportsWork_) return "its harness runs work between turns its driver does not report";
    if (staleHeld_) return "its AI says retire_at_idle false in ais.json";
    if (down_) return "it is shown down";
    if (state_.openTurn != 0) return "a turn is open";
    if (phase_ == Phase::Starting) return "it is starting";
    if (phase_ == Phase::Working) return "it is working";
    if (phase_ == Phase::Stopping) return "it is stopping";
    if (phase_ == Phase::Ending) return "it is ending";
    if (!state_.waiting.empty()) return "prompts wait for it";
    if (!state_.continuationPrompt.empty()) return "a continuation is owed";
    if (childAgents_ != 0) return std::to_string(childAgents_) + " child agents or background programs run";
    return "its harness works with no turn open (busy)";
}

// The stale driver at an idle point, ended quietly (Supervisor.tla RetireStale): what follows every step goes on, so a
// prompt queued is taken now and starts the driver of this build once the stale one has exited.
Output Supervisor::retireStale(Millis now) {
    lastNow_ = now;
    if (!staleQuiet()) {
        return finish();
    }
    retiring_ = true;
    ending_ = "retired at idle for a new build";
    out_.staleRetired = true;
    endQuietly(now);
    advance(now);
    return finish();
}

Output Supervisor::configure(std::vector<std::string> command, std::string cwd, std::string configured, Millis now) {
    lastNow_ = now;
    config_.command = std::move(command);
    config_.cwd = std::move(cwd);
    config_.configured = std::move(configured);
    advance(now);
    return finish();
}

Output Supervisor::setPlace(std::string cwd, bool here, Millis now) {
    lastNow_ = now;
    config_.cwd = std::move(cwd);
    config_.here = here;
    advance(now);
    return finish();
}

// Tightened under an open turn on a driver started unlimited: that turn is stopped now, through the person's stop
// (Stop, then the stop deadline and the kill), so no driver runs with a weaker limit than its AI's for longer than
// the stop takes; once it is done the driver is ended (retire) and the next starts limited. Loosened: the open turn
// finishes as it started. Models: models/Supervisor.tla SetLimit, NeverWeaker.
Output Supervisor::setLimited(bool limited, Millis now) {
    lastNow_ = now;
    config_.limited = limited;
    stopWeaker(now);
    advance(now);
    return finish();
}

// The AI taken out: an open turn gets the person's stop (its done, or the stop's deadline, ends it; Advance then ends
// the driver, as Retire ends any driver while the AI is out); a driver still starting has no turn open, and is
// ended at once, never counted as a failed start. Put back: what waits goes on.
Output Supervisor::setPresent(bool present, Millis now) {
    lastNow_ = now;
    if (present == config_.present) {
        return finish();
    }
    config_.present = present;
    if (!present && phase_ == Phase::Working) {
        stopOpen(now);
    } else if (!present && phase_ == Phase::Starting) {
        retiring_ = true;
        ending_ = "its AI was taken out of ais.json";
        endQuietly(now);
    }
    advance(now);
    return finish();
}

// More kept out is a tightening, as setLimited(true) is; fewer, a loosening. Each limited start passes them all.
Output Supervisor::setKeepsOut(std::vector<std::string> keepsOut, Millis now) {
    lastNow_ = now;
    config_.keepsOut = std::move(keepsOut);
    stopWeaker(now);
    advance(now);
    return finish();
}

// Fewer old homes read is a tightening (the AI moved out, or the person took one away); more, a loosening.
Output Supervisor::setReads(std::vector<std::string> reads, Millis now) {
    lastNow_ = now;
    config_.reads = std::move(reads);
    stopWeaker(now);
    advance(now);
    return finish();
}

// The alive driver keeps less out than the session's limit says: started unlimited while the session is limited, or
// limited without one of the directories the session's limit keeps out.
bool Supervisor::weaker() const {
    if (driverAdmin_ && !config_.admin) {
        return true;
    }
    if (!config_.limited) {
        return false;
    }
    if (!driverLimited_) {
        return true;
    }
    // A read granted at its start that the session's limit no longer grants (models/OneHome.tla NeverWider).
    if (std::any_of(driverReads_.begin(), driverReads_.end(), [this](const std::string& d) {
            return std::find(config_.reads.begin(), config_.reads.end(), d) == config_.reads.end();
        })) {
        return true;
    }
    return std::any_of(config_.keepsOut.begin(), config_.keepsOut.end(), [this](const std::string& d) {
        return std::find(driverKeepsOut_.begin(), driverKeepsOut_.end(), d) == driverKeepsOut_.end();
    });
}

// A turn open on a driver weaker than the session's limit is stopped now, as the person's stop does: the one change
// that cannot wait for the turn's end, since the turn would run on with less kept out than its AI's limit. The stop is
// the server's, not the person's, so the AI is told to go on (Glenn, 2026-11-30: "We aim not to interrupt AIs, and
// when we do, ask them to please continue."): kInterruptedPrompt first among the waiting prompts, in this step, so
// that whatever ends the turn (its done, the stop's deadline, the driver's exit, a restart) the next driver, started
// under the session's limit, is sent it as its first turn (ResumeInterrupted.tla ServerStopResumed; Supervisor.tla
// LimitSet). The person's stop before that turn is done takes it back (stop).
void Supervisor::stopWeaker(Millis now) {
    if (phase_ == Phase::Working && weaker()) {
        const bool readDropped = driverLimited_ && config_.limited &&
            std::any_of(driverReads_.begin(), driverReads_.end(), [this](const std::string& d) {
                return std::find(config_.reads.begin(), config_.reads.end(), d) == config_.reads.end();
            }) && std::all_of(config_.keepsOut.begin(), config_.keepsOut.end(), [this](const std::string& d) {
                return std::find(driverKeepsOut_.begin(), driverKeepsOut_.end(), d) != driverKeepsOut_.end();
            });
        effect(Effect::What::Notice, readDropped
            ? config_.name + " no longer reads one of its old homes (old_homes), so the turn that was running with it "
              "readable was stopped; it goes on without it."
            : driverAdmin_ && !config_.admin
            ? config_.name + " is no longer admin in ais.json, so the turn that was running with no sandbox was "
              "stopped; it goes on sandboxed."
            : driverLimited_
            ? config_.name + " is now kept out of more directories (limit_keeps_out), so the turn that was running "
              "without them kept out was stopped; it goes on keeping them out."
            : config_.name + " is now limited to its directory, so the turn that was running without the limit was "
              "stopped; it goes on limited.");
        out_.effects.back().logOnly = true;     // the AI is told to go on; the person has nothing to do (AGENTS.md)
        command(Command::Kind::Write, {}, encode(Stop{state_.openTurn}).line);
        phase_ = Phase::Stopping;
        deadline_ = now + config_.timing.stop;
        if (state_.waiting.empty() || !isServerPrompt(state_.waiting.front())) {
            putFirst(kInterruptedPrompt);
        }
    }
}

Output Supervisor::setOptions(std::string model, std::string effort, Millis now) {
    lastNow_ = now;
    config_.model = std::move(model);
    config_.effort = std::move(effort);
    retire(now);     // only: the change opens no turn and takes nothing
    return finish();
}

bool Supervisor::awaitingRotation() const {
    return !state_.continuationPrompt.empty() && state_.openTurn == 0 && !state_.modelLimitPending &&
        std::find(state_.exhaustedAccounts.begin(), state_.exhaustedAccounts.end(), config_.account) !=
        state_.exhaustedAccounts.end();
}

void Supervisor::clearContinuation() {
    state_.continuationPrompt.clear();
    state_.goalTurn = false;
    state_.exhaustedAccounts.clear();
    state_.modelLimitPending = false;
}

void Supervisor::acceptModelChoice(const sync::DriverState& durable) {
    if (state_.modelLimitPending && !durable.modelLimitPending) {
        state_.modelLimitPending = false;
        state_.exhaustedAccounts = durable.exhaustedAccounts;
    }
}

Output Supervisor::rotationExhausted() {
    // No account can take the work after a usage limit: the AI is out of credits (server/credits.h). Out already, it
    // stays so, with one bubble and nothing more in the transcript.
    credits_.exhausted();
    const bool awaiting = awaitingRotation();
    const bool interrupted = std::exchange(limitInterrupted_, false);
    const std::uint64_t resetAt = credits_.shown().resetAt;
    const bool futureReset = outHeld();
    if (awaiting) {
        if (!config_.autoAccount) {
            effect(Effect::What::Notice, "The selected account " + config_.account +
                " already reached its limit on this request. The interrupted work stopped.");
            problem("usage-limit", "The selected account " + config_.account + " already reached its limit on this request");
        }
        clearContinuation();
        held_ = true;
        creditsHold_ = futureReset;
        out_.durable = true;
    } else if (futureReset) {
        held_ = true;
        creditsHold_ = true;
    }
    if (futureReset && (awaiting || interrupted) && resetAt > lastWokeResetAt_) {
        limitWake_ = true;
        out_.durable = true;
    }
    return finish();
}

Output Supervisor::progressed(std::uint64_t turn, Millis now) {
    lastNow_ = now;
    // As text or a tool line from the open turn is (Supervisor::message).
    if (turn != 0 && turn == state_.openTurn && !turnErrored_) {
        markTurnAnswered();
    }
    return finish();
}

Output Supervisor::creditsAvailable(const std::string& account, Millis now) {
    lastNow_ = now;
    if (account.empty() || (!credits_.out() && credits_.reportedAccount() != account) ||
        (credits_.out() && credits_.shown().account != account)) {
        return finish();
    }
    const bool wasOut = credits_.out();
    credits_.available();
    lastWokeResetAt_ = 0;
    if (wasOut) {
        if (creditsHold_ || (held_ && !noCredential_ && !signInHeld_ && failed_ == 0)) {
            // The credits' hold goes; a hold for a sign-in held with it stays: only the person's sign-in lifts that.
            if (!signInHeld_ && !noCredential_) held_ = false;
            creditsHold_ = false;
        }
        if (turnErrored_ && limitErrored_) {
            turnErrored_ = false;
            limitErrored_ = false;
        }
        out_.durable = true;
        if (heldWake_ && !creditsHeld() && wakeable(*heldWake_)) {
            limitWake_ = false;
            limitInterrupted_ = false;
            putFirst(*std::exchange(heldWake_, std::nullopt));
            wakeNext_ = true;
        }
        advance(now);
    }
    return finish();
}

Output Supervisor::resetContext(bool compact, Millis now) {
    lastNow_ = now;
    if (!compact) {
        if (phase_ == Phase::Working) stopOpen(now);
        queue_.clear();
        joinNext_.reset();
        heldWake_.reset();
        limitWake_ = false;
        limitInterrupted_ = false;
        turnAnswered_ = false;
        lastWokeResetAt_ = 0;
    }
    const auto next = state_.nextTurn;
    state_ = {};
    state_.nextTurn = next;
    state_.summary = compact;
    clearSteering();     // the conversation starts over: nothing written into its old turn goes on
    if (!compact) {
        sessionUsage_ = {};
        sawSessionUsageTokens_ = false;
    }
    gathered_.clear();
    continuing_ = false;
    openPrompt_.clear();
    if (phase_ != Phase::None && phase_ != Phase::Ending) {
        retiring_ = true;
        ending_ = compact ? "ended to compact its conversation" : "ended to clear its conversation";
        endQuietly(now);
    }
    out_.durable = true;
    return finish();
}

// Taken away under an open turn on a driver started with no sandbox: that turn is stopped now, as a tightening of the
// limit stops it (stopWeaker), and the next starts sandboxed. Given: the open turn finishes as it started.
Output Supervisor::setAdmin(bool admin, Millis now) {
    lastNow_ = now;
    config_.admin = admin;
    stopWeaker(now);
    advance(now);
    return finish();
}

Output Supervisor::retireIdleLogin(Millis now) {
    lastNow_ = now;
    if (phase_ == Phase::Idle) {
        retiring_ = true;
        ending_ = "retired at idle to renew its account's login";
        endQuietly(now);
    }
    return finish();
}

Output Supervisor::setAccount(std::string account, Millis now, bool automatic,
                              const std::vector<std::string>* command) {
    lastNow_ = now;
    // Changing the account may start queued work. Bind its verified launch arguments first.
    if (command) config_.command = *command;
    // A named selection can finish a pending handoff. advance() checks the new payer against
    // the checkpoint, just as recovery does when the selection was committed before a restart.
    config_.autoAccount = automatic;
    // A switch of account takes the red away (Glenn, 2026-11-30; OutOfCredits.tla Switch): the credits that ran out
    // were the old account's. The bubble, its reset time and its hold go; the red of the limit's error goes (an error
    // that breaks the session stays: turnErrorRecovers_); and a hold the limit put on starting (rotationExhausted)
    // lifts, so the prompts the person queued go on the new account. Nothing is sent from here, whether the switch is
    // the person's or the server's rotation: the person's switch tells the AI to go on by accountSwitched, which
    // Drivers calls next (Glenn, 2026-12-04).
    if (account != config_.account) {
        if (credits_.out()) {
            if (held_ && !noCredential_) {
                held_ = false;
                creditsHold_ = false;
                signInHeld_ = false;
                failed_ = 0;
            }
            if (turnErrored_ && !turnErrorRecovers_) turnErrored_ = false;
        }
        if (limitWake_) out_.durable = true;
        limitWake_ = false;
        limitInterrupted_ = false;
        lastWokeResetAt_ = 0;
        credits_.accountChanged();
    }
    config_.account = std::move(account);
    advance(now);
    return finish();
}

Output Supervisor::accountSwitched(Millis now) {
    lastNow_ = now;
    if (state_.openTurn == 0 && state_.continuationPrompt.empty() && state_.waiting.empty() && !down_ &&
            config_.present) {
        putFirst(kSwitchedPrompt);
    }
    advance(now);
    return finish();
}

sync::Activity Supervisor::activity() const {
    if (held_) {
        return sync::Activity::Down;
    }
    if (childAgents_) return sync::Activity::Working;
    // Idle (grey) only when the AI is stopped and waits for input: no turn open or about to open, no child agent, and
    // nothing the harness does or will wake the AI with (models/RpcWake.tla GreyMeansStopped).
    // A broken session (its driver failed, or its turn ended in an error) shows Down in the step it broke, a recovery
    // owed or not, until work runs (Glenn, 2026-11-29: "if the session is broken, just make the cursor red. the end.";
    // models/Supervisor.tla BrokenNeverBusy): the recovery and its backoffs go on underneath. A recovery still owed
    // once the break is mended (a sign-in, a hello, an admin start) is work about to run, and shows busy.
    // The one rule (sync/stop_rule.h; models/StopGrey.tla Blue): what runs shows at work (a turn open, the harness's
    // own work, a driver starting for a prompt, the child agents above); what is only pending (a prompt that waits, a
    // recovery owed, a wake kept, a limit's wake) shows at work only while it may open a turn by itself and the
    // account is not out of credits (Glenn, 2026-12-09: "stay stopped."; 2026-12-10: "I always want to see the grey
    // pip, even if out of credits."). The person's own queue, which goes while the AI is stopped, is work about to run.
    const bool pending = sync::pendingShowsWork(stoppedNow(), credits_.out());
    if (state_.openTurn != 0 || harnessBusy_ ||
        (deliverable() && (pending || personNext_) && !state_.modelLimitPending && config_.here && config_.present) ||
        phase_ == Phase::Starting || (pending && owed_ && !crashed_ && !turnErrored_ && !creditsHeld() &&
                                      !config_.command.empty() && config_.here && config_.present) ||
        (pending && (heldWake_.has_value() || (limitWake_ && !state_.modelLimitPending)) && !turnErrored_ &&
         !crashed_ && !config_.command.empty() && config_.here && config_.present)) {
        return sync::Activity::Busy;
    }
    // Interrupted work waiting behind a model limit (the person's choice, LimitChoice.tla) is not "stopped, nothing
    // pending": red, as a turn that ended in a limit shows, and after a restart too, when turnErrored() is gone
    // (models/GreyCursor.tla IdleMeansStopped).
    if (state_.modelLimitPending) {
        return sync::Activity::Down;
    }
    if (config_.command.empty() || !config_.here || !config_.present || (crashed_ && !down_) || turnErrored_) {
        return sync::Activity::Down;
    }
    return sync::Activity::Idle;
}

bool shownInTranscript(const Effect& e) {
    if (e.logOnly) return false;
    if (!e.problemCode.empty()) {
        return driverMessageShown(driverMessageId(e.problemCode, e.problemCause)) == MessageShown::Shown;
    }
    return e.what != Effect::What::Cut && e.what != Effect::What::Stopped;
}

sync::Activity Supervisor::shownActivity() const {
    const sync::Activity a = activity();
    if (!credits_.out()) return a;
    // Out of credits is no break (Glenn, 2026-11-30: "I don't need to see a red cursor when out of credits. No cursor is
    // fine." and "red prompt is just a convenient way to signal ai is broken somehow"): the window's bubble is the one
    // status, over the grey pip (sync::withCredits, OutOfCredits.tla GreyWhileOut). So the limit's own marks,
    // the turn that ended in it (turnErrored_) and the start held after it (held_, rotationExhausted), show idle here;
    // Down stays only for a break besides the credits: no driver configured, the AI's place or presence gone, a crash,
    // starts that keep failing, no login, a model limit waiting on the person's choice, or a turn that
    // ended in an error besides the limit (AGENTS.md: a harness that failed is red).
    const bool broken = config_.command.empty() || !config_.here || !config_.present || crashed_ || down_ ||
        noCredential_ || state_.modelLimitPending || (turnErrored_ && !limitErrored_);
    return a == sync::Activity::Down && !broken ? sync::Activity::Idle : a;
}

void Supervisor::markTurnAnswered(bool force) {
    if (!force && turnAnswered_ && !credits_.out() && credits_.waitUntil() == 0) {
        return;
    }
    turnAnswered_ = true;
    credits_.answered();
    creditsHold_ = false;
    limitWake_ = false;
    limitInterrupted_ = false;
    lastWokeResetAt_ = 0;
    out_.answeredOn = driverAccount_;
}

void Supervisor::liftCreditsHold() {
    if (!creditsHold_ || !config_.wallMs || !credits_.resetExpired(config_.wallMs())) {
        return;
    }
    held_ = false;
    creditsHold_ = false;
    if (turnErrored_ && limitErrored_) {
        turnErrored_ = false;
        limitErrored_ = false;
    }
    out_.durable = true;
}

bool Supervisor::tryLimitWake() const {
    return limitWake_ && !creditsHeld() && !stoppedNow() && !down_ && config_.here && config_.present && !config_.command.empty() &&
        (phase_ == Phase::None || phase_ == Phase::Idle) && state_.openTurn == 0 && !held_ &&
        !state_.modelLimitPending && !awaitingRotation() && state_.continuationPrompt.empty() && !owed_ && !crashed_;
}

std::optional<Millis> Supervisor::creditDeadline() const {
    if (down_ || !config_.wallMs) {
        return std::nullopt;
    }
    if (const std::optional<std::uint64_t> rem = credits_.holdRemainingMs(config_.wallMs())) {
        if (creditsHold_ || limitWake_ || heldWake_ || owed_ || !queue_.empty() || !state_.waiting.empty()) {
            return lastNow_ + *rem;
        }
        return std::nullopt;
    }
    if (creditsHold_ || tryLimitWake() || (heldWake_ && wakeable(*heldWake_))) {
        return lastNow_;
    }
    return std::nullopt;
}

std::optional<Millis> Supervisor::deadline() const {
    std::optional<Millis> soonest = deadline_;
    for (const std::optional<Millis> d : {recoveryDue(), forgetDue(), creditDeadline()}) {
        if (d && (!soonest || *d < *soonest)) {
            soonest = d;
        }
    }
    return soonest;
}

// models/Supervisor.tla Recover: owed, no driver or an idle one, and nothing that keeps drivers from starting. A
// recovery is a turn the person did not type: while the credits are held it waits for their reset time.
std::optional<Millis> Supervisor::recoveryDue() const {
    if (!owed_ || (phase_ != Phase::None && phase_ != Phase::Idle) || held_ || down_ || !config_.here ||
        !config_.present || config_.command.empty() || creditsHeld() || stoppedNow()) {
        return std::nullopt;
    }
    return recoverAt_;
}

bool Supervisor::creditsHeld() const {
    return config_.wallMs && credits_.holds(config_.wallMs());
}

bool Supervisor::outHeld() const {
    return config_.wallMs && credits_.heldOut(config_.wallMs());
}

bool Supervisor::throttleHeld() const {
    return config_.wallMs && credits_.waits(config_.wallMs());
}

bool Supervisor::mailHeld() const {
    return config_.presence && config_.presence() == sync::Duty::Off;
}

bool Supervisor::pendingClear() const {
    return !state_.waiting.empty() && state_.waiting.front().starts_with(kPendingGoalClear);
}

bool Supervisor::stoppedNow() const {
    return config_.stopped && !sync::opensByItself(config_.stopped());
}

bool Supervisor::deliverable() const {
    // Stopped by the person (models/StopGrey.tla NoTurnWhileStopped): only the person's own queued prompt, taken after
    // the stopped turn (take), goes; a continuation, a wake, another AI's message and the server's own prompt wait.
    if (stoppedNow()) return personNext_ && !state_.waiting.empty() && state_.continuationPrompt.empty();
    if (!state_.continuationPrompt.empty()) return true;
    // The blank slate's goal clear goes only with the person's prompt behind it: alone, it is nothing to deliver.
    const bool clearWaits = pendingClear() && !clearWithPerson_;
    if (!mailHeld()) return state_.waiting.size() > (clearWaits ? 1u : 0u);
    return std::any_of(state_.waiting.begin() + (clearWaits ? 1 : 0), state_.waiting.end(),
                       [](const std::string& p) { return !sync::busPrompt(p); });
}

// models/Supervisor.tla ForgetRecoveries: the window passes with nothing owed and the AI well.
std::optional<Millis> Supervisor::forgetDue() const {
    if (recoveries_ == 0 || owed_ || crashed_ || turnErrored_) {
        return std::nullopt;
    }
    return forgetAt_;
}

Output Supervisor::prompt(const std::string& text, Millis now, bool person, bool goalCommand, bool peer) {
    lastNow_ = now;
    if (!person && (creditsHeld() || limitWake_)) {
        return finish();    // not taken: the caller tries it again after the reset time / limit wake (OutOfCredits.tla Held)
    }
    auto send = sendOf(state_.nextTurn, text);
    send.goalCommand = goalCommand;
    const Encoded line = encode(send);
    const std::string notSent = "A prompt to " + config_.name + " was not sent: ";
    if (!line.error.empty()) {
        effect(Effect::What::Notice, notSent + sentence(line.error));
    } else {
        effect(Effect::What::Prompt, text);
        // The person's prompt that ended the AI's stop (lastStopped_, as the last step saw it) opens the turn: it goes
        // ahead of other AIs' messages and wakes held here while it was stopped, which follow it (models/StopGrey.tla
        // Prompt, MailGiven). The server's own "go on" stays first, as models/ResumeInterrupted.tla has it.
        // A "go on" held while it was stopped (kInterruptedPrompt, owed for work a restart or a failure cut) goes no
        // more: the person's prompt takes its place, as it takes a limit's wake's, and the AI is never told to go on
        // with work the person stopped (models/ResumeInterrupted.tla PersonStopNotResumed, Begin).
        std::size_t at = state_.waiting.size();
        if (person && lastStopped_ && !stoppedNow()) {
            // The stopped turn may still be ending: the person's prompt goes first all the same.
            for (std::size_t i = state_.openTurn == 0 ? state_.waiting.size() : 0; i-- > 0;) {
                if (state_.waiting[i] != kInterruptedPrompt) continue;
                state_.waiting.erase(state_.waiting.begin() + static_cast<std::ptrdiff_t>(i));
                std::erase(state_.waitingGoals, std::uint64_t(i));
                for (auto& pos : state_.waitingGoals)
                    if (pos > i) --pos;
                if (i == 0) personNext_ = false;
                out_.durable = true;
            }
            const auto bus = std::find_if(state_.waiting.begin(), state_.waiting.end(), [this](const std::string& p) {
                return sync::busPrompt(p) || std::find(peerWaiting_.begin(), peerWaiting_.end(), p) != peerWaiting_.end();
            });
            at = static_cast<std::size_t>(bus - state_.waiting.begin());
            lastStopped_ = false;
        }
        // The person's prompt is never left behind a stop that still holds (the hub could not end it): it goes first,
        // and opens its turn (deliverable, personNext_); what is held stays held behind it, nothing dropped. A pending
        // goal clear (kPendingGoalClear) goes right before it: theirs stands right behind the clear and lets it go, the
        // clear and then their prompt deliverable at once, the stop flag on or not (writeNext passes personNext_ on).
        const bool stillStopped = person && stoppedNow();
        if (stillStopped && state_.openTurn == 0) at = 0;
        if (person && pendingClear()) {
            at = 1;
            clearWithPerson_ = true;
        }
        for (auto& pos : state_.waitingGoals)
            if (pos >= at) ++pos;
        if (goalCommand) {
            state_.waitingGoals.push_back(at);
            std::sort(state_.waitingGoals.begin(), state_.waitingGoals.end());
        }
        // Another AI's message waits for a turn of its own: that turn is peer talk (models/PeerTalk.tla Admit).
        out_.effects.back().peer = peer;
        if (peer) {
            peerWaiting_.push_back(text);
            if (peerWaiting_.size() > kPeerWaiting) peerWaiting_.pop_front();
        }
        state_.waiting.insert(state_.waiting.begin() + static_cast<std::ptrdiff_t>(at), text);
        if (stillStopped && (at == 0 || (at == 1 && clearWithPerson_))) personNext_ = true;
        out_.durable = true;
        if (held_) {
            held_ = false;
            creditsHold_ = false;
            signInHeld_ = false;
            failed_ = 0;
        }
        // The person's prompt takes the limit's wake's place, as it takes a held "go on"'s above: both together, and
        // only once the stop has really ended (Johnny's walk of #1272).
        if (person && !stoppedNow()) {
            limitWake_ = false;
            limitInterrupted_ = false;
        }
        advance(now);
    }
    return finish();
}

Output Supervisor::queued(const std::string& text, Millis now, bool goalCommand) {
    lastNow_ = now;
    if (goalCommand) {
        state_.queuedGoals.push_back(queue_.size());
        out_.durable = true;
    }
    queue_.push_back(text);
    if (held_) {
        held_ = false;
        creditsHold_ = false;
        signInHeld_ = false;
        failed_ = 0;
    }
    advance(now);
    return finish();
}

Output Supervisor::signedIn(Millis now) {
    lastNow_ = now;
    if (held_) {
        held_ = false;
        creditsHold_ = false;
        signInHeld_ = false;
        failed_ = 0;
        advance(now);
    }
    return finish();
}

std::string Supervisor::downWhy() const {
    if (shownActivity() != sync::Activity::Down) return {};
    if (!config_.present) return "its AI is not in ais.json";
    if (config_.command.empty()) return "no driver is configured for it (" + config_.configured + ")";
    if (!config_.here) return "its place is on another machine";
    if (signInHeld_) {
        const std::string& account = signInAccount_.empty() ? config_.account : signInAccount_;
        return (account.empty() ? std::string("its harness") : "its account " + account) + " needs a sign-in, which "
               "only the person can give";
    }
    if (state_.modelLimitPending) return "it waits for the person's choice after a model limit";
    const auto said = [](const std::string& text) {
        std::string line = text.substr(0, cutAt(text, 300));
        for (auto& c : line) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        while (!line.empty() && (line.back() == '.' || line.back() == ' ')) line.pop_back();
        return line;
    };
    if (held_ && noCredential_) return "its harness has no login it can use";
    if (held_)
        return "nexus stopped starting its driver after " + std::to_string(failed_) + " failed starts; the last: " +
               said(lastCause_.empty() ? lastFailure_ : lastCause_);
    if (crashed_) return "its driver failed: " + said(lastFailure_);
    if (turnErrored_) return "its last turn ended in an error: " + said(lastCause_);
    return "its driver is down";
}

bool Supervisor::adminStartable() const {
    // Out of credits, never: a start would send the account work at its limit (OutOfCredits.tla holds that), and the
    // window shows no break for it (shownActivity). Otherwise activity() is what shows.
    return !credits_.out() && activity() == sync::Activity::Down && !signInHeld_ && !noCredential_ && !down_ &&
        config_.here && config_.present && !config_.command.empty() && !state_.modelLimitPending;
}

// models/Supervisor.tla AdminStart: the hold lifts as a sign-in lifts it, the failure shown is cleared as a recovery
// clears it, and what follows every step goes on. A recovery owed stays owed, and runs at its time.
Output Supervisor::adminStart(Millis now) {
    lastNow_ = now;
    if (!adminStartable()) return finish();
    held_ = false;
    creditsHold_ = false;
    failed_ = 0;
    crashed_ = false;
    turnErrored_ = false;
    limitErrored_ = false;
    advance(now);
    return finish();
}

// models/Supervisor.tla CanStart: why no driver can start for a restart, or empty.
std::string Supervisor::restartCannotStart() const {
    if (down_) return "nexus-server is stopping";
    if (!config_.present) return "it is not in ais.json";
    if (config_.command.empty()) return "the drivers file gives it no driver";
    if (!config_.here) return "its place is on another machine, where its session runs, and this server starts no driver there";
    return {};
}

// models/Supervisor.tla PersonRestart (Relaunched, EndsWhatRuns).
Output Supervisor::restart(Millis now, bool person) {
    lastNow_ = now;
    // The person's stop first, its own code (the owner, 2026-12-11: "It's fair to say you should probably implicitly
    // /stop before you restart." / "both should clear everything"): the blank slate (blankStep). The hub ran it already
    // for the whole AI (Hub::blankSlate, the stopped mark, the self-wakes, the declarations), so here it finds nothing
    // left but what came since; then the driver ends and a fresh one starts (Supervisor.tla PersonRestart, BlankStop).
    blankStep(now, {}, false);
    if (phase_ == Phase::Ending && retiring_)
        ending_ = "ended by the person's restart, to start again on the files as they are now";
    if (restartCannotStart().empty()) {
        relaunch_ = true;
        // Only the person's own restart lifts a hold for a sign-in: "nothing but the person brings a sign-in card"
        // (rough edge re-8ef092a8; Supervisor.tla RelaunchedBy, AdminNeverPastSignIn). Another's keeps it, and the start
        // it owes is dropped as a failed start (advance) unless the hold is gone by then.
        const bool keepSignIn = !person && signInHeld_;
        // Out of credits with a reset ahead, the credits' hold stays (OutOfCredits.tla RestartAIWith): the driver starts
        // (startDriver), and nothing goes to the account before the reset (writeNext), the server's "Please continue"
        // among it. Every other hold lifts, as the person's own act lifts it.
        if (!creditsHold_ && !keepSignIn) held_ = false;
        if (!creditsHold_) {
            turnErrored_ = false;
            limitErrored_ = false;
        }
        failed_ = 0;
        crashed_ = false;
        if (!keepSignIn) {
            signInHeld_ = false;
            signInAccount_.clear();
            noCredential_ = false;
        }
    } else {
        relaunch_ = false;      // no driver can start: a start an earlier restart owed goes too (Supervisor.tla RelaunchedBy)
    }
    switch (phase_) {
        case Phase::Working:
            stopOpen(now);
            restartEnd_ = true;
            break;
        case Phase::Stopping:
            restartEnd_ = true;
            break;
        case Phase::Idle:
        case Phase::Starting:
            retiring_ = true;
            ending_ = "ended by the person's restart, to start again on the files as they are now";
            endQuietly(now);
            break;
        case Phase::None:
        case Phase::Ending:
            break;
    }
    advance(now);
    return finish();
}

// A stop ends what runs when it arrives: the open turn, or, while the driver starts, the turn about to begin (its
// prompt is never written; the driver keeps starting for the next). Finding the turn already stopping, or nothing
// running, it changes nothing: no stop is kept for a later turn. Finding the turn stopping by the server's own stop
// (stopWeaker), it takes back the prompt to go on that stop wrote: a turn the person stopped is never told to go on
// (ResumeInterrupted.tla PersonStopNotResumed). While a turn is open only that stop puts the server's prompt first.
Output Supervisor::stop(Millis now) {
    lastNow_ = now;
    if (phase_ == Phase::Working) {
        stopOpen(now);
    } else if (phase_ == Phase::Stopping && state_.openTurn != 0 && !state_.waiting.empty() &&
               state_.waiting.front() == kInterruptedPrompt) {
        state_.waiting.erase(state_.waiting.begin());
        out_.durable = true;
    } else if (state_.openTurn == 0 && !state_.continuationPrompt.empty()) {
        clearContinuation();
        effect(Effect::What::Stopped, "Stopped.");
        out_.durable = true;
        advance(now);
    } else if (phase_ == Phase::Starting && !state_.waiting.empty()) {
        popWaiting();
        wakeNext_ = false;
        effect(Effect::What::Stopped, "Stopped.");
        out_.durable = true;
    } else if (phase_ == Phase::Idle && state_.openTurn == 0 && (childAgents_ != 0 || harnessBusy_) &&
               state_.nextTurn > 1) {
        // Sub-agents, or work of the harness's own (busy), that outlived the last turn: a stop of that turn ends them
        // (docs/driver-protocol.md, "Waking the AI"; models/RpcWake.tla, Stop). A driver that keeps none skips it
        // (sequence rule 7).
        command(Command::Kind::Write, {}, encode(Stop{state_.nextTurn - 1}).line);
        effect(Effect::What::Stopped, "Stopped.");
        // A wake kept through a credits hold named results the stop ends with the host that held them: it goes no
        // more, nor does a limit's wake. The person's stop is the blank slate (blankSlate), which cancels both; this
        // stop is a session's alone (an archive's, sync::kArchiveClose).
        heldWake_.reset();
        if (std::exchange(limitWake_, false)) out_.durable = true;
        limitInterrupted_ = false;
    } else if (state_.openTurn == 0 && (limitWake_ || limitInterrupted_)) {
        if (std::exchange(limitWake_, false)) out_.durable = true;
        limitInterrupted_ = false;
    }
    return finish();
}

Output Supervisor::blankSlate(Millis now, const std::string& clearGoal, bool markGoal) {
    lastNow_ = now;
    blankStep(now, clearGoal, markGoal);
    return finish();
}

// The blank slate's own step, the one code both the person's stop (blankSlate) and the person's restart (restart) run.
void Supervisor::blankStep(Millis now, const std::string& clearGoal, bool markGoal) {
    // The person's queue, every prompt of it: a take each, so the store's queue empties in the same step.
    if (const std::size_t queued = queue_.size(); queued != 0) {
        popQueued(queued);
        out_.taken += queued;
        out_.durable = true;
    }
    joinNext_.reset();
    // What waits for the driver goes: the person's prompts, the server's own, a goal's command, a driver's wake, and
    // another AI's message, whose sender the hub tells DROPPED (peerDropped; sync::keptByStop is false: the owner,
    // 2026-12-11, "both should clear everything"). Only the blank slate's own goal clear stays.
    if (!state_.waiting.empty()) {
        std::vector<std::string> kept;
        std::vector<std::uint64_t> goals;
        for (std::size_t i = 0; i < state_.waiting.size(); ++i) {
            // Another AI's: a bus message, or a command another AI sent (admitted raw, peerWaiting_).
            const bool peer = sync::busPrompt(state_.waiting[i]) ||
                std::find(peerWaiting_.begin(), peerWaiting_.end(), state_.waiting[i]) != peerWaiting_.end();
            if (!sync::keptByStop(peer) && !state_.waiting[i].starts_with(kPendingGoalClear)) {
                if (peer) out_.peerDropped.push_back(state_.waiting[i]);   // never silently: the hub tells its sender
                continue;
            }
            if (std::find(state_.waitingGoals.begin(), state_.waitingGoals.end(), i) != state_.waitingGoals.end())
                goals.push_back(kept.size());
            // A copy: when every prompt is kept, the waiting list stays as it is, and must still hold them (a move here
            // left them empty, and /stop all then gave other AIs' messages to the AI as empty prompts).
            kept.push_back(state_.waiting[i]);
        }
        if (kept.size() != state_.waiting.size()) {
            if (kept.empty() || state_.waiting.front() != kept.front()) wakeNext_ = false;
            personNext_ = false;
            state_.waiting = std::move(kept);
            state_.waitingGoals = std::move(goals);
            out_.durable = true;
        }
    }
    if (state_.openTurn == 0 && !state_.continuationPrompt.empty()) {
        clearContinuation();
        out_.durable = true;
    }
    heldWake_.reset();
    if (std::exchange(limitWake_, false)) out_.durable = true;
    limitInterrupted_ = false;
    if (std::exchange(owedWork_, false)) out_.durable = true;   // a recovery still owed tells the AI nothing to go on
    // The work, stopped as stop() stops it.
    if (phase_ == Phase::Working) {
        stopOpen(now);
        blankTurn_ = state_.openTurn;
        effect(Effect::What::Stopped, "Stopped.");
    } else if (phase_ == Phase::Stopping) {
        blankTurn_ = state_.openTurn;
    } else if (phase_ == Phase::Idle && state_.openTurn == 0 && (childAgents_ != 0 || harnessBusy_) &&
               state_.nextTurn > 1) {
        command(Command::Kind::Write, {}, encode(Stop{state_.nextTurn - 1}).line);
        effect(Effect::What::Stopped, "Stopped.");
    }
    // The harness's own later work (Glenn, 2026-12-10: "If the AI has any tasks or timers set in their own harness for
    // the session being stopped, they are cleared on /stop"; "It means stop everything. The only thing not done is
    // clearing the context."): what a harness schedules or keeps running in its process (Claude Code's session crons,
    // its /loop wakeups and background tasks; the rpc harnesses' own) ends with that process. So the driver is ended
    // at its first idle point (now, or the stopped turn's done: retire), its leftover process groups with it
    // (Drivers::endTree), and the next prompt starts a fresh one with --resume: the conversation's context is kept.
    // No driver running, nothing to end. A harness that cannot resume never gets here: every driver takes --resume.
    endAfterStop_ = phase_ != Phase::None && phase_ != Phase::Ending;
    // The harness's native goal, cleared in the harness: its clear command waits first, a goal command of its own.
    // Recorded only: no turn opens for it while the AI is stopped; it goes before the person's next prompt (writeNext).
    if (!clearGoal.empty() && !pendingClear()) {
        for (auto& pos : state_.waitingGoals) ++pos;
        if (markGoal) state_.waitingGoals.insert(state_.waitingGoals.begin(), 0);
        state_.waiting.insert(state_.waiting.begin(), std::string(kPendingGoalClear) + clearGoal);
        clearWithPerson_ = false;
        out_.durable = true;
    }
    retire(now);
}

// An empty Enter the server policy took: the queue written into the open turn when the driver takes it there; else the
// next take joined, and the open turn stopped (once) only when no child agent runs, since a stop ends them
// (fixtures/claude-2.1.322-interrupt-agent.jsonl; docs/driver-protocol.md rule 7). Nothing without a turn open or with
// nothing queued.
Output Supervisor::takeQueue(const std::string& join, Millis now) {
    lastNow_ = now;
    if ((phase_ == Phase::Working || phase_ == Phase::Stopping) && state_.openTurn != 0 && !queue_.empty()) {
        if (phase_ == Phase::Working && queueIntoTurn(join, now)) {
            if (!queue_.empty()) {
                joinNext_ = join;
            }
        } else {
            joinNext_ = join;
            if (phase_ == Phase::Working && childAgents_ == 0) {
                stopOpen(now);
            }
        }
    }
    return finish();
}

bool Supervisor::queueIntoTurn(const std::string& join, Millis now) {
    if (!driverSteers_ || settled_ || !state_.waiting.empty() || untaken() >= kMaxQueued) {
        return false;
    }
    std::string joined;
    std::size_t parts = 0;
    const auto& goals = state_.queuedGoals;
    const bool goal = !goals.empty() && goals.front() == 0;
    for (const std::string& next : queue_) {
        if (parts && (goal || (!goals.empty() && parts == goals.front()))) break;
        const std::size_t size = joined.size() + (parts != 0 ? join.size() : 0) + next.size();
        if (parts != 0 && size > config_.maxEntryBytes) {
            break;
        }
        if (parts != 0) {
            joined += join;
        }
        joined += next;
        ++parts;
    }
    const std::uint64_t id = nextWritten_;
    const Encoded line = encode(driver::Steer{state_.openTurn, id, joined, goal, true});
    if (!line.error.empty()) {
        return false;
    }
    popQueued(parts);
    out_.taken += parts;
    ++nextWritten_;
    flush(true);    // the person's entry goes after every word of the reply shown so far (models/SteerPlace.tla Placed)
    peerTurn_ = false;  // the person's queue is in the turn: from here it is the person's (models/PeerTalk.tla Join)
    effect(Effect::What::Prompt, joined, state_.openTurn);
    written_.push_back(Written{id, false, joined, goal, !goal});
    writtenAt_[id] = now;
    command(Command::Kind::Write, {}, line.line);
    return true;
}

// The stop of the open turn, once: its line to the driver, and the deadline for its done.
void Supervisor::stopOpen(Millis now) {
    command(Command::Kind::Write, {}, encode(Stop{state_.openTurn}).line);
    phase_ = Phase::Stopping;
    deadline_ = now + config_.timing.stop;
}

Output Supervisor::message(const DriverMessage& message, Millis now) {
    lastNow_ = now;
    if (phase_ == Phase::None) {
        return finish();    // no driver: nothing it says can arrive
    }
    if (phase_ == Phase::Ending) {
        return finish();    // being ended: its turn is closed already, and what it says is dropped
    }
    // The driver speaks of the turn that carried the notice of ended work: it has it. The notice leaves the store now,
    // and what was seen of its lines meanwhile becomes the next one (models/EndedWork.tla Confirm).
    if (state_.endedWorkTurn != 0) {
        const std::uint64_t said = std::visit([](const auto& m) -> std::uint64_t {
            using M = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<M, Text> || std::is_same_v<M, Tool> || std::is_same_v<M, Done> ||
                          std::is_same_v<M, Settled>)
                return m.turn;
            else
                return 0;
        }, message);
        if (said == state_.endedWorkTurn) {
            state_.endedWork.clear();
            state_.endedWorkId = 0;
            state_.endedWorkTurn = 0;
            state_.endedWorkRepeat = 0;
            out_.durable = true;
            // Newer evidence seen while it was in flight: the next notice, each line marked as the update it is.
            std::vector<std::string> later;
            sync::supersedeEndedWork(later, std::exchange(state_.endedWorkLater, {}), true);
            noteEndedWork(std::move(later));
        }
    }
    if (phase_ == Phase::Starting && !limitRefusal_.empty()) {
        // The line after a hello that lacked "limit" on a limited start: an error is the real reason the driver
        // cannot run, and is what the session is told; anything else, the limit refusal held back.
        std::string why = std::exchange(limitRefusal_, {});
        std::string code, cause;
        if (const Error* e = std::get_if<Error>(&message)) {
            lastCause_ = e->cause.substr(0, cutAt(e->cause, kReportBytes));
            lastFix_ = e->fix.substr(0, cutAt(e->fix, kReportBytes));
            why = config_.name + "'s driver could not start: " + sentence(lastCause_) + " " + sentence(lastFix_);
            code = std::string(errorCodeName(e->code));
            cause = lastCause_;
        }
        end(why, now, code, cause);
        advance(now);
        return finish();
    }
    if (phase_ == Phase::Starting) {
        const Hello* hello = std::get_if<Hello>(&message);
        const bool canLimit = hello != nullptr &&
            std::find(hello->features.begin(), hello->features.end(), "limit") != hello->features.end();
        if (hello != nullptr && hello->protocol == kProtocolVersion && driverLimited_ && !canLimit) {
            // Started limited, and it does not say it keeps to its directory: it is never trusted to. The refusal
            // waits for the driver's next line (limitRefusal_): an error there is the real cause.
            limitRefusal_ = config_.name + "'s driver does not support the limit to its directory (its hello lists "
                "no \"limit\" feature), and " + config_.name + " is limited, so it was ended. Install a driver that "
                "supports it (" + config_.configured + "), or set the AI's \"limit\" to false (docs/accounts.md).";
            deadline_ = now + std::min(config_.timing.hello, config_.timing.limitRefusalGrace);
        } else if (hello != nullptr && hello->protocol == kProtocolVersion &&
                   (names(*hello, kFeatureSteer) || names(*hello, kFeatureFollowUp)) && !names(*hello, kFeatureSettled)) {
            // Without settled the server cannot tell a turn's end from one model run's, nor what the driver never took.
            end(config_.name + "'s driver names \"" + std::string(names(*hello, kFeatureSteer) ? kFeatureSteer :
                kFeatureFollowUp) + "\" in its hello without \"settled\", which a driver that takes steers or "
                "follow-ups must also name, so it was ended. Fix the driver (docs/driver-protocol.md, \"Steering a "
                "turn\"), or install one that goes with this nexus-server (" + config_.configured + ").", now);
        } else if (hello != nullptr && hello->protocol == kProtocolVersion) {
            // Only what it named is ever written to it (models/Steering.tla NamedOnly); a feature this server does
            // not know is skipped.
            driverSteers_ = names(*hello, kFeatureSteer);
            driverFollowsUp_ = names(*hello, kFeatureFollowUp);
            driverSettles_ = names(*hello, kFeatureSettled);
            phase_ = Phase::Idle;
            crashed_ = false;
            deadline_.reset();
        } else if (hello != nullptr) {
            end(config_.name + "'s driver speaks driver protocol version " + std::to_string(hello->protocol) +
                ", and this nexus-server speaks " + std::to_string(kProtocolVersion) + ", so it was ended. Install "
                "the driver that goes with this nexus-server (" + config_.configured + ").", now);
        } else {
            end(brokeProtocol("wrote " + kindOf(message) + " before its hello"), now);
        }
    } else {
        receive(message, now);
    }
    advance(now);
    return finish();
}

// A message from a driver past its hello.
void Supervisor::receive(const DriverMessage& message, Millis now) {
    const std::uint64_t open = state_.openTurn;
    if (steering(message, open, now)) {
        return;
    }
    if (std::holds_alternative<Hello>(message)) {
        end(brokeProtocol("wrote a second hello"), now);
    } else if (const auto* q = std::get_if<Quota>(&message)) {
        out_.account = driverAccount_;
        const auto window = std::pair{q->minutes, q->model};
        if (out_.quota.size() < 16 || out_.quota.contains(window))
            out_.quota[window] = q->usedPercent;
        if (driverQuota_.size() < 16 || driverQuota_.contains(window))
            driverQuota_[window] = q->usedPercent;
    } else if (const auto* su = std::get_if<SessionUsage>(&message)) {
        if (su->contextUsed) sessionUsage_.contextUsed = su->contextUsed;
        if (su->contextWindow) sessionUsage_.contextWindow = su->contextWindow;
        if (su->inputTokens || su->outputTokens || su->cacheReadTokens || su->cacheWriteTokens) {
            if (su->inputTokens) sessionUsage_.inputTokens = *su->inputTokens;
            if (su->outputTokens) sessionUsage_.outputTokens = *su->outputTokens;
            if (su->cacheReadTokens) sessionUsage_.cacheReadTokens = *su->cacheReadTokens;
            if (su->cacheWriteTokens) sessionUsage_.cacheWriteTokens = *su->cacheWriteTokens;
            sessionUsage_.hasTokens = true;
            sawSessionUsageTokens_ = true;
        }
        if (su->sessionCostUsd) sessionUsage_.costUsd = su->sessionCostUsd;
    } else if (const Credential* c = std::get_if<Credential>(&message)) {
        out_.account = driverAccount_;
        // An API key the harness found is no login fault: signing in again cannot take it away, so the account is not
        // reported signed out (no renewal, no sign-in asked; the driver is held until the person's next prompt). No
        // credential at all is one: the account needs sign-in.
        if (c->billing != Billing::ApiKey) out_.signedIn = c->billing == Billing::Subscription;
        if (c->billing == Billing::Subscription) {
            out_.credential = *c;
        } else {
            end(config_.name + (c->billing == Billing::ApiKey ? "'s harness is using an API key, and nexus uses "
                "subscription logins only" : "'s harness has no credential it can use") + ", so its driver was "
                "ended. Sign the harness in with a subscription, then send a prompt to " + config_.name +
                " again.", now);
            held_ = true;
            creditsHold_ = false;
            if (c->billing == Billing::ApiKey) {
                ending_ = "its harness was using an API key, and nexus uses subscription logins only";
            } else {
                ending_ = "its harness had no login it can use";
                signInHeld_ = true;
                signInAccount_ = driverAccount_.empty() ? config_.account : driverAccount_;
            }
        }
    } else if (const Session* s = std::get_if<Session>(&message)) {
        if (state_.session != s->id || state_.sessionDir != driverCwd_ || state_.sessionAccount != driverAccount_) {
            state_.session = s->id;
            state_.sessionAccount = driverAccount_;
            state_.sessionDir = driverCwd_;     // the harness keeps it by directory: resumed only there
            out_.durable = true;
        }
    } else if (const Error* e = std::get_if<Error>(&message)) {
        lastCause_ = e->cause.substr(0, cutAt(e->cause, kReportBytes));
        lastFix_ = e->fix.substr(0, cutAt(e->fix, kReportBytes));
        std::string text = e->code == ErrorCode::SessionNotFound
            ? "The earlier conversation with " + config_.name + " could not be resumed, so this is a new one: " +
              sentence(lastCause_)
            : config_.name + "'s driver reports: " + sentence(lastCause_) + " " + sentence(lastFix_);
        const bool current = !e->turn || (*e->turn == open && open != 0);
        // A usage limit while the driver's own reading shows Fable alone used up is Fable's limit: a model limit,
        // which holds that model and never the account (OutOfCredits.tla ModelLimit; Glenn, 2026-12-02).
        const bool fableOnly = e->code == ErrorCode::UsageLimit && fableOnlyLimit(driverQuota_, driverModel_);
        const ErrorCode code = fableOnly ? ErrorCode::ModelLimit : e->code;
        const bool accountLimit = code == ErrorCode::UsageLimit;
        const bool modelLimit = code == ErrorCode::ModelLimit;
        // An in-flight turn finishes on its original payer after a selection changes. A cap
        // reported by that turn hands the unfinished work to the payer already selected.
        const bool replacementSelected = !config_.account.empty() && config_.account != driverAccount_;
        const bool wasWorking = phase_ == Phase::Working;
        const bool checkpoint = current && wasWorking && !driverAccount_.empty() &&
            !config_.account.empty() && (modelLimit || (accountLimit && (config_.autoAccount || replacementSelected)));
        if (checkpoint) {
            flush();
        }
        if (!e->turn) {
            effect(Effect::What::Notice, std::move(text));
            problem(std::string(errorCodeName(code)), lastCause_);
        } else if (*e->turn == open && open != 0) {
            effect(Effect::What::Error, std::move(text), open);
            turnErrored_ = true;
            turnAnswered_ = false;
            limitErrored_ = accountLimit;
            // A usage or model limit is no broken session: the account's own paths (rotation, the person's choice)
            // go on from it. A missing login is: owed, it recovers once the account signs in. Nor is a rate limit or
            // an overload (ErrorCode::RateLimit): the harness has already retried it as its provider asks, so nexus
            // retries nothing on top of that; the log has the one line, the cursor is red, and the person's next
            // prompt is the next turn (the owner, 2026-11-30: "without attempting to circumvent any limits or try to
            // put any additional load onto anthropic's services").
            // Nor is an account its provider wants verified (ErrorCode::AccountVerification): every turn fails the same
            // way until the person verifies it in the browser, so nothing is retried; the tab shows the link.
            turnErrorRecovers_ = code != ErrorCode::UsageLimit && code != ErrorCode::ModelLimit &&
                code != ErrorCode::RateLimit && code != ErrorCode::AccountVerification;
            problem(std::string(errorCodeName(code)), lastCause_);
        }
        // an error of a turn not open (the one a driver writes as it refuses a line) is dropped: it exits next
        if (checkpoint) {
            state_.continuationPrompt = openPrompt_;
            if (std::find(state_.exhaustedAccounts.begin(), state_.exhaustedAccounts.end(), driverAccount_) ==
                state_.exhaustedAccounts.end()) {
                state_.exhaustedAccounts.push_back(driverAccount_);
            }
            state_.modelLimitPending = modelLimit && !replacementSelected;
            cutWritten();
            state_.openTurn = 0;
            turnAnswered_ = false;
            openPrompt_.clear();
            out_.durable = true;
            retiring_ = true;
            ending_ = "ended at its account's limit, to hand its work on";
            endQuietly(now);    // no further done or output from this provider can dispatch the waiting work
        }
        if (accountLimit && current && phase_ != Phase::Stopping) {
            out_.account = driverAccount_;
            out_.usageLimit = true;
            out_.limitResetAt = e->resetsAt.value_or(0);
            credits_.limitReported(e->resetsAt, driverAccount_);
            if (wasWorking) {
                limitInterrupted_ = true;
            }
        }
        // A rate limit or an overload of the open turn: the wait the provider stated, if it did, holds what the person did
        // not ask for (Credits::throttled; OutOfCredits.tla Throttle).
        if (e->code == ErrorCode::RateLimit && current && phase_ != Phase::Stopping) {
            credits_.throttled(e->resetsAt);
        }
        // The provider not reached, so the login not checked (the drivers' reach.py and reach.ts): no lost login. Not
        // held, never signed out, never noCredential_: the turn's error is one more harness failure, owed a recovery
        // with its backoff (close, owe; Supervisor.tla, an error of code ""), and the health check says "can't reach".
        if (e->code == ErrorCode::Unreachable) {
            unreachable_ = lastCause_;
        }
        if (e->code == ErrorCode::NoCredential) {
            out_.account = driverAccount_;
            out_.signedIn = false;
            // It ends the open turn, if any, and exits (protocol rule 11): nothing more is written to it, and no
            // driver is started again until the person's next prompt.
            held_ = true;
            creditsHold_ = false;
            noCredential_ = true;
            signInHeld_ = true;
            signInAccount_ = driverAccount_.empty() ? config_.account : driverAccount_;
            ending_ = "its harness had no login it can use";
            if (phase_ == Phase::Idle) {
                endQuietly(now);
            }
        }
    } else if (const auto* agents = std::get_if<ChildAgents>(&message)) {
        childAgents_ = agents->count;
        childLabels_ = agents->labels;
        childModels_ = agents->models;
        childEfforts_ = agents->efforts;
        if (open != 0 && agents->count > 0 && !turnErrored_) {
            markTurnAnswered();
        }
    } else if (const auto* busy = std::get_if<Busy>(&message)) {
        harnessBusy_ = busy->busy;
    } else if (const auto* goal = std::get_if<GoalReport>(&message)) {
        out_.goals.push_back(*goal);    // the hub's alone (Hub::goalReported): nothing of the turn changes
    } else if (const auto* n = std::get_if<SessionName>(&message)) {
        out_.harnessName = n->text;     // the hub's alone (Hub::harnessNamed): nothing of the turn changes
    } else if (const auto* c = std::get_if<Compaction>(&message)) {
        // The harness compacts the AI's context (docs/compaction.md; models/Compaction.tla): its start shows the
        // "Compacting…" bubble (compacting(), in memory); its end, ok, stores one compaction entry, which the window
        // draws in that bubble's place as "Compacted"; a failed end is logged and shows nothing (a failure is never a
        // transcript item). A second start while one is open is the same compaction (AtMostOne); an end with none open
        // is still one compaction, stored once. The AI's text gathered before it goes in first, so the entry stands
        // below what the AI said before the compaction.
        if (c->start) {
            compacting_ = true;
        } else {
            compacting_ = false;
            if (c->ok) {
                flush();
                effect(Effect::What::Compacted, "Context compacted.", open);
            } else {
                out_.notes.push_back(config_.name + "'s harness reported a compaction that failed; nothing is shown");
            }
        }
    } else if (const auto* w = std::get_if<Wake>(&message)) {
        // The driver's harness has work for the AI with no turn open (its sub-agents finished): the next turn is
        // opened for it, ahead of anything waiting. One that crosses a send on the way (a turn open, or the driver not
        // idle) is dropped: the driver gives that turn what it held (docs/driver-protocol.md, "Waking the AI").
        // models/RpcWake.tla, SReadWith("idle"): OneTurn and Woken; nothing waits on anyone remembering to check back
        // (docs/policy.md, "Nothing depends on remembering").
        // The driver's harness has work for the AI with no turn open (its sub-agents finished): the next turn is
        // opened for it, ahead of anything waiting. One that crosses a send on the way (a turn open, or the driver not
        // idle) is dropped: the driver gives that turn what it held (docs/driver-protocol.md, "Waking the AI").
        // models/RpcWake.tla, SReadWith("idle"): OneTurn and Woken; nothing waits on anyone remembering to check back
        // (docs/policy.md, "Nothing depends on remembering").
        // While the credits are held (creditsHeld: outHeld() for a 5h/weekly reset time, or throttleHeld() for a
        // provider's stated wait), the wake is kept and sent once the wait passes (tick; OutOfCredits.tla Arrive,
        // Deliver, HeldDeliversAfterWait).
        if (creditsHeld() ? wakeable(w->prompt, true) : wakeable(w->prompt)) {
            if (creditsHeld()) {
                heldWake_ = w->prompt;
            } else {
                // No notice: the wake is the system's, not a word anyone said, so the transcript shows only the AI's
                // turn.
                putFirst(w->prompt);
                wakeNext_ = true;
            }
        }
    } else if (std::holds_alternative<Unknown>(message) || std::holds_alternative<AskSecret>(message)) {
        // a kind this version does not know: skipped; an ask for a secret is the server's (Drivers), not the turn's
    } else if (open == 0 || turnOf(message) != open) {
        end(brokeProtocol("wrote " + kindOf(message) + " for turn " + std::to_string(turnOf(message)) + (open == 0
            ? std::string(" with no turn open") : " while turn " + std::to_string(open) + " is open")), now);
    } else if (open == silentTurn_ && (std::holds_alternative<Text>(message) || std::holds_alternative<TextEnd>(message) ||
                                       std::holds_alternative<Tool>(message))) {
        // What the harness says of the blank slate's goal clear ("Goal cleared.") is no reply of the AI's.
    } else if (const Text* t = std::get_if<Text>(&message)) {
        const bool hasNonSpace = std::any_of(t->delta.begin(), t->delta.end(), [](char c) {
            return c != ' ' && c != '\t' && c != '\n' && c != '\r';
        });
        // Text that reaches nexus before the harness confirms the person's latest message (a reply already under way,
        // or a background turn that began before it) streams as the AI's reply, with no notice of the server's own
        // (AGENTS.md "The server writes nothing of its own into a conversation"; Glenn, 2026-12-07, of "This reply
        // arrived while your latest message was still awaiting confirmation.": "I don't want to see this").
        if (hasNonSpace && !turnErrored_) {
            markTurnAnswered();
        }
        gathered_ += t->delta;
        // Gathered text past the entry limit goes into the session in whole entries now, so that a driver that never
        // ends its block holds no more than one entry here.
        while (gathered_.size() > config_.maxEntryBytes) {
            const std::size_t cut = cutAt(gathered_, config_.maxEntryBytes);
            effect(Effect::What::Reply, gathered_.substr(0, cut), open);
            out_.effects.back().continues = continuing_;
            continuing_ = true;     // the block goes on in the next entry
            gathered_.erase(0, cut);
        }
    } else if (std::holds_alternative<TextEnd>(message)) {
        flush();
    } else if (const Tool* tool = std::get_if<Tool>(&message)) {
        if (!turnErrored_) {
            markTurnAnswered();
        }
        flush();
        std::string line = tool->name + ": " + tool->summary;
        line.resize(cutAt(line, config_.maxEntryBytes));
        effect(Effect::What::Tool, std::move(line), open);
    } else if (const Done* done = std::get_if<Done>(&message)) {
        flush();
        if (done->outcome == Outcome::Stopped) {
            effect(Effect::What::Stopped, "Stopped.", open);
        }
        if (done->sessionCostUsd) {
            out_.sessionCostUsd = done->sessionCostUsd;
            sessionUsage_.costUsd = done->sessionCostUsd;
        }
        if (done->usage && !sawSessionUsageTokens_) {
            sessionUsage_.inputTokens += done->usage->input.value_or(0);
            sessionUsage_.outputTokens += done->usage->output.value_or(0);
            sessionUsage_.cacheReadTokens += done->usage->cacheRead.value_or(0);
            sessionUsage_.cacheWriteTokens += done->usage->cacheWrite.value_or(0);
            sessionUsage_.hasTokens = true;
        }
        // A turn answered with no error: the credits are back, and the bubble goes (OutOfCredits.tla Answered).
        if (done->outcome == Outcome::Ok && !turnErrored_) {
            markTurnAnswered(true);
        }
        // On a normal turn boundary the person may have sent several corrections.
        // Give a steering harness the waiting batch at once, using the same size and goal
        // boundaries as a nudge. A stop or failed turn retains its recovery semantics.
        if (done->outcome == Outcome::Ok && !turnErrored_ && phase_ == Phase::Working &&
                driverSteers_ && queue_.size() > 1 && !joinNext_) {
            joinNext_ = "\n\n";
        }
        close(now);
        // A turn the blank slate stopped: sub-agents or background work its harness still reports outlive it, and are
        // stopped as a stop with no turn open stops them (blankSlate).
        if (std::exchange(blankTurn_, 0) == open && open != 0 && phase_ == Phase::Idle && state_.openTurn == 0 &&
                (childAgents_ != 0 || harnessBusy_)) {
            command(Command::Kind::Write, {}, encode(Stop{open}).line);
        }
    }
}

// The steering lines (queue, settled), and the rules they put on the rest of a turn: nothing of the turn after its
// settled but its done, and no done before settled from a driver that named it. True when the message was handled
// here. Models: models/Steering.tla Receive (SoundQueue, ServerKeptRules).
bool Supervisor::steering(const DriverMessage& message, std::uint64_t open, Millis now) {
    const std::string turnText = open == 0 ? std::string(" with no turn open") : " while turn " +
        std::to_string(open) + " is open";
    if (const Queue* q = std::get_if<Queue>(&message)) {
        if (!driverSteers_ && !driverFollowsUp_) {
            end(brokeProtocol("wrote queue, though its hello named neither steer nor follow-up"), now);
        } else if (open == 0 || q->turn != open) {
            end(brokeProtocol("wrote queue for turn " + std::to_string(q->turn) + turnText), now);
        } else if (settled_) {
            end(brokeProtocol("wrote queue for turn " + std::to_string(open) + " after its settled"), now);
        } else {
            // Each id one written into this turn as that kind, and not one the harness already took in: an id leaves
            // the queue only when it is taken in.
            auto sound = [this](const std::vector<std::uint64_t>& ids, bool followUp) -> std::string {
                for (const std::uint64_t id : ids) {
                    const auto w = std::find_if(written_.begin(), written_.end(), [&](const Written& x) {
                        return x.id == id && x.followUp == followUp;
                    });
                    if (w == written_.end()) {
                        return "reported " + std::string(followUp ? "follow-up " : "steer ") + std::to_string(id) +
                            ", which the server did not write into turn " + std::to_string(state_.openTurn) +
                            " as one";
                    }
                    if (taken(id)) {
                        return "reported " + std::string(followUp ? "follow-up " : "steer ") + std::to_string(id) +
                            " again after its harness took it in";
                    }
                }
                return {};
            };
            std::string bad = sound(q->steer, false);
            if (bad.empty()) {
                bad = sound(q->followUp, true);
            }
            if (!bad.empty()) {
                end(brokeProtocol(bad), now);
            } else {
                reported_ = *q;
                everReported_.insert(q->steer.begin(), q->steer.end());
                everReported_.insert(q->followUp.begin(), q->followUp.end());
            }
        }
        return true;
    }
    if (const Settled* st = std::get_if<Settled>(&message)) {
        if (!driverSettles_) {
            end(brokeProtocol("wrote settled, though its hello did not name settled"), now);
        } else if (open == 0 || st->turn != open) {
            end(brokeProtocol("wrote settled for turn " + std::to_string(st->turn) + turnText), now);
        } else if (settled_) {
            end(brokeProtocol("wrote a second settled for turn " + std::to_string(open)), now);
        } else {
            settled_ = true;
        }
        return true;
    }
    const Error* error = std::get_if<Error>(&message);
    const std::uint64_t turn = error != nullptr ? error->turn.value_or(0) : turnOf(message);
    if (open == 0 || turn != open) {
        return false;
    }
    if (settled_ && !std::holds_alternative<Done>(message)) {
        end(brokeProtocol("wrote " + kindOf(message) + " for turn " + std::to_string(open) + " after its settled, "
            "where only its done may follow"), now);
        return true;
    }
    if (std::holds_alternative<Done>(message) && driverSettles_ && !settled_) {
        end(brokeProtocol("wrote done for turn " + std::to_string(open) + " before its settled"), now);
        return true;
    }
    return false;
}

bool Supervisor::taken(std::uint64_t id) const {
    return everReported_.contains(id) &&
        std::find(reported_.steer.begin(), reported_.steer.end(), id) == reported_.steer.end() &&
        std::find(reported_.followUp.begin(), reported_.followUp.end(), id) == reported_.followUp.end();
}

// How many written into the open turn the harness has not taken in: what the turn may hold at once (kMaxQueued, the
// most a queue line names). One taken in makes room for the next (models/Steering.tla InTurn).
std::size_t Supervisor::untaken() const {
    return static_cast<std::size_t>(std::count_if(written_.begin(), written_.end(), [this](const Written& w) {
        return !taken(w.id);
    }));
}

// What the harness has not taken in of what was written into the open turn, with each one's age: the driver holds it
// (Emma, 2026-12-02: mail held behind running sub-agents while pending said "Waiting 0").
std::vector<std::pair<std::string, std::optional<Millis>>> Supervisor::held(Millis now) const {
    std::vector<std::pair<std::string, std::optional<Millis>>> out;
    for (const Written& w : written_) {
        if (taken(w.id)) {
            continue;
        }
        std::optional<Millis> age;
        if (const auto at = writtenAt_.find(w.id); at != writtenAt_.end()) {
            age = now > at->second ? now - at->second : 0;
        }
        out.emplace_back(w.text, age);
    }
    return out;
}

// At the turn's done: each written into it that the harness never took in waits again, first, in the order written
// (models/Steering.tla Close, NeverLost).
void Supervisor::giveBack() {
    // A turn the blank slate stopped (blankTurn_; Glenn, 2026-12-10: "stop clears queued prompts" / "its a blank
    // slate. tabula rasa."): what was written into it and never taken in is dropped as the queue is, the person's
    // steers, a goal's command and another AI's message with it, that message's sender told (peerDropped;
    // sync::keptByStop is false; models/StopGrey.tla BlankSlate, StopClearsQueue, DroppedTold).
    if (blankTurn_ != 0 && blankTurn_ == state_.openTurn) {
        std::erase_if(written_, [this](const Written& w) {
            const bool peer = peerWritten_.count(w.id) != 0 || sync::busPrompt(w.text);
            const bool drop = !taken(w.id) && !sync::keptByStop(peer);
            if (drop && peer) out_.peerDropped.push_back(w.text);     // never silently: its sender is told
            return drop;
        });
    }
    // While the AI is stopped, the person's own words given back go first, in their own order, and open the next
    // turn (personNext_); everything else given back (another AI's message, a goal's command) stays held behind them
    // (models/StopGrey.tla NoTurnWhileStopped, GiveBack). Not stopped: in the order written, as before.
    const bool stopped = stoppedNow();
    std::vector<const Written*> order;
    for (const Written& w : written_)
        if (!taken(w.id) && (!stopped || w.person)) order.push_back(&w);
    const std::size_t persons = stopped ? order.size() : 0;
    if (stopped)
        for (const Written& w : written_)
            if (!taken(w.id) && !w.person) order.push_back(&w);
    std::vector<std::string> back;
    std::vector<std::uint64_t> goals;
    for (const Written* w : order) {
        if (w->goalCommand) goals.push_back(back.size());
        back.push_back(w->text);
        if (peerWritten_.count(w->id) != 0) {
            peerWaiting_.push_back(w->text);
            if (peerWaiting_.size() > kPeerWaiting) peerWaiting_.pop_front();
        }
    }
    const bool personFirst = stopped ? persons != 0 : !order.empty() && order.front()->person;
    if (!back.empty()) {
        for (auto& pos : state_.waitingGoals) pos += back.size();
        state_.waitingGoals.insert(state_.waitingGoals.begin(), goals.begin(), goals.end());
        state_.waiting.insert(state_.waiting.begin(), std::make_move_iterator(back.begin()),
            std::make_move_iterator(back.end()));
        // What goes first now is what the harness did not take in. The person's own words, written into the turn
        // before the stop, go as their queue does (the next turn's prompt, started at once: models/TurnStop.tla);
        // another AI's message written into it is held while the AI is stopped (deliverable).
        personNext_ = personFirst;
        out_.durable = true;
    }
    clearSteering();
}

// The turn is cut: what was written into it and not known taken in is cut with it, never written again
// (models/Steering.tla Exited, CutOnlyOnExit). A turn the blank slate stopped (blankTurn_: the person's stop or restart)
// that is cut rather than done (its driver missed the stop's deadline, or exited first: restartCut, exited, end) drops
// another AI's message written into it and never taken in, as giveBack drops it at a done: handed to the hub in
// peerDropped, so its sender is told DROPPED and never reads DELIVERED (models/StopGrey.tla DroppedTold).
void Supervisor::cutWritten() {
    const bool blank = blankTurn_ != 0 && blankTurn_ == state_.openTurn;
    std::size_t lost = 0;
    for (const Written& w : written_) {
        if (taken(w.id)) continue;
        ++lost;
        if (blank && (peerWritten_.count(w.id) != 0 || sync::busPrompt(w.text)) && !sync::keptByStop(true))
            out_.peerDropped.push_back(w.text);     // never silently: its sender is told
    }
    if (lost != 0) {
        effect(Effect::What::Cut, plural(lost, "message", "messages") + " written into the turn may not have reached " +
            config_.name + "; send again what you still want it to have.", state_.openTurn);
    }
    clearSteering();
}

void Supervisor::clearSteering() {
    written_.clear();
    writtenAt_.clear();
    peerWritten_.clear();
    reported_ = Queue{};
    everReported_.clear();
    settled_ = false;
}

Output Supervisor::steer(const std::string& text, Millis now, bool goalCommand, bool person) {
    lastNow_ = now;
    return into(text, false, now, person, goalCommand);
}

Output Supervisor::followUp(const std::string& text, Millis now) {
    lastNow_ = now;
    return into(text, true, now);
}

Output Supervisor::bus(const std::string& text, Millis now) {
    lastNow_ = now;
    // Available or off duty (docs/coming-back.md): never into a turn the AI is in; it waits for the next.
    const bool onDuty = !config_.presence || config_.presence() == sync::Duty::On;
    // Stopped (stoppedNow): never into a turn either, the person's own queued one included; it waits for them.
    if (phase_ == Phase::Working && driverSteers_ && state_.waiting.empty() && onDuty && !stoppedNow()) {
        return into(text, false, now, false);
    }
    return prompt(text, now, false, false, true);
}

// Into the open turn when the driver takes that kind and the turn is open, not stopping and not settled, and it holds
// fewer than kMaxQueued the harness has not taken in (models/Steering.tla Steer, CanSteer, InTurn); otherwise a prompt
// for the next turn, which waits however many wait already. A message the person writes is never refused for count or
// size.
// A message that is not the person's is another AI's (bus): peer talk (models/PeerTalk.tla).
Output Supervisor::into(const std::string& text, bool followUp, Millis now, bool person, bool goalCommand) {
    const bool peer = !person;
    const bool takes = followUp ? driverFollowsUp_ : driverSteers_;
    if (phase_ == Phase::Working && takes && !settled_ && untaken() < kMaxQueued) {
        const std::uint64_t id = nextWritten_;
        const Encoded line = followUp ? encode(FollowUp{state_.openTurn, id, text})
                                      : encode(driver::Steer{state_.openTurn, id, text, goalCommand, person});
        if (!line.error.empty()) {
            effect(Effect::What::Notice, "A message to " + config_.name + " was not sent: " + sentence(line.error));
            return finish();
        }
        ++nextWritten_;
        // Taken in now: the AI's block still growing closes here, so the person's entry stands below every word of the
        // reply shown so far, and the reply after it flows below (Glenn, 2026-11-30; models/SteerPlace.tla Placed).
        // The text after it goes on that block (Effect::continues), so a window that hides the message draws one text.
        flush(true);
        // The person's message makes the turn theirs from here; another AI's leaves its mark as it was, and stands
        // with the turn: peer talk in a peer turn, shown in the person's (models/PeerTalk.tla Join, PeerSteer).
        if (!peer) peerTurn_ = false;
        effect(Effect::What::Prompt, text, state_.openTurn);
        out_.effects.back().peer = peer && peerTurn_;
        written_.push_back(Written{id, followUp, text, goalCommand, person && !goalCommand});
        writtenAt_[id] = now;
        if (peer) peerWritten_.insert(id);
        command(Command::Kind::Write, {}, line.line);
        if (!person) {
            out_.busWritten.push_back(text);
            if (std::string id = sync::busHeaderId(text); !id.empty()) out_.busIds.push_back(std::move(id));
        }
        return finish();
    }
    if (!followUp && phase_ == Phase::Working && !driverSteers_) {
        effect(Effect::What::Notice, config_.name + "'s driver does not take a message into a turn that runs (its "
            "hello names no \"steer\"), so this one waits for the next turn.");
        out_.effects.back().logOnly = true;     // nothing is lost: it goes at the next turn (AGENTS.md)
    }
    return prompt(text, now, person, goalCommand, peer);
}

Output Supervisor::refused(const std::string& cause, Millis now) {
    lastNow_ = now;
    if (phase_ != Phase::None && phase_ != Phase::Ending) {
        end(config_.name + "'s driver wrote a line the server refused (" + cause + "), so it was ended. Fix the "
            "driver: each line it writes must be one message of docs/driver-protocol.md.", now);
    }
    advance(now);
    return finish();
}

Output Supervisor::closed(const std::string& what, Millis now) {
    lastNow_ = now;
    if (phase_ == Phase::Starting && !limitRefusal_.empty()) {
        end(std::exchange(limitRefusal_, {}), now);
    } else if (phase_ != Phase::None && phase_ != Phase::Ending) {
        end(config_.name + "'s driver closed its " + what + " while it ran, so it was ended. A driver keeps its "
            "standard input and output open until it exits.", now);
    }
    advance(now);
    return finish();
}

Output Supervisor::exited(const std::string& how, Millis now) {
    lastNow_ = now;
    // The sub-agents its harness reported ran inside it, so they ended with it: by nexus when nexus ended the driver,
    // else with the harness, which ended by itself (nexus saw it end, not how each of them stood).
    // The sub-agents its harness reported: the driver's exit is the only observation of them, which is no evidence of
    // how each one stood, so each is unknown, with what nexus did.
    if (childAgents_ != 0 && phase_ != Phase::None) {
        const std::string at = sync::utcOf(config_.wallMs ? config_.wallMs() : 0);
        const std::string fate = phase_ == Phase::Ending
            ? "nexus ended its driver at " + at + "; outcome unknown"
            : "its driver exited by itself at " + at + "; outcome unknown";
        std::vector<std::string> lines;
        for (const auto& label : childLabels_)
            lines.push_back("sub-agent or task \"" + label + "\" of your harness: " + fate);
        if (childAgents_ > childLabels_.size()) {
            const std::size_t unnamed = childAgents_ - childLabels_.size();
            lines.push_back(std::to_string(unnamed) + (unnamed == 1 ? " unnamed sub-agent or task" :
                            " unnamed sub-agents or tasks") + " of your harness: " + fate);
        }
        noteEndedWork(std::move(lines));
    }
    // A notice written to this driver and not confirmed by it: sent again with the next send, labelled.
    if (state_.endedWorkTurn != 0) resendEndedWork(2);
    if (state_.driverLive) {
        state_.driverLive = false;      // nexus saw it end: a restart now owes no "unknown" for it
        out_.durable = true;
    }
    childAgents_ = 0;
    childLabels_.clear();
    childModels_.clear();
    childEfforts_.clear();
    harnessBusy_ = false;
    heldWake_.reset();
    compactionCleared("its driver ended");
    if (phase_ == Phase::None) {
        return finish();
    }
    // How it ended, for whoever asks why the AI is down (nexus_bus_status who): set before abandon, which is the
    // server's word on a driver that ended with nobody ending it.
    lastEnd_ = Ended{how, phase_ != Phase::Ending ? std::string("it ended by itself, with nobody ending it")
                                                  : ending_.empty() ? std::string("ended by nexus") : ending_};
    if (phase_ == Phase::Stopping && restartEnd_) {
        // It exited while the person's restart stopped its turn: ended for the restart, never a crash, no recovery owed,
        // what was written into the turn and never taken in dropped, another AI's message's sender told
        // (restartCutTurn; models/Supervisor.tla RestartExitCut).
        restartCutTurn("This turn was ended by the restart: its driver " + how + " before the turn's end.");
        lastEnd_.why = "ended by the person's restart";
    } else if (phase_ != Phase::Ending) {
        abandon(limitRefusal_.empty() ? config_.name + "'s driver " + how + "." : std::exchange(limitRefusal_, {}), now);
    }
    limitRefusal_.clear();
    // The driver the person's restart is ending (its stopped turn's driver, gone however it went) is no failed start.
    const bool counted = !finished_ && !held_ && !down_ && !retiring_ && !relaunch_;
    restartEnd_ = false;
    if (counted) {
        ++failed_;
    }
    phase_ = Phase::None;
    stage_ = Stage::None;
    finished_ = false;
    noCredential_ = false;
    gathered_.clear();
    continuing_ = false;
    driverAccount_.clear();
    driverCwd_.clear();
    driverLimited_ = false;
    driverReads_.clear();
    driverKeepsOut_.clear();
    driverModel_.clear();
    driverEffort_.clear();
    driverSteers_ = false;
    driverFollowsUp_ = false;
    driverSettles_ = false;
    retiring_ = false;
    staleBuild_ = false;
    deadline_.reset();
    if (counted && failed_ >= config_.maxFailedStarts) {
        const std::string fix = lastFix_.empty()
            ? "Check the driver configured in " + config_.configured + ", and run " + quoted(config_.command) +
              " by hand to see what it says."
            : sentence(lastFix_);
        effect(Effect::What::Notice, "nexus stopped starting " + config_.name + "'s driver after " +
            std::to_string(failed_) + " failed starts in a row. The last: " +
            sentence(lastCause_.empty() ? lastFailure_ : lastCause_) + " " + fix + " Your next prompt to " +
            config_.name + " tries again.");
        problem("starts-held", lastCause_.empty() ? lastFailure_ : lastCause_);
        held_ = true;
        creditsHold_ = false;
    }
    advance(now);
    return finish();
}

bool Supervisor::wakeable(const std::string& prompt, bool allowCreditsHold) const {
    // Never while the person has the AI stopped: a harness's own wake opens no turn (the driver gives the next turn
    // what it held), and a wake kept through a credits hold waits for the person (models/StopGrey.tla).
    return !stoppedNow() && phase_ == Phase::Idle && state_.openTurn == 0 && state_.waiting.empty() &&
        state_.continuationPrompt.empty() && (!held_ || (allowCreditsHold && creditsHeldOnly())) && !down_ &&
        config_.here && config_.present && encode(sendOf(state_.nextTurn, prompt)).error.empty();
}

Output Supervisor::stoppedSeen(Millis now) {
    lastNow_ = now;
    // finish() keeps lastStopped_; a stop ended since (the person's prompt in another session of the AI): what was
    // held here goes on.
    if (lastStopped_ && !stoppedNow()) {
        lastStopped_ = false;
        advance(now);
    }
    return finish();
}

Output Supervisor::presenceSeen(Millis now) {
    lastNow_ = now;
    const auto duty = config_.presence ? config_.presence() : sync::Duty::On;
    if (duty != std::exchange(lastDuty_, duty)) advance(now);
    return finish();
}

Output Supervisor::tick(Millis now) {
    lastNow_ = now;
    liftCreditsHold();
    // A wake kept through a stated wait or 5h limit hold goes once nothing holds the account (OutOfCredits.tla
    // Deliver), as it would have when it came; until the AI is at rest for it, it stays kept, and the next turn sent
    // takes it.
    if (heldWake_ && !creditsHeld() && wakeable(*heldWake_)) {
        if (credits_.shown().resetAt != 0) {
            lastWokeResetAt_ = std::max(lastWokeResetAt_, credits_.shown().resetAt);
        }
        limitWake_ = false;
        limitInterrupted_ = false;
        putFirst(*std::exchange(heldWake_, std::nullopt));
        wakeNext_ = true;
        advance(now);
        return finish();
    }
    if (tryLimitWake()) {
        if (credits_.shown().resetAt != 0) {
            lastWokeResetAt_ = std::max(lastWokeResetAt_, credits_.shown().resetAt);
        }
        limitWake_ = false;
        if (turnErrored_ && limitErrored_) {
            turnErrored_ = false;
            limitErrored_ = false;
        }
        if (state_.waiting.empty() || !isServerPrompt(state_.waiting.front())) {
            putFirst(kInterruptedPrompt);
            tellInterrupted(limitWhy());
        }
        out_.durable = true;
        advance(now);
        return finish();
    }
    if (!deadline_ || now < *deadline_) {
        // No phase deadline has passed: a recovery owed, or else the end of the recoveries' window, in its turn.
        if (const std::optional<Millis> at = recoveryDue(); at && now >= *at) {
            recover(now);
        } else if (const std::optional<Millis> end = forgetDue(); end && now >= *end) {
            recoveries_ = 0;
        }
        return finish();
    }
    if (phase_ == Phase::Starting && !limitRefusal_.empty()) {
        end(std::exchange(limitRefusal_, {}), now);
    } else if (phase_ == Phase::Starting) {
        end(config_.name + "'s driver did not say hello within " + secondsText(config_.timing.hello) + ", so it was "
            "ended. Check that " + quoted(config_.command) + " is a nexus driver (docs/driver-protocol.md).", now);
    } else if (phase_ == Phase::Stopping && restartEnd_) {
        restartCut(now);
    } else if (phase_ == Phase::Stopping) {
        end(config_.name + "'s driver did not end the stopped turn within " + secondsText(config_.timing.stop) +
            ", so it was ended.", now);
    } else if (phase_ == Phase::Ending && stage_ == Stage::Closed) {
        command(Command::Kind::Terminate);
        stage_ = Stage::Termed;
        deadline_ = now + config_.timing.termGrace;
    } else if (phase_ == Phase::Ending && stage_ == Stage::Termed) {
        command(Command::Kind::Kill);
        stage_ = Stage::Killed;
        deadline_.reset();
    }
    advance(now);
    return finish();
}

Output Supervisor::shutdown(Millis now) {
    lastNow_ = now;
    if (down_) {
        return finish();
    }
    down_ = true;
    ending_ = "nexus-server stopped";
    // A restart under way ended the turn it stopped for the person, so the next server tells the AI nothing of it
    // (models/Supervisor.tla Shutdown: no mark with re), as the restart's own path tells nothing.
    if ((restartEnd_ || relaunch_) && state_.working) {
        state_.working = false;
        out_.durable = true;
    }
    dropOwed();     // the next server starts with none owed; a turn this cuts is told to go on by its start
    if (phase_ == Phase::None || phase_ == Phase::Ending) {
        return finish();
    }
    if (state_.openTurn != 0) {
        end("nexus-server is stopping, so " + config_.name + "'s driver was ended.", now);
    } else {
        endQuietly(now);    // no turn open: nothing in the session
    }
    return finish();
}

// A compaction left open when its turn or its driver ends: the harness will never say its end, so the bubble goes,
// nothing is stored, and the server log says why (models/Compaction.tla NeverStuck: a start is followed by its end or
// by the end of what it ran in).
void Supervisor::compactionCleared(const char* why) {
    if (!std::exchange(compacting_, false)) return;
    out_.notes.push_back(config_.name + "'s harness started a compaction and never said it ended before " + why +
        "; nothing is shown");
}

void Supervisor::effect(Effect::What what, std::string text, std::uint64_t turn) {
    out_.effects.push_back(Effect{what, std::move(text), turn});
    // The AI's text and its tool lines in a peer turn are peer talk; a notice, an error, a stop or a cut never is: what
    // went wrong, and what the person must know, always shows (models/PeerTalk.tla Surfaces).
    out_.effects.back().peer = (what == Effect::What::Reply || what == Effect::What::Tool) && peerTurn();
}

void Supervisor::problem(const std::string& code, const std::string& cause) {
    if (!out_.effects.empty()) {
        out_.effects.back().problemCode = code;
        out_.effects.back().problemCause = cause;
    }
}

void Supervisor::command(Command::Kind kind, std::vector<std::string> argv, std::string line) {
    out_.commands.push_back(Command{kind, std::move(argv), std::move(line)});
}

std::string Supervisor::brokeProtocol(const std::string& what) const {
    return config_.name + "'s driver " + what + ", which breaks the driver protocol, so it was ended. Fix the driver "
        "(docs/driver-protocol.md).";
}

// The open turn's gathered text goes into the session as one entry: receive() keeps it within the entry limit.
// The block still growing goes into the session. It goes on the block the last Reply cut, if one did (continuing_). A
// `cut` leaves the block open: the text gathered after it goes on it, until the driver ends the block (a text-end, a
// tool, the done) and a flush with no cut says so.
Output Supervisor::flushOpen(Millis now) {
    lastNow_ = now;
    if (state_.openTurn != 0 && !gathered_.empty()) {
        flush(true);
    }
    return finish();
}

void Supervisor::flush(bool cut) {
    const auto isAsciiSpace = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    };
    if (!cut && !continuing_ && !gathered_.empty() &&
            std::all_of(gathered_.begin(), gathered_.end(), isAsciiSpace)) {
        gathered_.clear();
        return;
    }
    if (!gathered_.empty()) {
        effect(Effect::What::Reply, std::move(gathered_), state_.openTurn);
        out_.effects.back().continues = continuing_;
        continuing_ = cut;
    } else if (!cut) {
        continuing_ = false;
    }
    gathered_.clear();
}

// The open turn ends without its done. Its prompt is never written again.
// models/Supervisor.tla RestartCut: the turn the person's restart stopped did not end by the stop's deadline. The
// driver is ended for the restart, never as a failure: the text gathered kept, the turn cut with the restart named, no
// crash shown and no recovery owed; the start the restart owes follows the exit. What was written into the turn and
// never taken in is dropped, as the blank slate drops it (restartCutTurn).
void Supervisor::restartCut(Millis now) {
    restartCutTurn("This turn was ended by the restart: its driver did not stop it within " +
        secondsText(config_.timing.stop) + ".");
    ending_ = "ended by the person's restart, its stopped turn not done within the stop's deadline";
    retiring_ = true;
    endQuietly(now);
}

// The turn the person's restart stopped, ended for it (restartCut, exited): the text gathered kept, the turn cut with
// `why`. Nothing written into it and never taken in is given back: the restart is the person's stop, whose blank slate
// drops it, the person's words and another AI's message alike, that message's sender told (cutWritten, peerDropped).
void Supervisor::restartCutTurn(const std::string& why) {
    limitRefusal_.clear();
    flush();
    cutWritten();
    effect(Effect::What::Cut, why, state_.openTurn);
    state_.openTurn = 0;
    turnAnswered_ = false;
    openPrompt_.clear();
    clearContinuation();
    out_.durable = true;
    restartEnd_ = false;
}

void Supervisor::cutOpen() {
    cutWritten();
    effect(Effect::What::Cut, "The reply was cut short. Whether " + config_.name + " got the prompt is unknown; send "
        "it again if you still want an answer.", state_.openTurn);
    state_.openTurn = 0;
    turnAnswered_ = false;
    openPrompt_.clear();
    clearContinuation();
    out_.durable = true;
}

// The driver is gone or going: its gathered text, why, and the open turn cut.
void Supervisor::abandon(const std::string& why, Millis now, const std::string& code, const std::string& cause) {
    limitRefusal_.clear();      // whatever ends the driver ends a refusal that waited
    flush();
    effect(Effect::What::Notice, why);
    problem(code.empty() ? std::string("server") : code, code.empty() ? why : cause);
    lastFailure_ = why;
    ending_ = why;
    crashed_ = true;
    owe(phase_ == Phase::Working, now);
    if (state_.openTurn != 0) {
        cutOpen();
    }
}

void Supervisor::end(const std::string& why, Millis now, const std::string& code, const std::string& cause) {
    abandon(why, now, code, cause);
    endQuietly(now);
}

// End the driver with no turn open: its input closed; TERM and KILL follow on deadlines.
void Supervisor::endQuietly(Millis now) {
    limitRefusal_.clear();
    compactionCleared("its driver is being ended");
    phase_ = Phase::Ending;
    stage_ = Stage::Closed;
    command(Command::Kind::CloseInput);
    deadline_ = now + config_.timing.endGrace;
}

// The open turn's done. A driver with no credential exits next, so it is ended rather than given a prompt.
void Supervisor::close(Millis now) {
    // A turn that ended in an error of its harness's (Stella's resume past the driver's line limit, 2026-11-30) is
    // owed a recovery: told to go on if it was working, not if the person had stopped it.
    if (turnErrored_ && turnErrorRecovers_) {
        owe(phase_ == Phase::Working, now);
    }
    if (!turnErrored_) unreachable_.clear();    // a turn that went well reached the provider
    giveBack();
    compactionCleared("its turn ended");
    state_.openTurn = 0;
    turnAnswered_ = false;
    openPrompt_.clear();
    sawSessionUsageTokens_ = false;
    clearContinuation();
    out_.durable = true;
    phase_ = Phase::Idle;
    deadline_.reset();
    finished_ = true;
    failed_ = 0;
    if (noCredential_) {
        endQuietly(now);
    }
}

void Supervisor::startDriver(Millis now) {
    // The start the person's restart owes is given past the credits' hold alone (restart): it sends nothing. Never past
    // a hold for a sign-in, whatever else holds with it (creditsHeldOnly; Supervisor.tla StartDriver, AdminNeverPastSignIn).
    if (phase_ != Phase::None || !(deliverable() || relaunch_) || (held_ && !(relaunch_ && creditsHeldOnly())) || down_ ||
            !config_.here || !config_.present) {
        return;
    }
    if (std::exchange(relaunch_, false)) {  // the person's restart owed this start (restart; Supervisor.tla StartDriver)
        ++relaunchStarts_;
        relaunchStarting_ = true;
    }
    restartEnd_ = false;
    childAgents_ = 0;
    childLabels_.clear();
    childModels_.clear();
    childEfforts_.clear();
    harnessBusy_ = false;
    endAfterStop_ = false;      // a fresh harness: nothing of the stopped one's is left in it
    ending_.clear();
    // A harness resume ID belongs to the account that reported it. A legacy ID with no recorded owner
    // cannot be attributed after an earlier account switch. Seed a fresh session from the Nexus transcript.
    const bool accountChanged = state_.sessionAccount != config_.account;
    const bool dirChanged = !state_.sessionDir.empty() && state_.sessionDir != config_.cwd;
    if (!state_.session.empty() && (accountChanged || dirChanged)) {
        const bool turns = state_.nextTurn > 1;
        if (turns) {
            std::string reason;
            if (accountChanged) {
                reason = state_.sessionAccount ? "The previous harness session belongs to a different account. " :
                    "The previous harness session has no recorded account. ";
            } else {
                reason = config_.name + " now works in " + config_.cwd + ", and the conversation so far was held in " +
                    state_.sessionDir + ", where it cannot be resumed from here: ";
            }
            effect(Effect::What::Notice, reason + config_.name +
                " starts afresh, given a summary of it with the next prompt.");
            // nexus's own housekeeping of the driver: the log has it and the AI's next send carries the summary; the
            // person is shown nothing (AGENTS.md "The server writes nothing of its own into a conversation"; the owner,
            // 2026-12-04: "Plesae don't show me thing s like this").
            out_.effects.back().logOnly = true;
            problem(std::string(kSessionFreshCode), "the harness session cannot be resumed here");     // log only
        }
        state_.session.clear();
        state_.sessionDir.clear();
        state_.sessionAccount.reset();
        state_.summary = state_.summary || turns;
        out_.durable = true;
    }
    std::vector<std::string> argv = config_.command;
    if (!argv.empty()) {        // none configured: the start fails, as no program is configured
        // A queued prompt can start as settings are applied. Bind the argument from the same account we record
        // as the owner of this process, even if the previous resolved command named a different account.
        for (std::size_t i = 1; i + 1 < argv.size(); ++i) {
            if (argv[i] == "--account") {
                argv[++i] = config_.account;
            }
        }
        // No driver runs without the wall but one whose AI is configured admin in ais.json (owner, 2026-11-30: "The
        // rest should be sandboxed"): a --no-sandbox the drivers file's line gives is taken off, and the admin's is
        // added below from the flag alone, never from a name or a line.
        const auto unwalled = std::remove(argv.begin() + 1, argv.end(), std::string("--no-sandbox"));
        if (unwalled != argv.end()) {
            effect(Effect::What::Notice, config_.name + "'s drivers line gives --no-sandbox, and only an AI configured "
                "admin in ais.json runs without the wall, so " + config_.name + " starts inside it. Set \"admin\" for it "
                "in ais.json, or take --no-sandbox off the line.");
            problem("driver-line-no-sandbox", "a drivers line gave --no-sandbox to an AI not configured admin");
            argv.erase(unwalled, argv.end());
        }
        argv.insert(argv.end(), {"--cwd", config_.cwd});
        if (!state_.session.empty()) {
            argv.insert(argv.end(), {"--resume", state_.session});
        }
        // Limited to --cwd: a driver that cannot keep the limit refuses to start rather than run unlimited (an
        // older one refuses the argument it does not know), so a limited session never runs without it.
        if (config_.limited) {
            argv.insert(argv.end(), {"--limit", "cwd"});
            for (const std::string& d : config_.keepsOut) {
                argv.insert(argv.end(), {"--keep-out", d});
            }
            for (const std::string& d : config_.reads) {
                argv.insert(argv.end(), {"--read-dir", d});
            }
        } else if (config_.admin) {
            // ais.json's admin (accounts::adminFor): no sandbox at all, on every harness (docs/accounts.md "admin").
            argv.emplace_back("--no-sandbox");
        }
        // The session's model and effort, where it has them: the harness starts on them, so no settings line changes
        // them after the start. Claude takes a change after its start as the person's /model and shows it in the
        // conversation, so a driver started again (a handover, a resume) would otherwise look like the person
        // switching models (docs/roadmap.sexp, t-takeover-no-interrupt). A value the drivers file's line gives is
        // replaced, as --account's is.
        auto give = [&argv](const char* name, const std::string& value) {
            if (value.empty()) {
                return;
            }
            for (std::size_t i = 1; i + 1 < argv.size(); ++i) {
                if (argv[i] == name) {
                    argv[i + 1] = value;
                    return;
                }
            }
            argv.insert(argv.end(), {name, value});
        };
        give("--model", config_.model);
        give("--effort", config_.effort);
    }
    const bool named = !argv.empty();
    command(Command::Kind::Start, std::move(argv));
    // Durable before the start is carried out (the step commits first): a server that ends without seeing this driver
    // end leaves the mark, and the next one says what it ran is unknown (the constructor).
    if (!state_.driverLive) {
        state_.driverLive = true;
        out_.durable = true;
    }
    phase_ = Phase::Starting;
    stage_ = Stage::None;
    deadline_ = now + config_.timing.hello;
    finished_ = false;
    noCredential_ = false;
    lastCause_.clear();
    lastFix_.clear();
    driverAccount_ = config_.account;
    driverQuota_.clear();
    driverEmail_ = expectedEmail(config_.command);
    driverCwd_ = config_.cwd;
    driverAdmin_ = config_.admin && !config_.limited;
    driverLimited_ = config_.limited;
    driverKeepsOut_ = config_.limited ? config_.keepsOut : std::vector<std::string>{};
    driverReads_ = config_.limited ? config_.reads : std::vector<std::string>{};
    // Given at the start, above (Supervisor.tla StartDriver: told is the setting); a start naming no program tells none.
    driverModel_ = named ? config_.model : std::string();
    driverEffort_ = named ? config_.effort : std::string();
    driverSteers_ = false;
    driverFollowsUp_ = false;
    driverSettles_ = false;
    retiring_ = false;
    staleBuild_ = false;    // this image's build, and this build's helpers at its hello
}

// The oldest waiting prompt, to an idle driver, as the next turn: durable before the line is written.
void Supervisor::writeNext() {
    if (phase_ != Phase::Idle || !deliverable()) {
        return;
    }
    // A driver the person's restart started past the credits' hold is sent nothing before the reset (restart): the
    // person's own prompt lifts the hold first (prompt), and the reset lifts it (liftCreditsHold).
    if (held_ && creditsHold_) {
        return;
    }
    // The stop has ended, and the person's prompt that ended it has not reached this session yet (the hub ends the stop
    // before it hands the prompt over, and a step between, Drivers::pending's sync, comes here): nothing goes ahead of
    // it. Their prompt opens the turn and what was held follows it (#1272: "Their prompt goes first and the held
    // messages and wakes come after it"). prompt() takes the mark; a stop ended in another session of the AI,
    // stoppedSeen.
    if (lastStopped_ && !stoppedNow()) {
        return;
    }
    // The blank slate's goal clear, with no person's prompt behind it: what else waits goes past it (another AI's
    // message, a wake), and the clear stays first, for the person's next prompt.
    if (pendingClear() && !clearWithPerson_) {
        const std::string clear = std::move(state_.waiting.front());
        state_.waiting.erase(state_.waiting.begin());
        const bool marked = !state_.waitingGoals.empty() && state_.waitingGoals.front() == 0;
        if (marked) state_.waitingGoals.erase(state_.waitingGoals.begin());
        for (auto& pos : state_.waitingGoals) --pos;
        writeNext();
        for (auto& pos : state_.waitingGoals) ++pos;
        if (marked) state_.waitingGoals.insert(state_.waitingGoals.begin(), 0);
        state_.waiting.insert(state_.waiting.begin(), clear);
        return;
    }
    // Off duty: other AIs' messages wait here; the oldest prompt that is not one (the person's, a system prompt) goes
    // ahead of them (models/Ledger.tla NoneWhileOff, PersonAlwaysGoes).
    if (state_.continuationPrompt.empty() && mailHeld() && sync::busPrompt(state_.waiting.front())) {
        const auto next = std::find_if(state_.waiting.begin(), state_.waiting.end(),
                                       [](const std::string& p) { return !sync::busPrompt(p); });
        const auto moved = std::uint64_t(next - state_.waiting.begin());
        std::rotate(state_.waiting.begin(), next, next + 1);
        // Only bus prompts were ahead of it, and none is a goal: its goal mark, if any, is the first and moves with it.
        if (!state_.waitingGoals.empty() && state_.waitingGoals.front() == moved) state_.waitingGoals.front() = 0;
    }
    const std::uint64_t turn = state_.nextTurn;
    bool wake = false;
    bool clearTurn = false;
    bool clearMarked = false;
    // The session's model and effort, where the driver's differ: it applies them from this send on. retire() has
    // ended a driver whose field the session has put back to the harness's default, which this line cannot say, so
    // each field written is one the session has. The hub keeps a setting short and printable, so the line encodes.
    if (driverModel_ != config_.model || driverEffort_ != config_.effort) {
        const driver::Settings settings{driverModel_ != config_.model ? config_.model : std::string(),
            driverEffort_ != config_.effort ? config_.effort : std::string()};
        command(Command::Kind::Write, {}, encode(settings).line);
        driverModel_ = config_.model;
        driverEffort_ = config_.effort;
    }
    // prompt() refused any prompt that does not encode, and a turn number's digits cannot push a prompt within the
    // hub's text limit past the line limit, so this line is always whole.
    // After dropping a harness session, the first send carries the summary before the prompt.
    std::string prefix;
    if (!state_.continuationPrompt.empty()) {
        if (!state_.goalTurn) {
            if (config_.continuationContext) prefix = config_.continuationContext();
            prefix += "[nexus: Continue the unfinished request below from the point where the provider stopped. "
                "Use the recorded replies and tool activity as progress. Check the current workspace or external state "
                "before repeating any operation whose outcome is uncertain. Do not repeat completed work.]\n\n";
            if (config_.returnSummary) prefix = config_.returnSummary(state_.waiting) + prefix;
        }
        openPrompt_ = state_.continuationPrompt;
        peerTurn_ = false;
    } else {
        state_.goalTurn = !state_.waitingGoals.empty() && state_.waitingGoals.front() == 0;
        // The blank slate's goal clear, before the person's prompt: as the person's typed /goal goes, nothing put
        // before it; marked as a goal command where it was so recorded (Codex's).
        clearTurn = pendingClear();
        clearMarked = state_.goalTurn;
        if (clearTurn) state_.goalTurn = true;
        if (!state_.goalTurn && state_.summary && config_.summarize) {
            prefix = config_.summarize(state_.waiting.front());
        }
        openPrompt_ = std::move(state_.waiting.front());
        popWaiting();
        if (clearTurn) {
            openPrompt_.erase(0, kPendingGoalClear.size());
            // The person's prompt it went with is first now: it goes next, stopped or not (deliverable).
            personNext_ = std::exchange(clearWithPerson_, false);
            silentTurn_ = turn;
        }
        // A turn another AI's message opens is peer talk; any other (the person's, a goal's, a wake, a recovery's) is
        // not (models/PeerTalk.tla Open).
        const auto peer = std::find(peerWaiting_.begin(), peerWaiting_.end(), openPrompt_);
        peerTurn_ = peer != peerWaiting_.end();
        if (peerTurn_) peerWaiting_.erase(peer);
        wake = std::exchange(wakeNext_, false);
        if (batchBus()) {
            out_.busWritten.push_back(openPrompt_);
            for (std::string& id : batchIds_) out_.busIds.push_back(std::move(id));
            batchIds_.clear();
        } else if (sync::busPrompt(openPrompt_)) {
            out_.busWritten.push_back(openPrompt_);
            if (std::string id = sync::busHeaderId(openPrompt_); !id.empty()) out_.busIds.push_back(std::move(id));
        }
        // After an interruption the turn opens with the return summary, before anything else, listing what is in
        // flight besides what this turn gives; never on a turn the harness woke itself for, which keeps it for the
        // next (docs/coming-back.md; models/Ledger.tla).
        if (!wake && !state_.goalTurn && config_.returnSummary) prefix = config_.returnSummary(state_.waiting) + prefix;
    }
    if (!state_.goalTurn) state_.summary = false;  // A native operation has no model prompt for the summary.
    // What became of the work of the driver before this one (noteEndedWork): told plainly, ahead of everything else,
    // and kept in the store, with the turn that carries it, until the driver confirms that turn: a crash between this
    // step's commit and the write to the pipe loses nothing (models/EndedWork.tla Write, Confirm).
    if (!state_.goalTurn && !state_.endedWork.empty() && state_.endedWorkTurn == 0) {
        prefix = endedWorkBlock(state_.endedWork, state_.endedWorkId, state_.endedWorkRepeat) + prefix;
        state_.endedWorkTurn = turn;    // kept until the driver confirms this turn (message)
    }
    // Who started its driver again, and why it was down (noteStartedBy): told once, first of all.
    if (!state_.goalTurn && !startedBy_.empty()) prefix = "[nexus: " + std::exchange(startedBy_, std::string()) + "]\n\n" + prefix;
    // Friend availability updates ready for this turn (queued mail, nw-* wakes, sub-agent wakes, continuations, or
    // prompts queued mid-turn), unless this turn already carries a notes block or is a native goal command.
    std::string notes;
    std::uint64_t notesAt = 0;
    const bool carriesNotes = openPrompt_.find(sync::kNotesHeading) != std::string::npos ||
        openPrompt_.starts_with("nexus friend status");
    if (!state_.goalTurn && !carriesNotes && config_.readyFriendNotes) {
        std::string candidate = config_.readyFriendNotes(&notesAt);
        if (!candidate.empty() && encode(sendOf(turn, prefix + openPrompt_ + candidate)).error.empty()) {
            notes = std::move(candidate);
            out_.friendNotesAt = notesAt;
        }
    }
    // A wake's turn that carries friend notes goes as a plain send, since a wake's send takes no prompt. The driver
    // gives a plain send what its wake held, before the prompt (docs/driver-protocol.md, "Waking the AI"), so the
    // wake's own words, which name the same results, are left out and the notes go alone: each sub-agent's result
    // reaches the AI once (models/RpcWake.tla GivenOnce, witness WWakeRepeated). The notes' blank lines go too.
    const auto notesStart = notes.find_first_not_of('\n');
    const bool notesOnly = wake && prefix.empty() && notesStart != std::string::npos && !state_.goalTurn;
    driver::Send send =
        notesOnly ? sendOf(turn, notes.substr(notesStart)) : sendOf(turn, prefix + openPrompt_ + notes);
    send.wake = wake && prefix.empty() && notes.empty() && !state_.goalTurn;
    send.goalCommand = state_.goalTurn && (!clearTurn || clearMarked);
    // Peer talk, as the server decided it (PeerTalk.tla Open): the driver need not read it from the prompt's words, which
    // a return summary or a notice before them hides (rough edge 27, 2026-12-08: Antigravity's silent peer turns).
    send.peer = peerTurn_ && !send.wake && !send.goalCommand;
    command(Command::Kind::Write, {}, encode(send).line);
    // A wake kept through a stated wait or limit recovery is settled once this turn opens.
    heldWake_.reset();
    limitWake_ = false;
    limitInterrupted_ = false;
    state_.nextTurn = turn + 1;
    state_.openTurn = turn;
    turnAnswered_ = false;
    turnErrored_ = false;
    turnErrorRecovers_ = false;
    owed_ = false;          // a turn opens: what was owed is settled, and a failure of this one is owed anew
    owedWork_ = false;
    out_.durable = true;
    phase_ = Phase::Working;
}

// Other AIs' messages that waited together go to the AI in one turn, oldest first, each as it came with the time it
// was sent (Emma, 2026-12-01: a backlog of 27 took 27 turns). openPrompt_ holds the oldest, just taken from the front of
// what waits; each bus message right behind it joins it, while the turn's prompt stays within four of the hub's text
// limit and a protocol line. A prompt that is not another AI's message (the person's, a system prompt) ends the batch:
// nothing is taken out of order (models/BusMail.tla OneTurnForTheBacklog, InOrder).
bool Supervisor::batchBus() {
    if (!sync::busPrompt(openPrompt_) || state_.waiting.empty() || !sync::busPrompt(state_.waiting.front())) {
        return false;
    }
    std::vector<std::string> parts{std::move(openPrompt_)};
    std::size_t size = parts.front().size();
    while (!state_.waiting.empty() && sync::busPrompt(state_.waiting.front()) &&
           size + state_.waiting.front().size() <= 4 * config_.maxEntryBytes) {
        size += state_.waiting.front().size();
        parts.push_back(std::move(state_.waiting.front()));
        popWaiting();
    }
    std::string joined;
    if (parts.size() > 1) {
        joined = std::to_string(parts.size()) + " messages from other AIs waited for you. They are given here together, "
            "oldest first, each with the time it was sent. nexus does not decide whether a later one replaces an "
            "earlier one: each stands as written, unless its own words say otherwise.";
        for (std::size_t i = 0; i < parts.size(); ++i) {
            joined += "\n\n[" + std::to_string(i + 1) + " of " + std::to_string(parts.size()) + "]\n" + parts[i];
        }
    }
    if (parts.size() == 1 || !encode(sendOf(state_.nextTurn, joined)).error.empty()) {
        // One alone, or a batch no line could carry: the oldest goes alone, the rest wait in order.
        for (std::size_t i = parts.size(); i-- > 1;) {
            putFirst(std::move(parts[i]));
        }
        openPrompt_ = std::move(parts.front());
        return false;
    }
    openPrompt_ = std::move(joined);
    batchIds_.clear();
    for (const std::string& part : parts)
        if (std::string id = sync::busHeaderId(part); !id.empty()) batchIds_.push_back(std::move(id));
    return true;
}

// With a driver configured, the AI in ais.json, no turn open, nothing waiting and starting not held back, the
// oldest queued prompt leaves the queue and waits, shown as the person's entry: one per turn. One that cannot be
// written as a protocol line (the hub's text limit keeps every prompt far within the line limit, so only text that is
// not UTF-8) leaves the queue with a notice, and the next is taken in its place.
//
// After takeQueue, the take is joined: the queued prompts, oldest first, leave the queue together as one prompt, joined
// by the join text, while the joined text stays within the hub's text limit (Config::maxEntryBytes; the queue holds any
// number of prompts, each within it). What does not fit is taken the same way next, so each queued prompt still goes
// once and in order. One that cannot be written leaves with its notice, as above.
void Supervisor::take() {
    while (joinNext_ && !config_.command.empty() && state_.openTurn == 0 && state_.waiting.empty() && !held_ &&
           !down_ && config_.here && config_.present && !queue_.empty()) {
        std::string joined;
        std::size_t parts = 0;
        bool goal = false;
        while (!queue_.empty()) {
            const bool nextGoal = !state_.queuedGoals.empty() && state_.queuedGoals.front() == 0;
            if (parts && (goal || nextGoal)) break;
            const std::string& next = queue_.front();
            if (!encode(sendOf(state_.nextTurn, next)).error.empty()) {
                effect(Effect::What::Notice, "A queued prompt to " + config_.name + " was not sent: " +
                    sentence(encode(sendOf(state_.nextTurn, next)).error));
                popQueued(1);
                ++out_.taken;
                continue;
            }
            const std::size_t size = joined.size() + (parts != 0 ? joinNext_->size() : 0) + next.size();
            if (parts != 0 && size > config_.maxEntryBytes) {
                break;
            }
            if (parts != 0) {
                joined += *joinNext_;
            }
            joined += next;
            goal = nextGoal;
            ++parts;
            popQueued(1);
            ++out_.taken;
        }
        if (queue_.empty()) {
            joinNext_.reset();
        }
        if (parts != 0) {
            effect(Effect::What::Prompt, joined);
            if (goal) state_.waitingGoals.push_back(state_.waiting.size());
            state_.waiting.push_back(std::move(joined));
            personNext_ = true;     // waiting was empty: the person's own, first (deliverable)
            out_.durable = true;
        }
    }
    if (queue_.empty()) {
        joinNext_.reset();
    }
    while (!config_.command.empty() && state_.openTurn == 0 && state_.waiting.empty() && !held_ && !down_ &&
           config_.here && config_.present && !queue_.empty()) {
        const bool goal = !state_.queuedGoals.empty() && state_.queuedGoals.front() == 0;
        std::string text = std::move(queue_.front());
        popQueued(1);
        ++out_.taken;
        const Encoded line = encode(sendOf(state_.nextTurn, text));
        if (!line.error.empty()) {
            effect(Effect::What::Notice, "A queued prompt to " + config_.name + " was not sent: " +
                sentence(line.error));
            continue;
        }
        effect(Effect::What::Prompt, text);
        if (goal) state_.waitingGoals.push_back(state_.waiting.size());
        state_.waiting.push_back(std::move(text));
        personNext_ = true;         // waiting was empty: the person's own, first (deliverable)
        out_.durable = true;
    }
}

// With no turn open, a driver started under an account that is no longer the session's is ended quietly: the next one
// starts under the session's account. So is one started in a directory that is no longer the session's, or any while
// the session's instance is on another machine, or one started under another limit than the session's now (limited or
// not, or limited keeping out other directories). So is one told a model or effort the session has since put back to
// the harness's default, which a settings line cannot say: the next one starts on the defaults. So is any while the
// AI is not in ais.json. A turn open runs to its end first: so does one whose account's login changed (its email, on a
// reload), which is never stopped for it (Glenn, 2026-11-30: "We aim not to interrupt AIs").
void Supervisor::retire(Millis now) {
    // The turn the person's restart stopped has ended: its driver goes, and the start the restart owes follows.
    if (phase_ == Phase::Idle && std::exchange(restartEnd_, false)) {
        endAfterStop_ = false;
        retiring_ = true;
        ending_ = "ended by the person's restart, to start again on the files as they are now";
        endQuietly(now);
        return;
    }
    if (phase_ == Phase::Idle && std::exchange(endAfterStop_, false)) {
        retiring_ = true;
        ending_ = "ended after the person's stop, to clear its harness's own tasks and timers";
        endQuietly(now);
        return;
    }
    const bool changedIdentity = driverEmail_ != expectedEmail(config_.command);
    const bool cleared = (!driverModel_.empty() && config_.model.empty()) ||
        (!driverEffort_.empty() && config_.effort.empty());
    if (phase_ == Phase::Idle && (driverAdmin_ != (config_.admin && !config_.limited) || changedIdentity || driverAccount_ != config_.account || driverCwd_ != config_.cwd || !config_.here ||
                                  driverLimited_ != config_.limited ||
                                  (driverLimited_ && (driverKeepsOut_ != config_.keepsOut || driverReads_ != config_.reads)) || !config_.present ||
                                  cleared)) {
        retiring_ = true;
        ending_ = "retired at idle: its account, place, sandbox, login or settings changed";
        endQuietly(now);
    }
}

// A send of turn `turn`.
driver::Send Supervisor::sendOf(std::uint64_t turn, const std::string& prompt) const {
    return driver::Send{turn, prompt};
}

// What follows every event: the oldest queued prompt taken at a turn's end, a driver under an old account ended, a
// driver started for a waiting prompt, or the prompt written to an idle one.
void Supervisor::advance(Millis now) {
    // models/Supervisor.tla DropOwed: a start the person's restart owes, with no driver alive, that cannot be given is
    // dropped and said as a failed start, never left to wait (it would hold every swap).
    if (relaunch_ && phase_ == Phase::None && ((held_ && !creditsHeldOnly()) || !restartCannotStart().empty())) {
        relaunch_ = false;
        const std::string cannot = restartCannotStart();
        const std::string why = !cannot.empty() ? cannot
            : signInHeld_ || noCredential_ ? std::string("its harness has no login it can use: sign in, then prompt it")
            : std::string("starting it is held back");
        restartFailed_ = why;
        effect(Effect::What::Notice, config_.name + "'s restart could not start its driver: " + why + ".");
    }
    if (state_.modelLimitPending || awaitingRotation() ||
        (!state_.continuationPrompt.empty() && config_.command.empty())) {
        // Held, the start the person's restart owes is still given: it opens no turn, and what is held stays held
        // (Supervisor.tla AdvanceAll).
        if (relaunch_) startDriver(now);
        return;
    }
    liftCreditsHold();
    if (tryLimitWake()) {
        if (credits_.shown().resetAt != 0) {
            lastWokeResetAt_ = std::max(lastWokeResetAt_, credits_.shown().resetAt);
        }
        limitWake_ = false;
        if (turnErrored_ && limitErrored_) {
            turnErrored_ = false;
            limitErrored_ = false;
        }
        if (state_.waiting.empty() || !isServerPrompt(state_.waiting.front())) {
            putFirst(kInterruptedPrompt);
            tellInterrupted(limitWhy());
        }
        out_.durable = true;
    }
    if (state_.continuationPrompt.empty()) {
        take();
    }
    retire(now);
    startDriver(now);
    writeNext();
}

// The durable mark of an AI at work (DriverState::working): a turn open, background agents its driver reports, a
// recovery owed for work its driver failed in (owe(true)), or interrupted work waiting for limit expiry (`limitWake_`,
// so a restart during the wait keeps `state_.working` and resumes once `resetAt` passes). The recovery lives in memory
// only, so a server that stops before its backoff runs it leaves the mark, and the next tells the AI to go on (found
// by the agents soak, tests/link/agents_soak.cpp; models/Supervisor.tla OwedWorkSurvives). Kept as it is once the
// server is stopping, so the stop's own ending of the driver leaves the mark the next server reads; a driver that ends
// while the server runs, with no recovery owed for its work, clears it with its work.
void Supervisor::markWorking() {
    const bool working = state_.openTurn != 0 || childAgents_ != 0 || harnessBusy_ || (owed_ && owedWork_) ||
        limitWake_;
    if (!down_ && working != state_.working) {
        state_.working = working;
        out_.durable = true;
    }
}

// A failure that leaves the session broken: a recovery is owed, unless the server is stopping or the window's
// recoveries are spent (then the failure shows red). `work`: the AI was working, and is told to go on. The wait before
// it runs is the backoff for the recoveries the window has run. One owed while starting is held back (failed starts,
// no login) waits for the hold to lift: a sign-in, then, recovers the session by itself.
void Supervisor::owe(bool work, Millis now) {
    if (down_ || recoveries_ >= config_.maxRecoveries) {
        return;
    }
    if (!owed_) {
        const std::vector<Millis>& backoff = config_.recoveryBackoff;
        const std::size_t i = std::min(static_cast<std::size_t>(recoveries_), backoff.size() - 1);
        recoverAt_ = now + (backoff.empty() ? 0 : backoff[i]);
    }
    owed_ = true;
    owedWork_ = owedWork_ || work;
}

void Supervisor::dropOwed() {
    owed_ = false;
    owedWork_ = false;
}

// The recovery owed, at its time (models/Supervisor.tla Recover): the failure shown is cleared. Working, the AI is
// also told to go on, by a system prompt first among the waiting prompts (unless the server's prompt is there
// already), and an idle driver is ended, never counted as a failed start, so that a fresh one resumes the harness
// session for it.
void Supervisor::recover(Millis now) {
    if (recoveries_ == 0) {
        forgetAt_ = now + config_.recoveryWindow;
    }
    ++recoveries_;
    owed_ = false;
    const std::string why = owedWork_ ? recoveredWhy() : std::string();     // before the error's marks are cleared
    crashed_ = false;
    turnErrored_ = false;
    if (std::exchange(owedWork_, false)) {
        // Said only with the prompt this puts first: one the server's start put there already has its own words.
        if (state_.waiting.empty() || !isServerPrompt(state_.waiting.front())) {
            putFirst(kInterruptedPrompt);
            tellInterrupted(why);
        }
        if (phase_ == Phase::Idle) {
            retiring_ = true;
            ending_ = "ended at idle to recover the session";
            endQuietly(now);
        }
    }
    advance(now);
}

namespace {
// One line of what a driver said, short and plain, for a sentence of nexus's (as downWhy says it).
std::string saidLine(const std::string& text) {
    std::string line = text.substr(0, cutAt(text, 300));
    for (auto& c : line) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    while (!line.empty() && (line.back() == '.' || line.back() == ' ')) line.pop_back();
    return line;
}
} // namespace

std::string Supervisor::recoveredWhy() const {
    std::string why;
    if (turnErrored_)
        why = "Your last turn ended in an error its driver reported: " +
              (lastCause_.empty() ? std::string("no cause given") : saidLine(lastCause_)) + ".";
    else if (crashed_)
        why = "Your driver failed while you were working: " +
              (lastFailure_.empty() ? std::string("no cause recorded") : saidLine(lastFailure_)) + ".";
    else
        why = "Your last turn did not finish.";
    return why + " nexus started your driver again (your harness resumes its saved conversation) and restarted none of "
                 "your background work: what it knows of each piece is said just above this, when any ran.";
}

std::string Supervisor::limitWhy() const {
    const std::uint64_t reset = credits_.shown().resetAt;
    return "Your last turn stopped at its account's usage limit" +
           (reset != 0 ? ", which reset at " + sync::utcOf(reset * 1000) : std::string()) +
           "; nexus asks you to go on now that the wait is over, and restarted none of your background work.";
}

void Supervisor::tellInterrupted(const std::string& why) {
    if (config_.interrupted) config_.interrupted(why);
}

void Supervisor::popQueued(std::size_t count) {
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(count));
    if (state_.queuedGoals.empty()) return;
    std::erase_if(state_.queuedGoals, [count](auto pos) { return pos < count; });
    for (auto& pos : state_.queuedGoals) pos -= count;
    out_.durable = true;
}

void Supervisor::popWaiting() {
    personNext_ = false;
    state_.waiting.erase(state_.waiting.begin());
    std::erase(state_.waitingGoals, std::uint64_t(0));
    for (auto& pos : state_.waitingGoals) --pos;
}

// A system prompt first among the waiting prompts, as the wake's is: the AI is sent it as the next turn and its turn
// shows, and no effect is made, so nothing in the transcript is the person's or a notice (Glenn, 2026-11-30:
// "standardize this so it follows the other pass \"Please continue\""; Supervisor.tla NoSystemPromptAsPerson).
void Supervisor::putFirst(std::string prompt) {
    personNext_ = false;
    for (auto& pos : state_.waitingGoals) ++pos;
    state_.waiting.insert(state_.waiting.begin(), std::move(prompt));
    out_.durable = true;
}

void Supervisor::noteEndedWork(std::vector<std::string> lines) {
    if (lines.empty()) return;
    if (state_.endedWorkId == 0) state_.endedWorkId = state_.nextTurn;    // a new notice: its id
    // Lines for a notice in flight (its driver ended before confirming it): the whole notice goes again.
    if (state_.endedWorkTurn != 0) resendEndedWork(2);
    // Past kMaxEndedWork the oldest go, counted in a first line: "<n> more, earlier: in nexus-server's log".
    static constexpr std::string_view kEarlier = " more, earlier: in nexus-server's log";
    auto& kept = state_.endedWork;
    std::size_t earlier = 0;
    if (!kept.empty() && kept.front().ends_with(kEarlier)) {
        earlier = std::strtoull(kept.front().c_str(), nullptr, 10);
        kept.erase(kept.begin());
    }
    for (auto& line : lines) kept.push_back(std::move(line));
    if (kept.size() > (earlier != 0 ? kMaxEndedWork - 1 : kMaxEndedWork)) {
        const std::size_t drop = kept.size() - (kMaxEndedWork - 1);
        earlier += drop;
        kept.erase(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(drop));
    }
    if (earlier != 0) kept.insert(kept.begin(), std::to_string(earlier) + std::string(kEarlier));
    out_.durable = true;
}

void Supervisor::resendEndedWork(std::uint8_t why) {
    state_.endedWorkTurn = 0;
    state_.endedWorkRepeat = why;
    sync::supersedeEndedWork(state_.endedWork, std::exchange(state_.endedWorkLater, {}), true);
    out_.durable = true;
}

Output Supervisor::endedWorkSeen(std::vector<std::pair<std::string, std::string>> seen) {
    // A notice in flight is not changed under it: the evidence is kept durably beside it, in this step.
    if (state_.endedWorkTurn != 0) {
        for (auto& s : seen) state_.endedWorkLater.push_back(std::move(s.second));
        out_.durable = true;
        return finish();
    }
    std::vector<std::string> added;
    for (auto& [key, line] : seen) {
        auto it = std::find_if(state_.endedWork.begin(), state_.endedWork.end(),
                               [&](const std::string& l) { return l.starts_with(key + ": "); });
        if (it != state_.endedWork.end()) {
            *it = std::move(line);
            out_.durable = true;
        } else {
            added.push_back(std::move(line));   // told already: what is seen now is a line of its own
        }
    }
    noteEndedWork(std::move(added));
    return finish();
}

Output Supervisor::releaseEndedWork(std::uint64_t notice, std::vector<std::string>& carried) {
    if (notice == 0 || state_.endedWorkId != notice || state_.endedWork.empty()) return finish();
    for (const auto& line : state_.endedWork) carried.push_back(line);
    state_.endedWork.clear();
    state_.endedWorkId = 0;
    state_.endedWorkTurn = 0;   // a confirmation of the turn that carried it, if one comes, finds nothing to clear
    state_.endedWorkRepeat = 0;
    out_.durable = true;
    std::vector<std::string> later;
    sync::supersedeEndedWork(later, std::exchange(state_.endedWorkLater, {}), true);
    noteEndedWork(std::move(later));
    return finish();
}

std::string Supervisor::endedWorkBlock(const std::vector<std::string>& lines, std::uint64_t id, std::uint8_t repeat) {
    if (lines.empty()) return {};
    std::string text = "[nexus: notice ended-work-" + std::to_string(id) + ", what became of your previous driver's "
                       "background work";
    if (repeat == 1) text += "; possibly repeated (nexus restarted before it was confirmed)";
    if (repeat == 2) text += "; possibly repeated (its driver ended before it was confirmed)";
    text += ". nexus started none of it again for you, and reading this starts nothing; start again only what you "
            "still need, after checking that it is not still running:";
    for (const auto& line : lines) text += "\n- " + line;
    return text + "]\n\n";
}

Output Supervisor::finish() {
    markWorking();
    // A driver started for the person's restart said hello (up), or ended before it (its start failed).
    if (relaunchStarting_ && phase_ != Phase::Starting) {
        relaunchStarting_ = false;
        if (phase_ == Phase::Idle || phase_ == Phase::Working || phase_ == Phase::Stopping) ++relaunchesUp_;
    }
    // A stop seen is kept until the person's prompt (prompt) or stoppedSeen takes it: a step between the hub's end of
    // the stop and that prompt (Drivers::send retires or configures first) must not lose it.
    if (stoppedNow()) lastStopped_ = true;
    Output o = std::move(out_);
    out_ = Output{};
    return o;
}

} // namespace nexus::server
