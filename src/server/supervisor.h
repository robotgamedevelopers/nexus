// The driver supervisor: what nexus-server does with one session's driver process (docs/driver-protocol.md). It
// starts a driver when a prompt waits and none is alive, writes each prompt to it once as the next turn, gathers the
// driver's replies into the session, stops a turn, and ends a driver that breaks the protocol, misses a deadline or
// exits.
//
// A pure state machine: no processes, pipes, files or clock. Each event (a prompt, a stop, a message from the driver, a
// line refused, a pipe closed, the driver's exit, a tick of the clock, the server stopping) takes the time as an
// argument and returns an Output: the effects on the session (entries to append, and the durable state when it
// changed), then the commands for the caller to carry out (start a driver, write a line, close its input, signal it).
// The caller commits the effects with the durable state in one step of the store first, and only then carries out the
// commands: so a turn number is durable before its send is written. models/Supervisor.tla is the model; tests/server/
// supervisor_walk.cpp binds this code to it.
//
// The rules (the model's properties): at most one driver alive and one turn open; turns numbered from 1, strictly
// increasing and never reused across driver and server restarts; each prompt written at most once, never again after
// its turn is cut; a prompt that arrives while the driver cannot take it waits, in order, up to a bound; a message for
// a turn that is not open has no effect on the session; a driver that exits or is ended with a turn open has that turn
// cut, with a notice that whether the AI got the prompt is unknown; consecutive failed starts stop the starting of
// drivers until the person's next prompt. There is no deadline on a working turn: a turn may run for hours. Each send
// carries the session's model and effort as they are when it is written, so a change of them never reaches a turn
// already open; a change of account ends the driver once no turn is open, never counted as a failed start, and the next
// starts under the new account.
//
// The session's queue (prompts queued for later, Command-Enter) is the hub's, apart from the transcript; the supervisor
// holds the same list, as it holds the driver's durable state, and changes it only in steps the caller commits whole.
// When no turn is open, no prompt waits and starting is not held back, the oldest queued prompt leaves the queue and
// waits like a prompt sent (shown as the person's entry): one per turn, oldest first, each once. A stop is written
// only for the open turn, at most once for it, and never waits behind anything.
//
// Steering (docs/driver-protocol.md, "Steering a turn"; models/Steering.tla, bound to this code by tests/driver/
// steering_walk.cpp): a message the person writes into a turn that runs goes to the driver as a steer or a follow-up
// only when the driver's hello named that kind (and settled), the turn is open, not being stopped and not settled;
// otherwise it waits as the next prompt, never a kind the driver did not name. The supervisor keeps each written into
// the open turn and the driver's last whole queue report; an id that leaves the reported queue was taken in by the
// harness. A driver that named settled writes settled before the turn's done: the next send still waits for the done
// (sequence rule 3). At the done, each written into the turn that the driver never took in waits again, first, in the
// order written; at a cut (the driver gone), it is cut with the turn. This state is the server's alone, in memory: a
// turn open across a restart is cut, and with it what was written into it.
//
// The open turn's text not yet in the session (gathered()) is the AI's text block as it grows: the caller shows it
// as an entry still open, kept in memory only. It goes into the session, durable, when the block ends (its text-end, a
// tool, the turn's done or cut) or reaches the entry limit; a server that crashes loses at most that one block, and the
// turn is cut with its notice when the server starts again.
// A message taken into the turn closes the block still growing too, mid-block, and the text gathered after it, while
// the driver has not ended the block, goes on that block (continuing(), Effect::continues): so does the text past the
// entry limit. The window draws such pieces as one text where nothing it shows stands between them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "driver/protocol.h"
#include "server/credits.h"
#include "server/driver_jobs.h"
#include "model.h"
#include "sync/hub.h"

namespace nexus::server {

using Millis = std::uint64_t;   // a time, in milliseconds, from any fixed start

// The deadlines. Each is a judgement, not measured: a driver writes hello before it starts its harness, so ten
// seconds is generous; a harness answers a stop within seconds when it is alive; the grace periods let a driver and
// its harness save what they hold before they are signalled.
// How long a limited start whose hello lacks "limit" waits for the line that follows (an error that says why the
// driver cannot run) before it is refused for the limit. A launcher that fails writes its error at once, after its
// hello; a judgement, not measured.
constexpr Millis kLimitRefusalGrace = 1'000;

struct Timing {
    Millis hello = 10'000;      // from the start to the driver's hello
    Millis stop = 10'000;       // from a stop to its turn's done
    Millis endGrace = 2'000;    // from closing the driver's input to SIGTERM
    Millis termGrace = 2'000;   // from SIGTERM to SIGKILL
    Millis limitRefusalGrace = kLimitRefusalGrace;  // a limited start whose hello lacks "limit": the wait for the line after
};

// Consecutive failed starts (the driver ended before it finished a turn) after which no driver is started for the
// session until the person's next prompt. A judgement, not measured: three tries outlast a passing fault.
constexpr int kMaxFailedStarts = 3;

// What the server writes to an AI that was working when the server stopped (a stop, a crash or a kill), once that
// server starts again, so the AI goes on by itself (Glenn, 2026-11-29: "write in \"The session was interrupted. Please
// continue\" ... Only do it for AIs that were working at the time the nexus server stopped."), and to an AI working
// when a broken session recovers (Supervisor::recover). Working is a turn open or background agents its driver reports
// (DriverState::working, durable with every step); an AI that was idle gets nothing, and neither a driver's own
// restart nor a reload of the files writes it (models/ResumeInterrupted.tla; Supervisor.tla Restarted).
//
// It is a system prompt, as a driver's wake is (Glenn, 2026-11-30: "standardize this so it follows the other pass
// \"Please continue\""): the AI is sent it and its turn shows, and nothing shows it as the person's message or as a
// notice (Supervisor::putFirst; Supervisor.tla NoSystemPromptAsPerson).
inline constexpr const char* kInterruptedPrompt = "The session was interrupted. Please continue";

// What the server writes to an AI after the person switched its session to another account (Glenn, 2026-12-04: "I would
// like you to push an implicit \"Please continue\" after I switch to a new account"): the same system prompt, by the
// same path (putFirst), worded for why, so the AI that ran out of credits goes on by itself on the new account. Written
// once per switch, only with no turn open, no continuation owed and nothing waiting (Supervisor::accountSwitched;
// Supervisor.tla Switched, SwitchContinues).
inline constexpr const char* kSwitchedPrompt = "Switched to another account. Please continue";

// Whether a waiting prompt is one of the server's own prompts to go on: one is enough, whichever wrote it
// (Supervisor.tla FirstIsServers, OneResumeAtATime).
inline bool isServerPrompt(const std::string& prompt) {
    return prompt == kInterruptedPrompt || prompt == kSwitchedPrompt;
}

// The most of a driver's error cause, and of its fix, that goes into the session: one line of the driver's may be 1
// MiB, and an entry stays far within the hub's text limit.
constexpr std::size_t kReportBytes = 1024;
// A session that breaks while the server runs recovers by itself (Glenn, 2026-11-30: "AIs should not go red cursor
// overnight ideally."): a driver that fails (it exits, breaks the protocol or misses a deadline) or a turn that ends in
// an error the driver reports (any but a usage or model limit, which have their own paths) is owed a recovery. After a
// backoff the server ends an idle driver, starts a fresh one that resumes the same harness session, and, when the AI
// was working, writes kInterruptedPrompt as a system prompt; when it was not, the red is cleared and the next prompt
// starts what it needs. The failure shows red in the step it happens and while its recovery is owed, never busy (Glenn,
// 2026-11-29: "if the session is broken, just make the cursor red. the end."): the recovery runs underneath and what it
// starts shows busy, as does one still owed once the break is mended (a sign-in). Once kMaxRecoveries recoveries have
// run within one window that has not yet passed none is owed: then the failure stays until the person's next prompt.
// Only a turn that opens (the person's prompt, a queued one, the recovery's) settles what is owed, and the server
// stopping drops it; while starting is held back (failed starts, no login) it waits for the hold to lift. The prompt of
// a cut turn is never written again (each prompt at most once), so the AI is told to go on, not given it. In memory
// only: a server's restart starts with none owed (a turn it cut is told to go on by kInterruptedPrompt already).
// models/Supervisor.tla Recover, ForgetRecoveries, BrokenNeverBusy, RecoveryRuns. Judgements, not measured: three tries
// outlast a passing fault, and the backoff gives a harness that is restarting (an update, a reboot of its service) two
// minutes in all.
constexpr int kMaxRecoveries = 3;
// The most lines of ended work a session keeps for its AI's next send (Supervisor::noteEndedWork): a judgement, so a
// driver that keeps failing to start cannot grow the store or the prompt without bound.
constexpr std::size_t kMaxEndedWork = 16;
constexpr Millis kRecoveryWindow = 10 * 60'000;

// Which AI, how to start its driver, and the bounds.
struct Config {
    std::string name;                   // the AI's name, as the notices say it
    std::vector<std::string> command;   // the driver's program and its arguments, before --cwd and --resume; empty
                                        // while the AI has no driver configured, and then nothing is taken
    std::string cwd;                    // the directory the harness works in
    std::string configured;             // where the driver is configured, for the fixes notices give
    std::string model;                  // the session's model and effort, written with each send (empty: the
    std::string effort;                 // harness's default)
    std::string account;                // the session's account: a driver runs under the one it was started with
    // What goes before the prompt of the first send after the session changed account or directory, where its harness
    // session cannot be resumed: a summary of the conversation so far (Drivers gives it from the transcript). Called
    // only then, with the prompt it goes before (already the transcript's, which the summary leaves out); unset,
    // nothing goes before it.
    std::function<std::string(const std::string& prompt)> summarize;
    bool here = true;                   // the session's instance is on this machine (setPlace): else no driver starts
    // The driver starts limited to its directory (`--limit cwd`, docs/driver-protocol.md): decided by the server
    // (accounts::limitedFor) and given at each start. Tightened, an open turn is stopped and the driver ended; loosened,
    // the driver is ended once no turn is open. Limited unless the server says otherwise: the safe direction.
    bool limited = true;
    // More directories a limited driver keeps the AI out of (ais.json "limit_keeps_out", accounts::Registry
    // keepsOut), given at each limited start as `--keep-out <dir>`, each once. Only ever more kept out.
    std::vector<std::string> keepsOut{};
    // The AI's old homes it may still read (ais.json "old_homes", less what it said it is done with: home.h
    // oldHomesGranted), given at each limited start as "--read-dir <dir>", read and never written (docs/one-home.md).
    // A driver holding one no longer here is weaker than the limit: tightened, as keepsOut, an open turn is stopped.
    std::vector<std::string> reads{};
    // The driver starts with no sandbox (`--no-sandbox`): the session's AI is ais.json's admin (accounts::adminFor),
    // never while limited. Weaker than any sandbox: taken away, an open turn is stopped and the driver ended; given,
    // the driver is ended once no turn is open. Not admin unless the server says so: the safe direction.
    bool admin = false;
    bool present = true;                // the session's AI is in ais.json (setPresent): else nothing runs
    Timing timing;
    int maxFailedStarts = kMaxFailedStarts;
    bool autoAccount = false;
    std::function<std::string()> continuationContext{};
    // Coming back (docs/coming-back.md, models/Ledger.tla): the AI's presence as it set it (the hub's; on duty when
    // empty), and the return summary owed to the session, taken as a turn's prompt is written (Hub::returnSummary;
    // empty when none), given what still waits once the turn has taken its prompt. Available: another AI's message never goes into a running turn (bus). Off duty: another AI's
    // message that waits here is not written until the AI is back; the person's prompt behind it goes (writeNext), and
    // the AI shows stopped meanwhile (activity).
    std::function<sync::Duty()> presence{};
    // Stay stopped (sync/stop_rule.h; Hub::stopped; models/StopGrey.tla stoppedAI): whether the person has stopped the
    // session's AI and not prompted it since; not stopped when empty. While it is, nothing waiting here is written (the
    // stop, the blank slate, dropped the person's queue: models/TurnStop.tla StopClearsQueue, which supersedes the
    // locked StopKeepsQueue; Glenn, 2026-12-10: "stop clears queued prompts"); no limit's wake, held wake, recovery or
    // harness's wake opens a turn; and only what runs shows at work (activity). The person's prompt that ends the stop goes ahead of the other AIs' messages held here.
    std::function<bool()> stopped{};
    std::function<std::string(const std::vector<std::string>& waiting)> returnSummary{};
    // The AI is told to go on (kInterruptedPrompt) after a turn this server did not let finish: a recovery after a
    // turn's error or a driver's failure, or the end of a usage limit's wait. `why` is what ended that turn, as nexus
    // recorded it, one sentence for the hub's return summary (Hub::interrupted), so the AI's next turn says why and
    // what it left running, not only "The session was interrupted". Unset: nothing is said.
    std::function<void(const std::string& why)> interrupted{};
    // Collaborator availability pushes ready at turn start (Hub::takeNotesCheck); empty when none.
    std::function<std::string(std::uint64_t* at)> readyFriendNotes{};
    std::size_t maxEntryBytes = 32 * 1024;  // the hub's text limit: longer text is split into several entries
    // Recovery of a broken session (kMaxRecoveries): how many within a window, the window, and the wait before each,
    // by the number already run in the window (the last repeats). 0 recoveries turns it off.
    int maxRecoveries = kMaxRecoveries;
    Millis recoveryWindow = kRecoveryWindow;
    std::vector<Millis> recoveryBackoff{5'000, 30'000, 120'000};
    // The time now in milliseconds since 1970, for the reset time a harness gives with a usage limit (creditsHeld):
    // unset, no reset time is ever known to lie ahead, and nothing is held for one.
    std::function<std::uint64_t()> wallMs{};
    // Out of credits on this session's account when the server started (server/credits_book.h, Drivers::config): out
    // from the start, with the reset time the harness gave before the restart, so that the hold holds from the start
    // (OutOfCredits.tla Held) and the window shows the bubble. Taken only for the session's own account.
    sync::Credits outAtStart{};
};

// The model's phases: no driver; started, waiting for its hello; idle; a turn open; a stop written for the open turn,
// waiting for its done; ending (input closed, then SIGTERM, then SIGKILL, each after its grace period), waiting for
// the exit.
enum class Phase { None, Starting, Idle, Working, Stopping, Ending };
enum class Stage { None, Closed, Termed, Killed };

// What the caller does, in order, once the effects are durable.
struct Command {
    enum class Kind { Start, Write, CloseInput, Terminate, Kill };
    Kind kind = Kind::Start;
    std::vector<std::string> argv;      // Start: the program and its arguments
    std::string line;                   // Write: one protocol line, its newline included
    bool operator==(const Command&) const = default;
};

// An entry to append to the session: the person's prompt; the AI's text; a line for a tool the AI used; an
// error the driver reported for the turn; the turn stopped; the turn cut short; any other notice. `turn` is the turn it
// belongs to (0 for none).
// Compacted: the harness compacted the AI's context (driver::Compaction, its end with ok), a Notice entry the server
// marks as a compaction (sync::SessionEntry::compaction), which the window draws as the light blue bubble.
struct Effect {
    enum class What { Prompt, Reply, Tool, Error, Stopped, Cut, Notice, Compacted };
    What what = What::Notice;
    std::string text;
    std::uint64_t turn = 0;
    // A failure, told in plain words in the session (server/driver_messages.h): the driver's error code, or "server"
    // for the server's own report of a driver that failed, and its cause. Empty: not a failure.
    std::string problemCode{};
    std::string problemCause{};
    // A Reply whose text goes on the AI's text block of the Reply before it: the server cut the block there, where a
    // message was taken into the turn or at the entry limit, and the driver had not ended it (sync::SessionEntry).
    bool continues = false;
    // Peer talk (docs/peer-talk.md, models/PeerTalk.tla): the AI's text or a tool line of a turn another AI's message
    // opened, before anything the person wrote into it; or, on a bus message's Prompt, that the message opens its own
    // turn or goes into such a turn. Never on the person's prompt, a notice, an error or a cut.
    bool peer = false;
    // A line of the server's own that the person is not shown (AGENTS.md "The server writes nothing of its own into a
    // conversation"; Glenn, 2026-12-04: "remove arll these, log only."): the server log has it (Drivers::hiddenFailure).
    bool logOnly = false;
    bool operator==(const Effect&) const = default;
};

// The kind of transcript entry an effect is.
EntryKind entryKind(Effect::What what);

// Whether an effect becomes a transcript entry (Drivers::changes): every one but a failure the person is not told
// there (server/driver_messages.h MessageShown Quiet or Broken: a usage limit among them), a turn cut short, a turn
// stopped (the person stopped it and sees the cursor go idle: no "Stopped." line), and a line marked logOnly.
bool shownInTranscript(const Effect& e);

struct Output {
    std::vector<Effect> effects;
    bool durable = false;               // the durable state changed: commit Supervisor::state() with the effects
    std::vector<Command> commands;
    std::map<std::pair<unsigned, std::string>, unsigned> quota{};  // window minutes and optional model to percentage used
    std::optional<driver::Credential> credential;   // the driver reported the credential it uses
    // What the driver said of its account's login, for the hub (Hub::reportSignedIn, Hub::rotate): signed in (a
    // subscription credential), not usable (no credential, or not a subscription), or at its usage limit. `account` is
    // the one the driver alive was started under (empty: none).
    std::optional<bool> signedIn;
    bool usageLimit = false;
    std::string account;
    // With usageLimit: when the harness said the usage comes back (Unix seconds; 0: it gave none), for what the hub
    // knows of the account (Hub::reportLimit).
    std::uint64_t limitResetAt = 0;
    // A turn was answered with no error on this account: it has credits (Hub::reportAnswered).
    std::optional<std::string> answeredOn;
    // What the harness said of its native goal in this step (driver::GoalReport), oldest first, for the hub
    // (Hub::goalReported; docs/goals.md).
    std::vector<driver::GoalReport> goals{};
    // The harness's own name for the session, the last it said in this step (driver::SessionName), for the hub
    // (Hub::harnessNamed; models/HarnessName.tla).
    std::optional<std::string> harnessName{};
    std::optional<double> sessionCostUsd;           // a turn's done reported the session's cost so far
    std::size_t taken = 0;      // prompts taken from the head of the session's queue: commit as many dequeues, first
    // Other AIs' messages written to the driver in this step (a turn's prompt, or into the running turn), each as
    // written: the hub marks each Nexus AI's message in it delivered (Hub::busWritten; models/BusMail.tla Open).
    std::vector<std::string> busWritten{};
    // The ids of the Nexus AIs' messages written in this step, each from its own envelope's header (sync::busHeaderId),
    // a batch's members each from theirs: what the hub marks delivered and the store keeps as the turn's messages
    // (Hub::busWritten, Hub::turnMailAfter). A header quoted in a body is never one of them.
    std::vector<std::string> busIds{};
    // Other AIs' messages written into a turn the person's stop or restart stopped, never taken in, which the blank
    // slate dropped at that turn's done (giveBack): the hub tells each sender (Hub::dropMail; Drivers::run).
    std::vector<std::string> peerDropped{};
    bool staleRetired = false;  // the step ended a driver adopted from an older build (retireStale): log it
    // What the step says in the server log alone, never in the transcript: a compaction that failed, or one left open
    // when its turn or its driver ended (models/Compaction.tla).
    std::vector<std::string> notes{};
    // Timestamp of ready friend notes attached in Supervisor::writeNext, passed to Hub::friendNotesGiven after commit.
    std::optional<std::uint64_t> friendNotesAt{};
    bool operator==(const Output&) const = default;
};

// The blank slate's goal clear, as it waits first in DriverState::waiting until the person's next prompt (durable, so a
// restart keeps it): this mark, then the harness's command (Supervisor::blankSlate, Drivers::blankSlate).
inline constexpr std::string_view kPendingGoalClear = "[nexus: the person's stop ends the goal] ";

class Supervisor {
public:
    // The supervisor of a session whose durable state is `state`, as the server finds it when it starts: a turn left
    // open by the server before is cut, and a waiting prompt starts a driver. A session that was working when that
    // server stopped (state.working, or a turn left open by a server from before the mark) is given
    // kInterruptedPrompt first among its waiting prompts, as a system prompt that shows nothing, once: the same step
    // clears the mark. Only the server's start constructs a supervisor over a working session (Drivers::start). `queue` is the session's queue as the
    // store holds it: with no turn open and nothing waiting, its oldest prompt is taken. What that takes is written to
    // `out`.
    Supervisor(Config config, sync::DriverState state, Millis now, Output* out, std::vector<std::string> queue = {});

    // The person sent `text`: it is shown and waits, and is written as the next turn as soon as a driver is idle (a
    // driver is started for it if none is alive). Any number may wait, of any total size; refused with a notice only
    // if it cannot be written as a protocol line. A prompt lifts the hold that failed starts put on starting drivers.
    // `person` false: the prompt is the server's, not typed by the person (a goal reminder, a bus message): while the
    // credits are held (creditsHeld) it is not taken: nothing changes, and the caller tries it again later.
    // `peer`: another AI's message over the bus (Drivers::prepareBus). The turn it opens is peer talk: its text and tool
    // lines are marked (Effect::peer) until the person writes into the turn (models/PeerTalk.tla).
    Output prompt(const std::string& text, Millis now, bool person = true, bool goalCommand = false, bool peer = false);
    // The person queued `text` for later, which the hub has put at the end of the session's queue (any number, of any size):
    // it is taken at once if no turn is open and nothing waits. Like a prompt, it lifts the hold on starting drivers.
    Output queued(const std::string& text, Millis now, bool goalCommand = false);
    // The session's account signed in (its login arrived through the secret dialog, docs/secrets.md): like a prompt,
    // it lifts the hold on starting drivers, without a restart, so what waits goes on (models/Supervisor.tla SignIn).
    // Nothing when starting is not held back.
    Output signedIn(Millis now);
    Output resetContext(bool compact, Millis now);
    // The session's AI became ais.json's admin, or stopped being it (config.admin).
    Output setAdmin(bool admin, Millis now);
    Output retireIdleLogin(Millis now);
    // The person wrote `text` into the turn that runs: a steer (taken in after the tool calls running, before the next
    // model call) or a follow-up (taken in only when the turn would otherwise settle). Written to the driver when it
    // takes that kind and the turn is open, not stopping and not settled; otherwise it is a prompt (prompt()), waiting
    // for the next turn, with a notice when a steer could not be taken because the driver does not take steers.
    // `person`: the person's own prompt (a send of theirs), not a goal's reminder or anything else (Written::person).
    Output steer(const std::string& text, Millis now, bool goalCommand = false, bool person = true);
    // Another AI's message (sync/bus_peer.h busPrompt), which the server is not the person: into the running turn when
    // its driver takes a message there and nothing waits ahead of it, else after what waits, never ahead of an older
    // message (Emma, 2026-12-01: a reply jumped ahead of older broadcasts; models/BusMail.tla InOrder). Held, as
    // prompt(person false) is, while the credits are. It is peer talk (models/PeerTalk.tla): a turn it opens is a
    // peer turn, and written into one it leaves the turn's mark as it is, where the person's message ends it.
    Output bus(const std::string& text, Millis now);
    Output followUp(const std::string& text, Millis now);
    // A session's own stop (an archive's, sync::kArchiveClose; a merge's summary pass): a stop for the open turn, if one
    // is open and no stop is out; while the driver starts, the turn about to begin is cancelled. Otherwise nothing: no
    // stop is kept for a later turn. The person's stop is blankSlate().
    Output stop(Millis now);
    // The blank slate (sync::Hub::blankSlate: every stop of the person's, /stop, Command-Escape, /stop all, the AI's
    // every session tab closed; Glenn, 2026-12-09, "I want to get it back to a blank slate"; 2026-12-10, "stop clears
    // queued prompts" / "its a blank slate. tabula rasa."): the person's queue is dropped (each prompt a take of the
    // store's queue), what was written into the stopped turn and never taken in is dropped at its done but another
    // AI's message (giveBack, sync::keptByStop),
    // what waits for the driver is dropped but another AI's message (models/BusMail.tla NoLoss), a continuation, a
    // held wake, a limit's wake and the "go on" of a recovery are dropped, and the work is stopped as stop() stops it:
    // an open turn stopped at the harness, sub-agents or background work outliving the last turn ended. When the
    // stopped turn's done comes with sub-agents or background work still reported, they are stopped too
    // (blankTurn_). Nothing is left to open a turn by itself (models/StopGrey.tla BlankSlateEmpty; models/TurnStop.tla
    // StopClearsQueue).
    // `clearGoal`, when not empty: the harness's own command that clears its native goal (Hub::blankSlate; the
    // coordinator's rulings of 2026-12-10, against Glenn's "It means stop everything."): recorded first in what waits
    // (kPendingGoalClear), durable, and sent right before the person's next prompt, as its own command; never while the
    // AI is stopped, and never ahead of another AI's message or a wake.
    // `markGoal`: send it marked as a native goal command (Codex's; Claude's and Grok's go as the typed prompt does).
    Output blankSlate(Millis now, const std::string& clearGoal = {}, bool markGoal = false);
    // The person pressed Enter on an empty prompt while the AI works with prompts queued, and the server policy took
    // the queue (sync::ActionKind::TakeQueue, decide("take_queue")). It wakes the AI's primary session with the queue
    // and never ends the AI's sub-agents or background work (models/TakeQueue.tla KeepsAgents; Glenn, 2026-11-30:
    // "just to wake up his primary session"). With a turn open and prompts queued:
    //  - a driver that takes a message into the turn (its hello named steer; the turn open, not settled, with room in
    //    it, and no prompt waiting ahead of the queue) is written the queue, oldest first, the prompts joined by
    //    `join`, as one steer: the AI reads it at its next tool boundary, and nothing is stopped. What does not fit
    //    the hub's text limit stays queued, and goes joined at the turn's end;
    //  - otherwise, with child agents running, the turn runs on and the next take is joined: at the turn's end every
    //    queued prompt leaves the queue as one prompt, shown as the person's one entry and written as the next turn
    //    (take());
    //  - otherwise the open turn is stopped as stop() stops it (none written again while one is out), and the next
    //    take is joined. What was written into the stopped turn and not taken in still goes first (giveBack).
    // With no turn open or nothing queued, nothing, and nothing is kept for later. Bound by
    // tests/server/take_queue_walk.cpp.
    Output takeQueue(const std::string& join, Millis now);
    bool joining() const { return joinNext_.has_value(); }  // the next take joins the whole queue
    // A message the driver wrote.
    Output message(const driver::DriverMessage& message, Millis now);
    // A line of the driver's the reader refused, with its cause: the driver is ended.
    Output refused(const std::string& cause, Millis now);
    // The driver's output or input closed while it ran (`what` says which): the driver is ended.
    Output closed(const std::string& what, Millis now);
    // The driver exited (`how` says how: its status, its signal, or why it could not start).
    Output exited(const std::string& how, Millis now);
    // The clock: a deadline at or before `now` passes.
    Output tick(Millis now);
    // The AI's presence changed since the last look (Config::presence; docs/coming-back.md): back from off duty, what
    // waited goes on. Nothing when it has not changed.
    Output presenceSeen(Millis now);
    // The AI's stop (Config::stopped) seen: ended since the last look (by the person's prompt to another session of
    // the AI), what was held here goes on. Nothing when it has not changed.
    Output stoppedSeen(Millis now);
    // The server is stopping: the driver is ended, and none is started again.
    Output shutdown(Millis now);
    // Seals any uncommitted streaming text of the open turn into a closed Reply entry ahead of a mid-turn notice.
    Output flushOpen(Millis now);

    // The driver's command, for the next start: empty when none is configured, and then no queued prompt is taken
    // and the AI shows down (activity()). With one configured again, what waits for it goes on (the
    // oldest queued prompt is taken), as at every step.
    Output configure(std::vector<std::string> command, std::string cwd, std::string configured, Millis now);
    // The person set the session's model and effort: the next send is written after a settings line that gives them
    // to the driver, so they apply from the next turn; a turn already open keeps the ones it began with, and nothing
    // is written now. A field put back to the harness's default, which a settings line cannot say, ends the driver
    // quietly once no turn is open (never a failed start); the next starts on the defaults.
    Output setOptions(std::string model, std::string effort, Millis now);
    // The person set the session's account. A driver started under another is ended quietly once no turn is open (an
    // open turn runs to its end first), never counted as a failed start; the next starts under this account.
    Output setAccount(std::string account, Millis now, bool automatic = false,
                      const std::vector<std::string>* command = nullptr);
    // The person switched the session to another account, and the hub committed it (after setAccount, in the same
    // pass): the AI is told to go on by kSwitchedPrompt, first among the waiting prompts, a system prompt that shows
    // nothing, so the next driver, started under the new account, is sent it as its first turn. Only with no turn open
    // (a turn still running finishes on the old account, and a usage limit hands its work on by itself: never into an
    // open turn), no continuation owed, nothing waiting (a prompt of the person's, or the server's own, is enough), the
    // server not stopping and the AI in ais.json. Nothing otherwise. Supervisor.tla Switched, SwitchContinues.
    Output accountSwitched(Millis now);
    // A model-limit choice was committed to the store together with its new account or model.
    void acceptModelChoice(const sync::DriverState& durable);
    bool awaitingRotation() const;
    Output rotationExhausted();
    // Another session on `account` answered a turn with no error, or a usage lookup reported `account` has credits:
    // if this session was out of credits on `account`, its bubble and credit hold clear at once (the owner, 2026-12-06).
    Output creditsAvailable(const std::string& account, Millis now);
    // The AI called a nexus tool from turn `turn` (a bus send or query, its ledger, the house): when that is the open
    // turn, its model answered with a tool call, which is progress (OutOfCredits.tla ProgressWith), as text, a tool line
    // or a child agent are: the credits are back and the bubble goes, mid-turn (rough edge 21, 2026-12-08: `who` said
    // "out of credits" inside a live working turn of a harness that writes no tool lines, Antigravity's).
    Output progressed(std::uint64_t turn, Millis now);
    // The session's instance changed (sync::Hub settles it, or a reload moved it): its directory is `cwd`, and `here`
    // says whether it is on this server's machine. A driver started in another directory, or any driver once the
    // instance is elsewhere, is ended quietly once no turn is open, like an account change; the next starts in `cwd`.
    // The harness keeps its sessions by directory and account. When either changes, the next driver starts afresh,
    // its first send carrying a summary of the conversation so far (Config::summarize), with a notice. While not here,
    // no queued prompt is taken, no driver is started, and the AI shows down unless a turn runs on.
    Output setPlace(std::string cwd, bool here, Millis now);
    // The session's limit changed (its AI's "limit", accounts::limitedFor): a driver started under the other one is
    // ended quietly once no turn is open, like a change of place (an open turn runs to its end first); the next starts
    // under this one.
    Output setLimited(bool limited, Millis now);
    // The timers and limits the policy gives now (policy/limits.h), for what is decided from here on: a deadline already
    // set keeps the value it was set with. Never an effect: nothing is written, started or ended by it.
    void adopt(const Timing& timing, int maxFailedStarts, int maxRecoveries, Millis recoveryWindow,
               const std::vector<Millis>& recoveryBackoff) {
        config_.timing = timing;
        config_.maxFailedStarts = maxFailedStarts;
        config_.maxRecoveries = maxRecoveries;
        config_.recoveryWindow = recoveryWindow;
        config_.recoveryBackoff = recoveryBackoff;
    }
    // The directories a limited driver keeps out changed (ais.json "limit_keeps_out"): as a change of the limit. A
    // limited driver not keeping out every one of them is weaker than the session's limit: a turn open on it is stopped
    // now and the driver ended; one keeping out more than them is ended once no turn is open.
    Output setKeepsOut(std::vector<std::string> keepsOut, Millis now);
    // The old homes a limited driver reads (Config::reads): fewer is a tightening, more a loosening.
    Output setReads(std::vector<std::string> reads, Millis now);
    // The session's AI was taken out of ais.json (`present` false) or put back (true), by a reload
    // (models/Supervisor.tla RemoveAI, AddBack). Taken out, what runs is stopped and the driver ended: an open turn
    // gets the person's stop (stop(): the turn ends at its done, or is cut at the stop's deadline), and the driver is
    // ended once no turn is open; a driver still starting is ended at once. While the AI is out no driver starts and
    // nothing queued is taken: the waiting prompts and the queue are kept, and go on once it is back. The server refuses
    // a send first (Drivers::send). Nothing when it is already so.
    Output setPresent(bool present, Millis now);

    // Whether the driver alive's bus-send naming `turn` is from the live session (docs/driver-protocol.md, "Native
    // peer messaging"): the open turn, or, with the driver idle, the last turn it was sent, for a turn its harness began
    // itself (a background agent's result delivered with no Nexus turn open). Never while a stop is written, while the
    // driver starts or is being ended, with no driver, or for any other turn. Nothing is accounted by the turn: the
    // sender is the session, and the driver is the one alive (Drivers reads the line from its process).
    bool takesBusSend(std::uint64_t turn) const {
        if (turn == 0) return false;
        if (phase_ == Phase::Working) return turn == state_.openTurn;
        return phase_ == Phase::Idle && state_.openTurn == 0 && turn + 1 == state_.nextTurn;
    }

    std::optional<Millis> deadline() const;     // when tick() next has something to do: soonest phase, recovery, forget, or credit expiry
    std::optional<Millis> phaseDeadline() const { return deadline_; }  // the phase's: hello, a stop's done, a grace
    std::optional<Millis> recoveryDue() const;  // when the recovery owed runs, while it can run now (phase none or idle)
    std::optional<Millis> forgetDue() const;    // when the window of the recoveries run ends, the AI well
    std::optional<Millis> creditDeadline() const;  // when an active limit/throttle hold expires or awaits immediate delivery
    int recoveries() const { return recoveries_; }  // recoveries run in the window
    bool owed() const { return owed_; }             // a recovery is owed
    bool owedWork() const { return owedWork_; }     // and the AI was working: it is told to go on
    const sync::DriverState& state() const { return state_; }
    Phase phase() const { return phase_; }
    Stage stage() const { return stage_; }
    bool alive() const { return phase_ != Phase::None; }
    bool gathering() const { return !gathered_.empty(); }   // text of the open turn not yet in the session
    const std::string& gathered() const { return gathered_; }   // that text: the AI's block, still open
    bool continuing() const { return continuing_; }   // that text goes on the block of the AI's entry before it
    const std::vector<std::string>& queue() const { return queue_; }    // the session's queue, oldest first
    bool finished() const { return finished_; }             // the driver alive finished a turn
    int failedStarts() const { return failed_; }
    bool held() const { return held_; }                     // no driver is started until the next prompt
    bool noCredential() const { return noCredential_; }     // the driver alive said it has no credential
    bool refusingLimit() const { return !limitRefusal_.empty(); }  // a limit refusal waits for the next line
    bool turnErrored() const { return turnErrored_; }   // the last turn that opened ended in an error the driver reported
    bool limitErrored() const { return limitErrored_; }  // and that error was the account's usage limit
    bool crashed() const { return crashed_; }   // the last driver failed, and none has said hello since
    // Its harness could not reach its provider to check the login (ErrorCode::Unreachable): the driver's cause, until a
    // turn ends with no error. Never a lost login: the health check says "can't reach" (health::World::unreachable).
    const std::string& unreachable() const { return unreachable_; }
    bool unconfigured() const { return config_.command.empty(); }  // no driver configured
    bool shuttingDown() const { return down_; }
    const std::string& model() const { return config_.model; }
    const std::string& effort() const { return config_.effort; }
    const std::string& account() const { return config_.account; }
    const std::string& driverAccount() const { return driverAccount_; }    // the alive driver's; empty with none
    const std::string& cwd() const { return config_.cwd; }                  // the session's directory
    const std::string& driverCwd() const { return driverCwd_; }    // the alive driver's directory; empty with none
    bool limited() const { return config_.limited; }                // the next driver starts limited
    bool driverLimited() const { return driverLimited_; }           // the alive driver was started limited
    bool here() const { return config_.here; }                           // the session's instance is on this machine
    bool present() const { return config_.present; }                     // the session's AI is in ais.json
    bool retiring() const { return retiring_; }     // the driver is being ended for an account change
    const std::string& openPrompt() const { return openPrompt_; }
    // The open turn is peer talk: another AI's message opened it and the person has written nothing into it since
    // (models/PeerTalk.tla PeerTurn). The block still growing is marked as its entries will be.
    bool peerTurn() const { return peerTurn_ && state_.openTurn != 0; }
    // What the AI is doing, for the window's state cursor (models/Supervisor.tla Activity): Down while starting is
    // held back (failed starts, or no credential); otherwise Busy while a turn is open or about to begin (a prompt
    // waits with the instance here and the AI in ais.json, or a driver starts, or a recovery is owed with no failure
    // shown, a driver configured, the instance here and the AI in ais.json: a broken session, its driver failed or its
    // turn errored, is never busy for the recovery it is owed, models/Supervisor.tla BrokenNeverBusy); otherwise Down
    // when no driver is
    // configured (nothing queued is taken, and a prompt reaches no driver), or the instance is on another machine (no
    // driver starts here), or the AI is not in ais.json (nothing runs for it), or when
    // the last driver failed (crashed, broke the protocol, missed a deadline) and none has
    // said hello since, unless the server is stopping, or when the last turn that opened ended in an error the driver
    // reported (a failure is no transcript item: the cursor says it); otherwise Idle, which is only ever with
    // nothing running, nothing waiting and nothing queued that will be taken: the AI is waiting for the person.
    sync::Activity activity() const;

    // What the window shows (Drivers::showOpen): activity(), but Down while idle after a turn that ended in an error the
    // driver reported (turnErrored), until the next turn opens (models/GreyCursor.tla ActivityIn). activity() already
    // shows that turn down, a recovery owed or not, so this is activity() itself; it stays the window's one name for
    // what is shown.
    sync::Activity shownActivity() const;

    // Whether the AI is out of credits (server/credits.h, models/OutOfCredits.tla): the window's one "Out of credits"
    // bubble while it is. Out at rotationExhausted after a usage limit; back when a turn is answered with no error.
    // While out, shownActivity is Down only for a break besides the credits; a turn that runs is the check (no cursor).
    const sync::Credits& credits() const { return credits_.shown(); }
    // Out of credits with a reset time the harness gave that has not come (Credits::holds; OutOfCredits.tla Held): no
    // turn but the person's own prompt opens on the account. A wake is dropped (the driver gives its turn what it held),
    // a queued prompt stays queued (and lifts no hold), a recovery owed waits, a prompt of the server's is not taken
    // (Drivers refuses a bus message, which stays in its inbox and is delivered again later, and skips a goal reminder).
    // The same holds while a wait the provider stated with a rate limit or an overload has not passed (Credits::waits;
    // OutOfCredits.tla waits): nothing the person did not ask for goes to the provider before it, and nothing shows; a
    // wake that comes then is kept and sent once the wait passes (wakeHeld, tick).
    bool creditsHeld() const;
    // The two parts of creditsHeld, for the walk: out of credits with a reset time ahead, and a provider's stated wait
    // ahead.
    bool outHeld() const;
    bool throttleHeld() const;
    // When the provider's stated wait ends, Unix seconds; 0 when none was stated.
    std::uint64_t throttledUntil() const { return credits_.waitUntil(); }
    // A wake kept through a provider's stated wait or 5h limit hold, to go once it passes (OutOfCredits.tla due).
    bool wakeHeld() const { return heldWake_.has_value(); }
    bool creditsHold() const { return creditsHold_; }
    // Held by the credits' hold alone: no hold for a sign-in (or a missing login) with it. Only then may the start a
    // restart owes pass the hold (startDriver, advance's DropOwed): a sign-in's hold always wins (Supervisor.tla ch, sh).
    bool creditsHeldOnly() const { return held_ && creditsHold_ && !signInHeld_ && !noCredential_; }
    bool limitWake() const { return limitWake_; }
    // Off duty: other AIs' messages that wait are not written (Config::presence).
    bool mailHeld() const;
    // The person has stopped the AI (Config::stopped): nothing opens a turn by itself (sync::opensByItself).
    bool stoppedNow() const;
    // Something waits that may be written now: a prompt that is not another AI's message held by mailHeld.
    bool deliverable() const;

    // Steering, for the window and the walk: what was written into the open turn (oldest first), the driver's last
    // whole queue report, each id the driver reported and the harness has since taken in, whether the open turn has
    // settled, and which kinds the driver alive named.
    struct Written {
        std::uint64_t id = 0;
        bool followUp = false;
        std::string text;
        bool goalCommand = false;
        // Positively the person's: typed or queued in their tab, no goal's command. Only these go from a stopped turn's
        // give-back while the AI is stopped (giveBack); anything else is held.
        bool person = false;
        bool operator==(const Written&) const = default;
    };
    const std::vector<Written>& written() const { return written_; }
    // The messages written into the open turn that the harness has not taken in, oldest first, each with how long ago
    // it was written (none when not known): held in the driver, which nexus_bus_status pending counts (Hub::busStatus).
    std::vector<std::pair<std::string, std::optional<Millis>>> held(Millis now) const;
    const driver::Queue& reported() const { return reported_; }
    bool taken(std::uint64_t id) const;
    std::size_t untaken() const;      // written into the open turn and not yet taken in by the harness
    const std::set<std::uint64_t>& everReported() const { return everReported_; }
    bool settledTurn() const { return settled_; }
    bool driverSteers() const { return driverSteers_; }
    bool driverFollowsUp() const { return driverFollowsUp_; }
    bool driverSettles() const { return driverSettles_; }
    std::uint32_t activeAgents() const { return childAgents_ + (state_.openTurn != 0); }
    // What each child agent is working on, as its harness labelled it (ChildAgents::labels): at most childAgents_ of
    // them, in memory only (a server swap keeps the count, and the labels come back with the driver's next count).
    const std::vector<std::string>& childLabels() const { return childLabels_; }
    // Each child's model and effort as its harness reported them ("" where it did not: /agents), in the same order.
    const std::vector<std::string>& childModels() const { return childModels_; }
    const std::vector<std::string>& childEfforts() const { return childEfforts_; }
    // The harness is compacting the AI's context now (driver::Compaction start, and no end yet): the window's
    // "Compacting…" bubble. Cleared by the end, by the end of the turn open then or after, and by the driver's end;
    // in memory only, so a server that starts again shows none (models/Compaction.tla NeverStuck).
    bool compacting() const { return compacting_; }
    // Whether this session holds work a handover must wait for (Drivers::busy; Handover.tla Work): an open turn, a
    // driver starting, a background task its driver reports (a sub-agent, a background shell, a monitor), or a turn
    // its harness runs of its own (server/driver_jobs.h holdsWork; models/DriverEnd.tla QuietMeansNoJobs).
    bool holdsWork() const {
        return server::holdsWork(WorkSeen{state_.openTurn != 0, phase_ == Phase::Starting, childAgents_, harnessBusy_});
    }
    // Whether a turn is actively running (excludes background child agents between turns).
    bool turnOpen() const { return state_.openTurn != 0 || harnessBusy_; }
    const sync::SessionUsage& sessionUsage() const { return sessionUsage_; }

    // The swap (docs/builds.md, "The swap"; models/handover/Handover.tla SrvSwap): everything this supervisor holds in
    // memory but its Config (which the adopting server builds again from the session, as Drivers::config does) and the
    // output of an event in progress (none between events). Carried in the swap record, so that the new image goes
    // on from exactly here.
    struct Snapshot {
        sync::DriverState state;
        std::vector<std::string> queue;
        Phase phase = Phase::None;
        Stage stage = Stage::None;
        std::optional<Millis> deadline;
        std::string openPrompt;
        std::string gathered;
        std::uint32_t childAgents = 0;
        bool harnessBusy = false;
        bool wakeNext = false;
        std::optional<std::string> joinNext;
        bool finished = false;
        int failed = 0;
        bool held = false;
        bool noCredential = false;
        bool turnErrored = false;
        bool crashed = false;
        bool down = false;
        std::string lastFailure;
        std::string lastCause;
        std::string lastFix;
        std::string limitRefusal;
        std::string driverEmail;
        std::string driverAccount;
        std::string driverCwd;
        bool driverLimited = false;
        std::vector<std::string> driverReads;
        std::vector<std::string> driverKeepsOut;
        std::string driverModel;
        std::string driverEffort;
        bool driverAdmin = false;
        bool retiring = false;
        bool driverSteers = false;
        bool driverFollowsUp = false;
        bool driverSettles = false;
        std::uint64_t nextWritten = 1;
        std::vector<Written> written;
        driver::Queue reported;
        std::set<std::uint64_t> everReported;
        bool settled = false;
        sync::Credits creditsShown{};
        std::uint64_t creditsReported = 0;
        // The account the credits reports were of, and creditsShown.account: the swap record does not carry them
        // (its format stays 1); while out they are the session's account (setAccount clears the credits on a change),
        // so adopt() takes them from its config.
        std::string creditsAccount;
        bool turnErrorRecovers = false;
        int recoveries = 0;
        Millis forgetAt = 0;
        bool owed = false;
        bool owedWork = false;
        Millis recoverAt = 0;
        bool continuing = false;
        bool signInHeld = false;
        std::string signInAccount;
        bool creditsHold = false;
        bool limitWake = false;
        bool limitInterrupted = false;
        bool turnAnswered = false;
        std::uint64_t lastWokeResetAt = 0;
        Millis lastNow = 0;
        bool operator==(const Snapshot&) const = default;
    };
    Snapshot snapshot() const;
    // The supervisor a swapped-to image adopts: `snapshot` as the image before it left it, under `config`. Unlike the
    // constructor it is no start: an open turn is not cut, kInterruptedPrompt is not written, nothing is taken from the
    // queue and no command or effect is made (Handover.tla PromptOnce, NothingAsPerson, SwapKeepsWork). The next
    // event goes on from here as it would have in the image before.
    static Supervisor adopt(Config config, Snapshot snapshot);
    // Once adopted, held to the configuration this image read: a turn open on a driver weaker than the session's
    // limit or admin mark now (setLimited, setAdmin), or for an AI no longer in ais.json (setPresent), is stopped
    // through the person's stop, as a reload's change would stop it; anything else is left exactly as it was
    // (nothing written, nothing advanced). Supervisor.tla NeverWeaker, RemoveAI.
    Output adopted(Millis now);
    // The swap left this supervisor's driver, if one is alive, running the build before (docs/builds.md, "The swap";
    // models/Supervisor.tla Adopt): a driver loads its code and tool schemas once, at its start, and is told the helper
    // paths (into its build's folder) only after its hello, so it keeps the older build's for as long as it lives.
    // Drivers::adopt calls this for each adopted slot, after adopted(). Nothing is written or changed but the mark; a
    // driver this image starts clears it, as does the driver's exit. reportsWork is whether the driver's harness reports
    // every kind of live work it runs between turns as child agents or busy (Drivers::harnessReportsWork; Supervisor.tla
    // reports): one that does not is never retired, and waits for its next natural restart. held is the AI's hold
    // (ais.json retire_at_idle false; Supervisor.tla hold), which setRetireAtIdle changes later.
    void adoptedFromSwap(bool reportsWork, bool held) {
        staleBuild_ = alive();
        staleReportsWork_ = reportsWork;
        staleHeld_ = held;
    }
    void setRetireAtIdle(bool on) { staleHeld_ = !on; }
    bool staleBuild() const { return staleBuild_; }
    bool staleReportsWork() const { return staleReportsWork_; }
    bool staleHeld() const { return staleHeld_; }
    // Why a stale driver is not retired now, in a few words for `nexus-server stale`: empty when it is not stale, or
    // when staleQuiet holds (it is retired at once).
    std::string staleKept() const;
    // Whether a stale driver is at an idle point where it can be retired with no work cut (Supervisor.tla StaleQuiet):
    // idle, no turn open, nothing waiting to be written, no continuation owed, no child agent and no work of its
    // harness's own running (Claude's and Codex's sub-agents run on while the session is idle: they are left to end),
    // and the server not stopping; and only when its harness reports all its live work and its AI is not held.
    bool staleQuiet() const;
    // A stale driver at an idle point is ended quietly, as a change of account ends one: its input closed, never
    // counted as a failed start, nothing in the transcript, the AI shown idle while it ends (a prompt that waits for it
    // shows busy). The next prompt starts a driver of this image's build, which resumes the same harness session and
    // is told this build's helper paths at its hello. Output::staleRetired says it was. Nothing otherwise. Drivers
    // calls it when the driver does not wait for a secret it asked for (Drivers::serve, preparePrompt, adopt).
    // Supervisor.tla RetireStale, StaleRetireNeverCutsWork, StaleEventuallyFresh.
    Output retireStale(Millis now);
    // What became of the ended driver's background work (Drivers::endTree, server/driver_jobs.h endedWorkLines; and its
    // reported sub-agents, exited()), one line each, never more than the evidence says. Kept in the session's durable
    // driver state (sync::DriverState::endedWork) as one notice with a stable id: written at the front of the AI's
    // next send (endedWorkBlock), and kept in the store until the driver confirms that turn (any line it sends for
    // it). A restart or a driver's end before that sends it again, labelled possibly repeated. At most kMaxEndedWork
    // lines are kept: the newest, after one line counting the rest.
    void noteEndedWork(std::vector<std::string> lines);
    const std::vector<std::string>& endedWork() const { return state_.endedWork; }
    // Fresh evidence about lines already kept (Drivers::sweep: a read of the process table after the end), each a key
    // (jobKey, "zsh (pid 102)") and the line that replaces the one opening with it. Applied to the notice not yet
    // written; held until the notice is confirmed when it is in flight (so nothing written is changed under it).
    Output endedWorkSeen(std::vector<std::pair<std::string, std::string>> seen);
    // The AI released the notice `notice` (nexus_own release ended-work-<N>, by the id nexus_own list printed): when it
    // is this session's notice, its lines are appended to `carried` (the release's answer gives them to the AI) and
    // it is cleared as a confirmation clears it; what was seen while it was in flight is the next notice
    // (models/EndedWork.tla Release, ClearedWasReceived). Any other id changes nothing and carries nothing.
    Output releaseEndedWork(std::uint64_t notice, std::vector<std::string>& carried);
    // The block a send opens with: the notice's id, whether it is possibly repeated and why, then each line.
    static std::string endedWorkBlock(const std::vector<std::string>& lines, std::uint64_t id = 0,
                                      std::uint8_t repeat = 0);

    // ---- Why a driver is down, and an admin's start (docs/continuity.md, "Why a driver is down") ----
    // How the last driver ended: its exit as the host said it ("exited with status 0", "killed by signal 9"), and the
    // server's reason in a few words ("its harness had no usable login", "retired at idle for a new build", "it ended
    // by itself"). Empty before any driver ended. In this server's memory only: a swap or a restart starts with none.
    struct Ended {
        std::string exit;
        std::string why;
        bool operator==(const Ended&) const = default;
    };
    const Ended& lastEnd() const { return lastEnd_; }
    // Starting is held for a sign-in: the driver said its harness has no login it can use (an error no-credential, or a
    // credential with none), and nothing has lifted the hold since. Only the person gives a login, so an admin's start
    // never lifts it (Supervisor.tla sh, AdminNeverPastSignIn). `signInAccount` is the account it was held on.
    bool signInHeld() const { return signInHeld_; }
    const std::string& signInAccount() const { return signInAccount_; }
    // Why the AI shows down now (shownActivity() is Down), in a few words a friend can act on, or empty when it does
    // not show down: held for a sign-in (naming the account), starts held after failed starts (with the last cause), a
    // failed driver, a turn that ended in an error, a model limit waiting for the person's choice, no driver
    // configured, its place on another machine, or its AI not in ais.json.
    std::string downWhy() const;
    // Whether an admin's start could mend the AI now (adminStart would change it): it shows down for a reason a start
    // mends (failed starts, a failed driver, a turn that ended in an error), with a driver configured, its place here,
    // its AI in ais.json, the server not stopping, no model limit waiting for the person, and not held for a sign-in.
    bool adminStartable() const;
    // An AI with fleet admin asked nexus to start this AI's driver again (nexus_bus_status start; Drivers): only when
    // adminStartable(), else nothing. The hold lifts as a sign-in lifts it, and the failure shown is cleared as a
    // recovery clears it; what waits goes on (a driver starts for it), a recovery owed runs at its time, and with
    // nothing waiting the AI shows idle and its next prompt or message starts its driver. Never a login asked: a hold
    // for a sign-in is never lifted (Supervisor.tla AdminStart, AdminNeverPastSignIn, AdminStartMends).
    Output adminStart(Millis now);
    // ---- The person's restart (/restart in the AI's tab, `nexus-server restart-ai`; Drivers::restartAI) ----
    // A new launch that reads the files as they are now (the drivers file, the launcher's profile and the grants in its
    // config.json), resuming the same harness session as any start does (Supervisor.tla PersonRestart). The owner,
    // 2026-12-11: "Restart should restart. It takes priority." / "Just. Restart.": never refused, in any state.
    // Why no driver can start for it, in a few words after "the start failed: ", or empty when one can (CanStart): the
    // server stopping, its AI not in ais.json, no driver in the drivers file, or its place on another machine.
    std::string restartCannotStart() const;
    // The person's stop first, its own step (blankStep, as blankSlate runs it): what waits and what is queued are
    // dropped (another AI's message among them, in peerDropped so the hub tells its sender DROPPED) and the work is
    // stopped. Then it ends what runs and owes a start: an open turn's driver is ended once that turn has ended
    // (restartEnd_, by retire; a turn cut instead, past the stop's deadline or by an exit first, is ended for the
    // restart, never as a crash: restartCut); a driver starting, or idle with child agents or its harness's own work
    // about, is ended quietly at once, and they end with it. Where a driver can start (restartCannotStart() empty),
    // every hold on starting lifts (failed starts, a sign-in's, a missing login) but the credits' (kept, so nothing goes
    // to the account before its reset) and, for a restart not the person's, a sign-in's; the failure shown clears, and
    // a start is owed (relaunchOwed) that is given once no driver is alive, with nothing to send, even past a model
    // limit's or the credits' hold, never past a sign-in's; a start that then fails fails as any start does. Where none
    // can, what runs is still ended, and no start is owed. Whether the AI is stopped after it is the hub's
    // (Hub::applyMessage, Drivers::restartAI).
    // `person`: the person asked (/restart in the AI's tab); false for `nexus-server restart-ai` (an admin AI's or a
    // shell's), which never lifts a hold for a sign-in.
    Output restart(Millis now, bool person = true);
    // A start is owed by the person's restart (Supervisor.tla rl). In memory only: a server restart owes none, and
    // a swap waits until it is given (Drivers::swappable).
    bool relaunchOwed() const { return relaunch_; }
    // The open turn the person's restart stopped ends its driver at its end (Supervisor.tla re).
    bool restartEnds() const { return restartEnd_; }
    // Why the start a restart owed was dropped (Supervisor.tla DropOwed), once: Drivers reads it for `restart-ai`.
    std::string takeRestartFailed() { return std::exchange(restartFailed_, {}); }
    // How many drivers the person's restarts started, and how many of those said hello (Drivers: `restart-ai` waits
    // for the start's result).
    std::uint64_t relaunchStarts() const { return relaunchStarts_; }
    std::uint64_t relaunchesUp() const { return relaunchesUp_; }
    // The notice in flight will not be confirmed (a restart: why 1; its driver ended: why 2): it is to be sent again,
    // labelled, with the newer evidence seen meanwhile over the lines it supersedes.
    void resendEndedWork(std::uint8_t why);
    // Said to the AI at the front of its next send, once: who started its driver again, and why it
    // was down (Drivers, after adminStart). In this server's memory only.
    void noteStartedBy(std::string what) { startedBy_ = std::move(what); }

private:
    // A wake could open the next turn now: a driver at rest, nothing open or waiting, nothing that keeps it from
    // starting (the credits' holds are the caller's).
    bool wakeable(const std::string& prompt, bool allowCreditsHold = false) const;
    Supervisor() = default;
    void effect(Effect::What what, std::string text, std::uint64_t turn = 0);
    void command(Command::Kind kind, std::vector<std::string> argv = {}, std::string line = {});
    void receive(const driver::DriverMessage& message, Millis now);
    void flush(bool cut = false);   // cut: the block goes on after it (a message taken in mid-block)
    void cutOpen();
    Output into(const std::string& text, bool followUp, Millis now, bool person = true, bool goalCommand = false);
    // The queue's head, joined by `join` within the hub's text limit, written into the open turn as one steer, when the
    // driver takes it there now and nothing waits ahead of it (a prompt given back waits first, and the queue after it:
    // models/TakeQueue.tla QueuedOnceInOrder). Whether it was.
    bool queueIntoTurn(const std::string& join, Millis now);
    bool steering(const driver::DriverMessage& message, std::uint64_t open, Millis now);
    void giveBack();
    void cutWritten();
    void clearSteering();
    void clearContinuation();
    void markTurnAnswered(bool force = false);
    void liftCreditsHold();
    bool tryLimitWake() const;
    void markWorking();
    void owe(bool work, Millis now);
    void dropOwed();
    void recover(Millis now);
    // A system prompt (the server's kInterruptedPrompt, or a driver's wake) first among the waiting prompts: durable,
    // and no effect, so nothing shows it as the person's entry or as a notice; the transcript shows only the AI's turn.
    void putFirst(std::string prompt);
    // What ended the turn a recovery tells the AI to go on from (recover), as nexus recorded it.
    std::string recoveredWhy() const;
    // What ended the turn the end of a usage limit's wait tells the AI to go on from (tryLimitWake).
    std::string limitWhy() const;
    // Said once, with kInterruptedPrompt put first by a recovery or a limit's end (Config::interrupted).
    void tellInterrupted(const std::string& why);
    void popWaiting();
    void popQueued(std::size_t count);
    // `code` and `cause`: the failure the notice tells (Effect::problemCode); empty, the server's own report, `why`.
    void abandon(const std::string& why, Millis now, const std::string& code = {}, const std::string& cause = {});
    void end(const std::string& why, Millis now, const std::string& code = {}, const std::string& cause = {});
    void problem(const std::string& code, const std::string& cause);   // the effect just made tells this failure
    void endQuietly(Millis now);
    void restartCut(Millis now);
    void restartCutTurn(const std::string& why);
    void blankStep(Millis now, const std::string& clearGoal, bool markGoal);
    void close(Millis now);
    void stopOpen(Millis now);
    void take();
    void startDriver(Millis now);
    void writeNext();
    bool batchBus();
    std::vector<std::string> batchIds_;     // the members' header ids of the batch batchBus last joined
    void retire(Millis now);
    bool weaker() const;
    void stopWeaker(Millis now);
    driver::Send sendOf(std::uint64_t turn, const std::string& prompt) const;
    void advance(Millis now);
    Output finish();
    std::string brokeProtocol(const std::string& what) const;

    // Every field below but config_, out_, the stale* marks, compacting_, startedBy_, lastEnd_, relaunch_ and restartEnd_ (a
    // swap waits for them: Drivers::swappable) and ending_ (what is
    // told of an end, in memory only) is in Snapshot: one added here goes there too, and into
    // snapshot(), adopt() and the swap record (server/swap_record.cpp), or a swap loses it. The stale* marks are not
    // carried: every swap sets them again for the driver alive (adoptedFromSwap), whatever the image before held.
    Config config_;
    sync::DriverState state_;
    std::vector<std::string> queue_;    // the session's queue, as the store holds it once the output is committed
    Phase phase_ = Phase::None;
    Stage stage_ = Stage::None;
    std::optional<Millis> deadline_;
    std::string openPrompt_;            // the open turn's prompt
    std::string gathered_;              // the open turn's text not yet in the session
    bool continuing_ = false;           // gathered_ goes on the block the last Reply cut (a steer, the entry limit)
    std::uint32_t childAgents_ = 0;
    std::vector<std::string> childLabels_;
    std::vector<std::string> childModels_, childEfforts_;
    std::string startedBy_;             // noteStartedBy, until the next send carries it
    Ended lastEnd_;                     // how the last driver ended (lastEnd), not carried by a swap
    std::string ending_;                // why the server is ending the driver alive, for lastEnd_ at its exit
    bool signInHeld_ = false;           // starting is held for a sign-in (signInHeld)
    std::string signInAccount_;         // the account it is held on
    // The driver's last busy line (driver::Busy): its harness does work of its own with no turn open, or will wake the
    // AI. Reset, with the count, when the driver exits. models/RpcWake.tla sBusy, GreyMeansStopped.
    bool harnessBusy_ = false;
    bool wakeNext_ = false;             // the oldest waiting prompt is the driver's wake: its send says so
    // A wake that came while a provider's stated wait or out-of-credits reset time held the account (OutOfCredits.tla
    // Arrive): sent once the wait passes (tick; Deliver), taken by the next turn sent before then. In memory only.
    std::optional<std::string> heldWake_;
    bool creditsHold_ = false;          // held_ was set because the account hit its limit with a future resetAt
    bool limitWake_ = false;            // interrupted work should resume automatically via kInterruptedPrompt at resetAt
    bool limitInterrupted_ = false;     // the active turn hit ErrorCode::UsageLimit before rotationExhausted ran
    bool turnAnswered_ = false;         // the open turn has already reported real progress (Text/Tool/ChildAgents)
    std::uint64_t lastWokeResetAt_ = 0; // last resetAt (Unix sec) we already auto-woke for, to prevent retry loops
    Millis lastNow_ = 0;                // most recent monotonic timestamp seen, for computing creditDeadline()
    sync::Duty lastDuty_ = sync::Duty::On;   // the presence presenceSeen last saw
    bool lastStopped_ = false;               // a stop seen (Config::stopped), until the person's prompt or stoppedSeen
    // The front of what waits is the person's own queued prompt, taken while the AI is stopped (take): it goes, as the
    // queue contract keeps it; nothing else waiting does.
    bool personNext_ = false;
    // Set by takeQueue: the next take joins the queued prompts with this text into one prompt. In memory only: a
    // server that restarts takes its queue one prompt per turn, each once, as before.
    std::optional<std::string> joinNext_;
    std::uint64_t blankTurn_ = 0;       // the turn a blank slate stopped: its done stops what outlives it (blankSlate)
    bool endAfterStop_ = false;         // a blank slate's harness, ended at its first idle point (blankSlate, retire)
    bool relaunch_ = false;             // the person's restart owes a start (restart, startDriver; Supervisor.tla rl)
    bool restartEnd_ = false;           // its stopped turn's end ends the driver (restart, retire; Supervisor.tla re)
    std::string restartFailed_;         // why the start the last restart owed was dropped (DropOwed), until read
    std::uint64_t relaunchStarts_ = 0;  // drivers started for a restart (relaunchStarts); in memory only
    std::uint64_t relaunchesUp_ = 0;    // of those, the ones that said hello
    bool relaunchStarting_ = false;     // the driver alive was started for a restart and has not said hello
    // The person's prompt stands right behind the pending goal clear (kPendingGoalClear): the clear goes, then it.
    bool clearWithPerson_ = false;
    std::uint64_t silentTurn_ = 0;      // the goal clear's turn: what the harness says of it is no reply
    bool pendingClear() const;          // the blank slate's goal clear waits first
    bool finished_ = false;
    int failed_ = 0;
    bool held_ = false;
    bool noCredential_ = false;
    std::string unreachable_;           // unreachable(); in memory only, learned again from the next start's turn
    bool turnErrored_ = false;          // the last turn opened has had an error reported for it; a new turn clears it
    bool limitErrored_ = false;         // that error was the account's usage limit (shownActivity: no break)
    Credits credits_;                   // out of credits (server/credits.h); in memory only
    bool crashed_ = false;              // the last driver failed (abandoned), and none has said hello since
    bool down_ = false;
    std::string lastFailure_;           // why the last driver ended, for the notice that holds starts back
    std::string lastCause_;             // the cause the driver gave with its last error, if any
    std::string lastFix_;               // and its fix
    // A limited start whose hello did not name "limit": the refusal held back until the driver's next line, its exit
    // or kLimitRefusalGrace, so that an error the driver writes after a stand-in hello (a launcher that could not
    // start the real driver) is what the person reads, not a limit the driver never got to (message, tick, exited).
    std::string limitRefusal_;
    std::string driverEmail_;           // registry email verified by the alive driver
    std::string driverAccount_;         // the account the driver alive was started under
    std::string driverCwd_;             // the directory it was started in
    bool driverLimited_ = false;        // whether it was started limited
    std::vector<std::string> driverReads_;      // and, limited, the old homes it was told it may read
    std::vector<std::string> driverKeepsOut_;   // and, limited, the directories it was told to keep out
    std::string driverModel_;           // the model and effort it was told (empty: the harness's default)
    // The usage windows the alive driver read out on its turns (driver::Quota: minutes and model to percent used). A
    // usage-limit error while Fable alone is used up (its weekly window at 100, the account's weekly window read and
    // under 100, the short one not at 100) is Fable's own limit, a model limit (Glenn, 2026-12-02: the session "is
    // still out of credits" after a /model to Opus, on an account that had credits). Reset at each driver's start.
    std::map<std::pair<unsigned, std::string>, unsigned> driverQuota_;
    sync::SessionUsage sessionUsage_{};
    bool sawSessionUsageTokens_ = false;
    std::string driverEffort_;
    bool driverAdmin_ = false;          // whether it was started with no sandbox (--no-sandbox)
    bool retiring_ = false;             // it is being ended for a change of account or place (or a setting put back)
    bool staleBuild_ = false;           // the driver alive runs the build before a swap (adoptedFromSwap)
    bool staleReportsWork_ = true;      // its harness reports all its live work (adoptedFromSwap; Supervisor.tla Init)
    bool staleHeld_ = false;            // its AI says retire_at_idle false (adoptedFromSwap, setRetireAtIdle)
    // A compaction under way (compacting()). Not carried by a swap either: the build after it shows no "Compacting…"
    // until the adopted driver's end, which still stores the one "Compacted"; so a swap can only hide the bubble for
    // the rest of a compaction, never leave it standing.
    bool compacting_ = false;
    void compactionCleared(const char* why);
    bool driverSteers_ = false;         // the alive driver's hello named steer, follow-up, settled
    bool driverFollowsUp_ = false;
    bool driverSettles_ = false;
    std::uint64_t nextWritten_ = 1;     // the next steer or follow-up's id: from 1, never reused in this server
    std::vector<Written> written_;      // written into the open turn, oldest first
    // When each of written_ was written, by id: not in the snapshot (a swap's record does not carry it), so one adopted
    // across a swap has no known age (held).
    std::map<std::uint64_t, Millis> writtenAt_;
    driver::Queue reported_;            // the driver's last whole queue report for the open turn
    std::set<std::uint64_t> everReported_;  // every id it reported for the open turn
    bool settled_ = false;              // the open turn's settled has arrived
    bool turnErrorRecovers_ = false;    // the open turn's error is one a recovery is owed for (not a limit)
    int recoveries_ = 0;                // recoveries run in the window that ends at forgetAt_
    Millis forgetAt_ = 0;
    bool owed_ = false;                 // a recovery is owed, run at recoverAt_
    bool owedWork_ = false;             // the AI was working when it broke: it is told to go on
    Millis recoverAt_ = 0;
    // Peer talk (models/PeerTalk.tla). Like the stale* marks, not in Snapshot and not carried by a swap, and in memory
    // only: a swap or a restart forgets them, and what follows is shown in full, which claims least (nothing hidden).
    // peerWaiting_: the bus messages admitted to wait, which open turns of their own (at most kPeerWaiting, oldest
    // dropped: one dropped opens a turn shown in full). peerWritten_: the ids of the bus messages written into the
    // open turn, so one given back at its done waits as peer talk again. peerTurn_: the open turn is peer talk.
    static constexpr std::size_t kPeerWaiting = 64;
    std::deque<std::string> peerWaiting_;
    std::set<std::uint64_t> peerWritten_;
    bool peerTurn_ = false;
    Output out_;                        // the output of the event in progress
};

} // namespace nexus::server
