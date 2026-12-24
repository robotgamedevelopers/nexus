// nexus-server's sessions: what the clients' actions do to them, and the down state (sync/sessions.h) every client is
// sent. Every decision is the server's, made here against the sessions it holds: which session a create makes and
// with what, whether an ensure makes one, what a change of account, model or effort is, what a send, queue or stop to a
// session the server does not hold does (nothing: it is refused and counted). A window holds no state of its own but
// what it shows and what it prepares to send.
//
// A session's id is minted by the store (SessionStore::nextId): from 1, never reused, across restarts. A session is
// never removed. Its AI is an attribute: several sessions may be with one AI. A session the person closes (a Close
// action) stays in the store, its transcript kept, but leaves the state every window receives, takes no change again,
// and frees its place under the limit on sessions (models/SessionLife.tla).
//
// A prompt sent in a session goes to its Responder: in nexus-server, the session's driver supervisor
// (server/drivers.h), which puts the prompt in the transcript and writes it to the AI's driver, whose replies it
// adds later (commit). Without a Responder (the tests, and the link's walk), the prompt is followed by a placeholder
// reply, "(received)", so that a round trip shows. A queued prompt goes in its queue (and to the Responder, which takes
// it from the queue's head at the end of a turn). A stop goes to the Responder at once, and changes no session of its
// own. A change of account, model or effort goes to the Responder once it is durable: it applies from the next turn.
//
// An AI's reply as it grows is a session's open entry (setOpen): the newest entry of the session's state, still
// open, kept in memory only and never in the store. When its block ends, the Responder commits the closed entry (and
// the open one goes): so the store holds each closed entry once, and a restart loses at most the open one.
//
// The sessions live in a SessionStore: MemoryStore keeps them in memory, for the tests and walks; nexus-server's
// DurableStore (server/durable.h) keeps them on disk (src/store). Each action is one step of the store: what it does to
// its session and the client's applied counter land together or not at all, so that after a restart the counter says
// exactly which of a reconnecting window's actions were applied. models/Link.tla is the model.

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "policy/host.h"
#include "sync/actions.h"
#include "sync/credit_checks.h"
#include "sync/friend_notes.h"
#include "sync/ledger.h"
#include "sync/merge.h"
#include "sync/secrets.h"
#include "sync/sessions.h"

namespace nexus::sync {

// What nexus-server keeps of a session's driver (server/supervisor.h) across restarts of the driver and of the server:
// the next turn number (from 1, never reused), the turn open (0 for none), the last session id the driver reported
// (the harness's own, the next start's --resume), and the prompts waiting for a driver, oldest first.
struct DriverState {
    std::uint64_t nextTurn = 1;
    std::uint64_t openTurn = 0;
    std::string session;
    std::vector<std::string> waiting;
    bool summary = false;       // the next send carries a summary of the conversation (server/supervisor.h setPlace)
    std::string sessionDir{};   // the directory the harness session was made in: resumed only there (empty: not known)
    std::optional<std::string> sessionAccount{};  // absent in older stores; empty means the accountless harness
    // The original request for a quota-interrupted turn. A fresh provider session continues it before queued work.
    std::string continuationPrompt{};
    std::vector<std::string> exhaustedAccounts{};
    bool modelLimitPending = false;
    // The AI was working (a turn open, or background agents its driver reports) as last committed. Kept as it was
    // while the server stops, so the next server knows which AIs a stop or a crash interrupted
    // (server/supervisor.h, "The session was interrupted"; models/ResumeInterrupted.tla).
    bool working = false;
    // Positions in waiting for which the hub requested a native goal. Older stores contain only ordinary prompts.
    std::vector<std::uint64_t> waitingGoals{};
    bool goalTurn = false;      // the open or quota-interrupted turn is a native goal operation
    std::vector<std::uint64_t> queuedGoals{};   // positions in the held queue, before delivery
    // The ids of the Nexus AIs' messages written in the open turn, kept in the same record as the step that opened it
    // or wrote into it (Hub::turnMailAfter), so that a restart that cuts it gives them again (Hub::cutTurnMail).
    std::vector<std::string> turnMail{};
    // What became of the background work of the session's last driver, as nexus knows it, one line per job or group
    // ("zsh (pid 102): ended: nexus asked it to stop at ..., and it was gone at ...", "...: finished on its own ...",
    // "...: outcome unknown"): owed to the AI at the front of its next send (Supervisor::endedWorkBlock), and kept until
    // its driver confirms that turn. Durable, so a restart before then still tells it (store tag 0xAE).
    std::vector<std::string> endedWork{};
    // A driver was started for this session and nexus has not seen it end. Durable: a server that restores a session
    // with it set never saw that driver end (a crash, a kill, a power loss, a failed swap), so what it ran is unknown,
    // and is said so (Supervisor's constructor), never guessed.
    bool driverLive = false;
    // The notice those lines are, until the AI's driver confirms it received it (Supervisor::message): its stable id
    // (the session's next turn number when the notice was made, so never reused in the session; 0: no notice
    // pending), the turn that carried it (0: not yet written to a driver), and why it is being sent again, when it is
    // (0: it is not; 1: nexus restarted, 2: its driver ended, before the turn that carried it was confirmed). The
    // lines stay in the store until then.
    std::uint64_t endedWorkId = 0;
    std::uint64_t endedWorkTurn = 0;
    std::uint8_t endedWorkRepeat = 0;
    // Newer evidence about lines of a notice in flight (a read after the end showed a process gone), kept durably in
    // the step that saw it, apart from the notice, so neither a restart nor the notice's confirmation loses it: it
    // supersedes the matching line, marked as an update, when the notice is sent again, and becomes the next notice
    // once the one in flight is confirmed (sync::supersedeEndedWork; models/EndedWork.tla Verify).
    std::vector<std::string> endedWorkLater{};
    bool operator==(const DriverState&) const = default;
};

// What the server holds of one session: what it is, its whole transcript, its queue, and its driver's state.
struct StoredSession {
    SessionInfo info;
    std::vector<EntryRef> transcript;
    std::vector<std::string> queue;
    DriverState driver;
    // Original driver envelope for each bus entry, indexed by its position in transcript. Server-only.
    std::map<std::size_t, std::string> busPrompts{};
    // When each entry of transcript was stored, in ms of the server's wall clock, by its position (0, or missing at
    // the end: an entry from before entries had a time, or a store with no clock). Server-only: /merge orders every
    // session's entries by it (sync/merge.h).
    std::vector<std::uint64_t> entryMs{};
};

// One change to a session: an entry at the end of its transcript; or (entry null) a prompt at the end of its queue;
// or (driver set) its driver's state, replaced whole; or (take set) the oldest prompt of its queue leaves it; or (info
// set) what it is, replaced whole: a step whose first change is an info makes the session, when the store does not
// hold it and its id is the store's next.
struct SessionChange {
    EntryRef entry;
    std::string prompt; // queued text, or the original driver envelope when appending a Bus entry
    std::optional<DriverState> driver = std::nullopt;
    bool take = false;
    std::optional<SessionInfo> info = std::nullopt;
    bool clearTranscript = false;
    // The session closes: the last change of its step. It stays in the store as it is, and takes no step again.
    bool close = false;
    // With close: the close is an archive (Command-W), which a load may undo; archivedMs is when (the server's wall
    // clock, ms; 0: not known). A close without it is final (/close).
    bool archive = false;
    std::uint64_t archivedMs = 0;
    // The first change of a step to an archived session: it is open again, under its own id, with its transcript,
    // queue and driver as they were archived, then the step's other changes (Hub::loadSession cleans its driver).
    bool load = false;
    // With entry: when it was stored, in ms of the server's wall clock (0: not known). The hub stamps every entry it
    // commits (Hub::storeCommit); the store keeps it in the entry's tail (docs/formats.md).
    std::uint64_t atMs = 0;
};

// The take change: the oldest queued prompt leaves the queue.
SessionChange takeQueued();
// The info change.
SessionChange infoChange(SessionInfo info);
// The close change.
SessionChange closeChange();
// The archive change: a close a load may undo, archived at `ms` (0: not known).
SessionChange archiveChange(std::uint64_t ms);
// The load change, first in its step.
SessionChange loadChange();

// One archived session, as a page of them lists it (SessionStore::archivedPage): its id, what it is (its archivedMs
// set), and the person's first prompt in it, for a session from before names (sync/tab_sessions.h sessionLabel).
struct ArchivedSession {
    SessionId id = 0;
    SessionInfo info;
    std::string firstPrompt;
};

class SessionStore {
public:
    virtual ~SessionStore() = default;
    // The open sessions: find, size and ids know only these. A closed session is kept (closedIds), never found.
    virtual const StoredSession* find(SessionId id) const = 0;
    virtual std::size_t size() const = 0;   // how many open sessions it holds: what the limit on sessions counts
    virtual std::vector<SessionId> ids() const = 0;     // in order
    virtual std::vector<SessionId> closedIds() const = 0;   // the closed sessions it keeps, in order
    virtual bool closed(SessionId id) const = 0;
    // An archived session is a closed one that a load may open again (SessionChange::archive, load); every other
    // closed session is closed for good.
    virtual bool archived(SessionId id) const = 0;
    // Up to `count` of AI `ai`'s archived sessions with ids below `before` (0: no bound), newest (highest id) first.
    virtual std::vector<ArchivedSession> archivedPage(const std::string& ai, SessionId before,
                                                      std::size_t count) const = 0;
    // An archived session as it was archived (its transcript, queue and driver); none for any other id.
    virtual std::optional<StoredSession> archivedSession(SessionId id) const = 0;
    // The id the next session made gets: one past every id ever minted, from 1. Durable: a restart never lowers it.
    virtual SessionId nextId() const = 0;
    // One step, all or none: `changes` to session `id`, and, when `client` is not empty, that client's applied counter
    // set to `num`. A session the store does not hold is made only by a step to id nextId() whose first change is an
    // info; a step with no changes names no session (id 0); a step to a closed session, or with a change after a close,
    // is refused, but for a step to an archived session whose first change is a load (its id is unchanged, and it
    // counts toward size() again). False, with why, when the step was not taken; a store that failed to write takes no later step
    // either (failed()).
    virtual bool commit(SessionId id, const std::vector<SessionChange>& changes, const std::string& client,
                        std::uint64_t num, std::string* why) = 0;
    virtual std::uint64_t applied(const std::string& client) const = 0;   // 0 for a client never seen
    // Every client whose name starts with `prefix`, and its counter, in name order (sync/ledger.h).
    virtual std::vector<std::pair<std::string, std::uint64_t>> appliedFrom(const std::string& prefix) const = 0;
    virtual bool failed() const = 0;
};

// Whether a step of `changes` to session `id` may be taken by a store that holds `had` (null: not held; for a load,
// the archived session) and whose next id is `next`: refused with why otherwise. Both stores apply this one rule.
bool stepFits(SessionId id, const StoredSession* had, SessionId next, const std::vector<SessionChange>& changes,
              std::string* why);

// Apply a validated, committed change to either store's in-memory session.
void applyStoredChange(StoredSession& session, const SessionChange& change);
// A step's changes, in order, to a session the store holds (`made`: the step makes it), with the rule that keeps
// SessionInfo::clean, the same as store::Store::apply's on commit and replay: the info that makes the session sets it,
// any later info keeps it as held, and an entry but a notice, an AI's or a tool's (keepsClean), a queued prompt, a
// cleared context or a close clears it.
void applyStoredStep(StoredSession& session, bool made, const std::vector<SessionChange>& changes);

class MemoryStore : public SessionStore {
public:
    const StoredSession* find(SessionId id) const override;
    std::size_t size() const override { return sessions_.size(); }
    std::vector<SessionId> ids() const override;
    std::vector<SessionId> closedIds() const override;
    bool closed(SessionId id) const override { return closed_.contains(id); }
    bool archived(SessionId id) const override { return archived_.contains(id); }
    std::vector<ArchivedSession> archivedPage(const std::string& ai, SessionId before, std::size_t count) const override;
    std::optional<StoredSession> archivedSession(SessionId id) const override {
        if (!archived_.contains(id)) return std::nullopt;
        return closed_.at(id);
    }
    SessionId nextId() const override { return next_; }
    bool commit(SessionId id, const std::vector<SessionChange>& changes, const std::string& client,
                std::uint64_t num, std::string* why) override;
    std::uint64_t applied(const std::string& client) const override;
    std::vector<std::pair<std::string, std::uint64_t>> appliedFrom(const std::string& prefix) const override;
    bool failed() const override { return false; }

private:
    std::map<SessionId, StoredSession> sessions_;
    std::map<SessionId, StoredSession> closed_;
    std::set<SessionId> archived_;
    std::map<std::string, std::uint64_t> applied_;
    SessionId next_ = 1;
};

// The bounds that keep every diff small (sync/sessions.h): no single text larger than `text` bytes, at most `sessions`
// sessions, and each transcript's tail by `tail`. A session's queue holds any number of prompts, each within `text`:
// no prompt is refused for how many wait or their total size (Glenn, 2026-11-30). With the defaults a diff from the
// empty state is at most 16 sessions of (a 32 KiB closed entry or a 16 KiB tail) and a 32 KiB open entry, about 1 MiB,
// plus what the queues hold; these numbers follow from the limits and are not measured. The queues have no bound, so a
// diff can be past the 4 MiB mosh carries in one frame (its compressor's buffer, mosh src/network/compressor.h): each
// link's pacer (sync/pacer.h) then sends the queues over several frames, each prompt once and in order, and a diff of
// format 7 sends only the prompts a queue gained (models/QueueFrames.tla). A session's account, model and effort are
// each at most `setting` bytes of printable ASCII.
struct Limits {
    std::size_t text = 32 * 1024;
    std::size_t sessions = 16;
    std::size_t setting = 64;
    std::size_t aiName = 64;
    Tail tail;
};

extern const char* const kReceived;         // the placeholder reply: "(received)"
extern const char* const kDefaultHarness;   // the harness of a session made with no Responder: "claude"

// A driver's state after the blank slate (Responder::blankSlate): what waits for the driver keeps only other AIs'
// messages (sync::busPrompt; models/BusMail.tla NoLoss), with their goal marks, and no continuation is owed.
DriverState blankDriverState(const DriverState& state);

// What a send, a queue, a stop and a change of a session's settings do once they are within the hub's limits.
using AccountRoutes = std::map<std::string, std::string>; // AI to installed account-capable provider

class Responder {
public:
    virtual ~Responder() = default;
    // What a session made with `aiName` is when it copies from no other: its harness, and the AI's default
    // account, model and effort.
    virtual SessionInfo defaults(const std::string& aiName) const = 0;
    // A responder with fixed per-AI drivers advertises them. Others can accept any linked provider.
    virtual std::optional<AccountRoutes> accountRoutes() const { return std::nullopt; }
    // The changes a send of `prompt` makes to session `id` (the person's entry and anything after it, or a notice that
    // refuses it), which the hub commits in one step with the client's counter.
    virtual std::vector<SessionChange> send(SessionId id, const std::string& prompt) = 0;
    // Only an explicit native goal action reaches this entry point. Ordinary input goes through send().
    virtual std::vector<SessionChange> sendGoal(SessionId id, const std::string& prompt) { return send(id, prompt); }
    // The same for a goal reminder (/goal): the server's prompt, not the person's. A responder may hold it back while
    // nothing but the person's own prompt may go to the session's account (out of credits until a reset time).
    virtual std::vector<SessionChange> remind(SessionId id, const std::string& prompt) { return send(id, prompt); }
    // Whether the send or reminder just prepared went to the session's driver (Drivers: a supervisor took it), or was
    // refused with a notice (no driver for the AI, the AI not in ais.json). A goal is only shown once its text reached
    // the driver (Glenn, 2026-12-02: "Advertising a goal feature and drawing it in big gold bar ... then it does
    // nothding... is pretty lame"; docs/goals.md).
    virtual bool admitted() const { return true; }
    // The harness's own goal command for a session that runs `info` (docs/goals.md, "Per harness"): "/goal" for
    // Claude Code and Codex, whose drivers report the outcome (driver::GoalReport). Empty: the
    // harness has no native goal Nexus drives, and the goal is its text, as typed, every five minutes.
    virtual std::string nativeGoal(SessionId, const SessionInfo&) const { return {}; }
    // Prepare a literal prompt from the bus. On acceptance, return the driver's state changes without a person's
    // transcript entry. On refusal, set why. The hub finishes either outcome through sent().
    virtual std::vector<SessionChange> prepareBus(SessionId, const std::string&, std::string& why) {
        why = "The session has no message bus responder.";
        return {};
    }
    // Whether another AI's message to session `id` waits now for a reason of the responder's: its account is out of
    // credits until the reset time (Supervisor::creditsHeld). The hub then holds a Nexus AI's message (Hub::sendBus).
    virtual bool busHeld(SessionId id) const { (void)id; return false; }
    // Whether the bus message prepareBus admitted last is peer talk: it opens a turn of its own, or goes into a turn
    // another AI's message opened that the person has not written into (docs/peer-talk.md, models/PeerTalk.tla). Its
    // entry is marked so (SessionEntry::peer). False for a responder that does not tell.
    virtual bool busPeer() const { return false; }
    // The changes a queue of `prompt` makes: the prompt at the end of the queue first, then anything that follows (the
    // oldest taken at once, when the AI is free), committed the same way.
    virtual std::vector<SessionChange> queue(SessionId id, const std::string& prompt) = 0;
    // Drivers with queued command provenance preserve a person's Queue intent. Others submit as before.
    virtual std::vector<SessionChange> queueGoal(SessionId id, const std::string& prompt) { return sendGoal(id, prompt); }
    // The changes a stop of the AI's work in session `id` makes (a start cancelled: its prompt no longer waiting,
    // and a notice; none for an open turn or nothing running), committed the same way.
    virtual std::vector<SessionChange> resetContext(SessionId, const DriverState& state, bool compact) {
        DriverState fresh;
        fresh.nextTurn = state.nextTurn;
        fresh.summary = compact;
        return {{nullptr, {}, fresh}};
    }
    virtual std::string aiInfo(const std::string&) const { return {}; }
    virtual std::string catalog(const SessionInfo&) const { return {}; }
    virtual std::vector<SessionChange> stop(SessionId id) = 0;
    // The blank slate of session `id` (Hub::blankSlate; Glenn, 2026-12-09): its work stopped as stop() stops it, its
    // `queued` prompts (the store's queue) dropped, and what waits for its driver dropped but another AI's message
    // (blankDriverState), committed the same way. Responder::stop() alone keeps the queue (an archive's own stop of
    // its session's turn, kArchiveClose); the person's Stop never comes to it bare, but goes through Hub::blankSlate.
    // `clearGoal`: the harness's own command that clears its native goal, when it holds one (nativeGoal + " clear").
    virtual std::vector<SessionChange> blankSlate(SessionId id, std::size_t queued, const DriverState& state,
                                                  const std::string& clearGoal = {});
    // The blank slate's wakes: every wake AI `ai` set for itself, one-shot or repeating, cancelled (sync::
    // cancelSelfWakes); how many. None for a responder that keeps no wakes.
    virtual std::size_t cancelSelfWakes(const std::string& ai) {
        (void)ai;
        return 0;
    }
    // Seals uncommitted streaming AI text before a mid-turn notice/command commits so the notice renders below it.
    virtual std::vector<SessionChange> flushGrowing(SessionId id) {
        (void)id;
        return {};
    }
    // The changes an empty Enter makes when the server policy takes the queue (ActionKind::TakeQueue): the open turn
    // stopped as by stop(), and the queued prompts, joined by `join`, the next turn's one prompt. None for a responder
    // that runs no turns.
    virtual std::vector<SessionChange> takeQueue(SessionId id, const std::string& join) {
        (void)id;
        (void)join;
        return {};
    }
    // Whether the store took the step of the send, queue or stop just given. Only once it did may the responder act
    // on it.
    virtual void sent(SessionId id, bool committed) = 0;
    // Session `id` is now `info` (its account, model or effort changed), durable: from its next turn on.
    virtual void configured(SessionId id, const SessionInfo& info) = 0;
    // The person switched session `id` to another account (a SetAccount the hub committed: /account, the card, the
    // touch menu, a sign-in that finishes a switch), just after configured(): the AI is told to go on there
    // (Supervisor::accountSwitched). Never for a refused switch, a change of model or effort, or the server's own
    // change of account (a rotation at a limit, a reload).
    virtual void accountSwitched(SessionId id) { (void)id; }
    // A person's /model or /effort took, in the server's log (Glenn, 2026-11-30: "the server log has no model-change
    // line"): `line` reads as the confirmation does, "model: <id>, effort <level>".
    virtual void settingChanged(SessionId id, const std::string& line) { (void)id; (void)line; }
    // Session `id` was just made, durable: what the responder shows of it from the start (its activity).
    virtual void made(SessionId id) { (void)id; }
    // The login of `account` just arrived (the secret dialog stored it): it counts as signed in from now, without a
    // restart, and each of its sessions held back for want of it goes on.
    virtual void signedIn(const std::string& account) { (void)account; }
    // Session `id`'s AI was just taken out of ais.json (`present` false), its notice durable, or put back
    // (true), its session settled: taken out, what runs in it is stopped and its driver ended, its prompts kept; put
    // back, they go on (models/Supervisor.tla RemoveAI, AddBack). Also, for every session, once the first registry
    // is applied after none was held: whether its AI is in it (Learn).
    virtual void present(SessionId id, bool present) {
        (void)id;
        (void)present;
    }
    // Session `id` was just closed, durable: its driver is ended, and nothing of it is written again.
    virtual void closed(SessionId id) { (void)id; }
    // Archived session `id` was just loaded, durable, its driver's state cleaned (Hub::loadSession): what is left of
    // its archived driver goes unread, and it resumes as a restart resumes a session, its next driver on the harness's
    // own session (DriverState::session).
    virtual void loaded(SessionId id) { (void)id; }
};

// Where the secret dialog's effects go besides the sessions (sync/secrets.h): each asker's one answer, and the log's
// lines. The notes go into the asker's session as notices, by the hub.
class SecretEvents {
public:
    virtual ~SecretEvents() = default;
    virtual void answered(const SecretReply& reply) = 0;
    virtual void logged(const SecretLog& line) = 0;
    // Every note, whether or not its asker's session is held (the walk reads them).
    virtual void noted(const SecretNote& note) { (void)note; }
    // A line of in-app sign-in's (sync/signin.h) for server.log: never a URL, a code or a token.
    virtual void signInLogged(const std::string& line) { (void)line; }
};

// What in-app sign-in does outside the hub (server/signin_runner.h): start the account's `claude setup-token` for flow
// `id`, end it, and replay a window's callback to its listener on the server's loopback.
struct SignInHooks {
    std::function<void(std::uint64_t id, const std::string& account)> start;
    std::function<void(const std::string& account)> stop;
    std::function<void(std::uint64_t id, const std::string& account, const SignInTarget& target,
                       const SecretValue& query)> replay;
    // Hand a pasted code to flow `id`'s waiting process (SignInDesk::code took it): once, never logged.
    std::function<void(std::uint64_t id, const std::string& account, const SecretValue& code)> code;
    // Whether any linked window reads sign-ins (its link of format kSignInFormat or later). Unset: taken as yes. When
    // windows that take a paste are linked but none of them reads sign-ins (each from a build before them), an
    // account is asked for by a paste instead (Hub::signInWindowsChanged).
    std::function<bool()> takers;
};

// Where the accounts and AIs are kept between runs: nexus-server's config repository (server/config_repo.h), the
// files accounts.json and ais.json a person or an AI edits by hand. The hub hands it the registry an action makes
// before it takes that registry as its own, with a one-line message saying what changed and who asked; refused (with
// why: the files hold hand edits not yet applied, or the disk failed), the hub keeps the registry it had.
class AccountsKeeper {
public:
    virtual ~AccountsKeeper() = default;
    virtual bool keep(const accounts::Registry& registry, const std::string& message, std::string* why) = 0;
};

// Empty when all account choices fit a window snapshot. Also checked when reading committed or edited config.
std::string accountRosterProblem(const accounts::Registry& registry);

// The most bytes of an AI's readiness reason, and of its fix, carried to the windows (Hub::setHealth cuts a longer one
// at a character's start): 256 AIs at both caps add 512 KiB, inside the quarter of a snapshot the roster may use.
inline constexpr std::size_t kHealthTextBytes = 1024;

// A Nexus AI's native send to an AI outside Nexus (Hub::sendBus), for the server to send on the message bus as that
// AI (server/bus_relay.h, docs/accounts.md "AIs outside Nexus"). replyTo is a message bus id, or empty.
struct BusRelayAsk {
    std::string ai, to, subject, body, replyTo;
};

// An AI as a window's AddAI adds it (Hub::placeNewAIs): limited, no accounts yet, and one instance on `machine` in
// `home`/NexusWorkspaces/<name>; no instance when either is not given or not valid.
accounts::AI addedAI(const std::string& name, const std::string& machine, const std::string& home);

class Hub {
public:
    // The state starts as every session the store already holds. Actions go to `responder` when one is given.
    explicit Hub(SessionStore& store, Limits limits = {}, Responder* responder = nullptr,
        std::function<std::string()> bundlePath = [] { return std::string(); });

    // The enabled bus senders in each recipient's Nova profile. Returns true when a displayed roster changed.
    bool setBusSenders(const std::map<std::string, std::set<std::string>>& names);

    // Applies one action (each once: the link's Applier sees to that), deciding against the sessions the store holds.
    // A send gives the responder's changes, or without one the prompt and then the placeholder reply; a queue puts the
    // prompt in the session's queue (with the responder's changes after it); a stop gives the responder's changes, or
    // none. A create makes a session with its AI, copying the account, model and effort of the session it names,
    // or the AI's defaults; an ensure does the same with the defaults, only when the AI has no session (else
    // it changes nothing, and is not refused). A set changes the session's account, model or effort.
    //
    // Refused, changing no session but counted: an action naming a session the store does not hold (nothing is made
    // for it); a create or an ensure past the limit on sessions, with an AI name empty or too long, or carrying
    // text; a create copying a session the store does not hold; a stop carrying text; a close of a session closed
    // already, of the primary conversation, or carrying text. Refused with a notice in the session's transcript: a
    // prompt empty or past the limits, a setting too long or not printable. Even during a turn or with queued work,
    // a close takes the session out of the state, its transcript kept in the store (nothing
    // written into it: the server log says it was closed or archived), and tells the responder (Responder::closed). Either way, with
    // `client` given, the store's counter for it becomes action.num in the same step, and `why` says why. Returns
    // false when refused, or when the store did not take the step (failed() then says whether it can take any more).
    bool apply(const Action& action, std::string* why = nullptr, const std::string& client = std::string());

    static constexpr std::uint64_t kGoalIntervalMs = 5 * 60 * 1000;
    void goalsWith(std::function<std::uint64_t()> clock) { goalClock_ = std::move(clock); }
    // Where a goal's life is told (server.log): set, a reminder sent or passed over, stopped. Each line names the session
    // and its AI and gives the goal's length, never its text, as no prompt's text goes to the log (docs/goals.md).
    void goalsLogWith(std::function<void(const std::string&)> log) { goalLog_ = std::move(log); }
    // Where the server tells what it once wrote into a conversation and no longer does (server.log): a session
    // archived or closed, a goal not set or refused by the harness, a sign-in refused, the server started again. The
    // server writes nothing of its own into a conversation; it logs (AGENTS.md; Glenn, 2026-12-04: "remove arll these,
    // log only."). One line each, "session <id> (<ai>): <what>", or "account <name>: <what>".
    void quietLogWith(std::function<void(const std::string&)> log) { quietLog_ = std::move(log); }
    bool serveGoals(); // due reminders, without reinterpreting their text as application commands
    // /merge and /close all (docs/merge.md, sync/merge.h, models/Merge.tla): each merge under way goes on as far as it
    // can now: the sessions whose live work ended are archived (the merged session says which it waits for, and why),
    // the one summary pass starts once all are, its answer opens the merged session and releases what was held for it,
    // and a failure loads the archived sessions back and says so. The server calls it on every pass. True when what a
    // window gets changed.
    bool serveMerges();
    // Each merge is kept in the store (a record under "nexus:merge:<ai>:<made>:<m|c>:<sources>", its phase the
    // counter), so a server that starts again takes up every one not done or failed (resumeMerges, from serverStarted
    // and the first serveMerges): what was archived stays archived, a pass that ran starts again, once.
    void resumeMerges();
    // The merge of `ai`'s sessions under way, for tests and the walk: none when no merge runs.
    struct MergeState {
        merge::Run run;
        SessionId made = 0;          // the merged session
        SessionId summary = 0;       // the summary pass's session, once it started (0: none)
        std::size_t summaryFrom = 0; // its transcript's size when the pass was sent: the answer follows
        std::vector<std::string> labels;
        std::string why;             // a failure's cause, said in the merged session
        std::string key;             // its record in the store
        SessionId typedIn = 0;       // the session the command was typed in (0: not known after a restart)
        std::vector<std::string> leftOut;   // sessions loaded back during the merge, left out of its summary
        std::string waitSaid;        // what the merged session was last told it waits for
        std::vector<std::string> lateBack;  // loaded back while the summary was written: in it, but not their later work
        bool cleared = false;        // /clear turned it into /close all: its session is an ordinary one, told nothing more
        std::map<SessionId, std::uint64_t> stopping;   // sources whose work it stopped, by the turn stopped (mergeStop)
        std::set<SessionId> stopped;                   // every source whose work it stopped, said if it fails
    };
    const MergeState* mergeOf(const std::string& ai) const {
        const auto it = merges_.find(ai);
        return it == merges_.end() ? nullptr : &it->second;
    }
    // The phase of `ai`'s newest merge as the store keeps it: "none", "waiting", "compacting", "done" or "failed".
    std::string mergePhase(const std::string& ai) const;
    // Whether session `id` is a merge's new session before its opening went out, or its summary pass's session: what
    // is sent to it waits (merged session) or is refused (summary pass).
    bool mergeHolds(SessionId id) const;
    bool mergePass(SessionId id) const;
    // The trace walk's crash (tests/sync/merge_walk.cpp, models/Merge.tla CrashMove): the next move of a held message
    // stops after its copy in the new session, before the mark that it moved, and this hub does nothing more, as a
    // server that stopped there. Test-only; the server never calls it.
    void testCrashAfterMailCopy() { crashAfterCopy_ = true; }
    // What the harness of session `id` said of its native goal (Responder::nativeGoal; driver::GoalReport): `state`
    // "set" with the goal's text, "cleared" (by /goal clear, or met), or "refused" with the harness's cause. Only this
    // makes a native goal active or stops it, so the goal shown is the one the harness holds. True when it changed
    // what a window gets.
    bool goalReported(SessionId id, const std::string& state, const std::string& text, const std::string& cause);
    // The harness's own name for session `id` (driver::SessionName: Claude Code's title, Codex's thread name; empty:
    // it holds none now), kept as its harnessName, cut as a label is (shortName); the label shows it unless the person
    // named the session (sessionLabel). True when it changed what a window gets.
    bool harnessNamed(SessionId id, const std::string& name);
    // An action applied outside the hub (a terminal's, server/terminal_host.h): only `client`'s counter moves to its
    // number, in the store's step, so that it is applied once across a reconnect. False, with why, when the store did
    // not take it.
    bool countAction(const Action& action, std::string* why, const std::string& client);
    // The server's terminals in the state every window receives (sync/terminal_state.h).
    void setTerminals(bool served, std::uint64_t epoch, std::vector<TerminalRef> terminals);

    // Admit this bus envelope once into the recipient's first session on its default instance. Its transcript
    // entry, pending turn and receipt commit together. The caller acknowledges the bus only after the batch flush.
    bool receiveBus(const std::string& recipient, const std::string& id, const std::string& sender,
                    const std::string& displayBody, const std::string& promptBody, std::string* why = nullptr);
    // The same for a message nexus itself sends (server/house.h): its ID is a name of lowercase letters, digits and
    // dashes ("house-edge-re-26391371"), not a bus stream ID, so it keeps its own receipt ("nexus:house:in:..."), and is
    // admitted once however many passes retry it. False, with why naming the recipient or the ID, when refused.
    bool receiveHouse(const std::string& recipient, const std::string& id, const std::string& sender,
                      const std::string& displayBody, const std::string& promptBody, std::string* why = nullptr);
    // `status text <words>`, `status open`, `status busy` and `status clear` set the asking AI's own line that friends
    // read with who (in memory: set again after a server restart); `status <open|busy|clear> text <words>` sets both.
    // nexus_bus_status: "pending" counts the messages waiting for the conversation's next turn and those written into
    // its open turn that the driver still holds (`held`, the supervisor's: each prompt and how many milliseconds ago it
    // was written, when known), so it never says "Waiting 0" while mail is held (Emma, 2026-12-02).
    std::string busStatus(SessionId from, const std::string& action,
                          const std::vector<std::pair<std::string, std::optional<std::uint64_t>>>& held = {});
    // What one Nexus AI is doing, from state the hub already holds (nexus_bus_status who; Glenn, 2026-12-02:
    // "Visibility is good and will help friends work together."). The one place a friend's state is read: who formats
    // it, and a change of it per AI is observed by comparing two of them.
    // With `withPrimary`, the primary conversation too (kPrimaryChat, in no ais.json), as `who` lists it.
    using FriendStatus = sync::FriendStatus;
    std::vector<FriendStatus> friends(bool withPrimary = false) const;
    // Whether a session runs as admin, as the server decides every admin check (server/driver_table.h isAdmin: ais.json's
    // admin, or the primary conversation with the drivers file's primary-admin): the seat friends() gives. None given,
    // no AI shows admin (the deny direction): the hub never reads admin from ais.json alone.
    void adminWith(std::function<bool(const SessionInfo&)> admin) { admin_ = std::move(admin); }
    // What session `id`'s child agents are working on (Supervisor::childLabels; in memory only): `count` children,
    // the first of them labelled by `labels`; and each one's model and effort as its harness reported them ("" for none;
    // /agents).
    void setChildren(SessionId id, std::uint32_t count, const std::vector<std::string>& labels,
        const std::vector<std::string>& models = {}, const std::vector<std::string>& efforts = {});
    // Whether session `id`'s turn is open right now (openTurn != 0 or harness-driven turn; separates mid-turn from
    // idle background children).
    void setTurnOpen(SessionId id, bool open);
    // Session `id`'s turn is stalled (server/turn_stall.h; rough edge re-f0f12c10): quiet since `quietSinceMs` (the
    // hub's clock) with `unconsumed` messages delivered into it since; or no longer (`unconsumed` 0). In memory only.
    // friends() shows its AI `stalled` while it works, and each admin AI is told (FriendNotes, kind stalled). `held`:
    // stalled instead for `unconsumed` messages written into the turn that its harness has not taken in, the oldest
    // written at `quietSinceMs`, its driver still talking (rough edge re-ad3be78a). Whether it changed.
    bool setStalled(SessionId id, std::uint64_t quietSinceMs, std::uint32_t unconsumed, bool held = false);
    // Session `id` started or restarted a driver process: marks the session so its returnSummary restores relevant
    // collaborator availability on resume.
    void noteDriverRestart(SessionId id);
    // Ready friend notes block formatted for session `id`'s next turn opening (`*at` carries the timestamp to pass to
    // friendNotesGiven after commit), flushing dirty friend observations first.
    std::string takeNotesCheck(SessionId id, std::uint64_t* at = nullptr);
    void friendNotesGiven(SessionId id, std::uint64_t at);
    // Why session `id`'s AI shows down now (Supervisor::downWhy; "" when it does not), and how its last driver ended
    // ("exited with status 0: its harness had no login it can use"; "" when none has): what nexus_bus_status who says of
    // a driver down (docs/continuity.md, "Why a driver is down"). In memory only.
    void setDriverEnd(SessionId id, std::string downWhy, std::string lastEnd);
    // The account is signed out as an AI's hold reads it (friends(), holdReason): refused in this run, or a verified
    // login not there. An admin's start of an AI on it starts nothing and asks for no login (Drivers::adminStart).
    bool signedOutOf(const std::string& account) const;
    // What each AI is told of its friends without asking (sync/friend_notes.h, models/FriendPush.tla). The server calls
    // it each pass; it reads the AIs only when a friend's state changed since (friendsChanged), at most once every
    // kFriendsEveryMs, and once every kFriendsHeartbeatMs for the changes time makes. True when it gave a note.
    bool serveFriendNotes();
    // Its two halves, unconditionally (the trace walk, tests): read every AI's state now and hold each change for the
    // AIs that take its kind; and give a new AI's note, in a turn of its own, to every AI that is not working and has
    // nothing queued or waiting. True when one was given.
    void observeFriends();
    bool wakeFriends();
    // A friend's state may have changed: the next serveFriendNotes reads them.
    void friendsChanged() { friendsDirty_ = true; }
    // The kinds of friend notes `ai` turned off (nexus_bus_status notify), durable in the store; 0: every one on.
    KindsOff notifyOff(const std::string& ai) const;
    const FriendNotes& friendNotes() const { return friendNotes_; }
    // Session `id`'s driver was started again to recover it (Supervisor's recoveries): counted for today, in memory.
    void noteRestart(SessionId id);

    // ---- Coming back (sync/ledger.h, docs/coming-back.md, models/Ledger.tla) ----
    // An AI's nexus_own or nexus_duty, from its session `from` (docs/driver-protocol.md, "The ledger"): action
    // "declare" (what, until, howToStop), "release" (id) or "list"; or "duty" (state "on", "available", "off" or
    // empty to ask; until, note). The answer, or empty with why. A declaration and a presence are durable in the store;
    // only the AI's own release ends a declaration, and only the AI's own call changes its presence.
    struct LedgerAsk {
        std::string action, id, what, until, howToStop, state, note;
    };
    std::string ledgerAsk(SessionId from, const LedgerAsk& ask, std::string& why);
    // The presence AI `ai` last set: on duty when it never set one.
    Presence presenceOf(const std::string& ai) const;
    std::vector<Ownership> ownedBy(const std::string& ai) const;
    // When session `id`'s conversation began, in ms of the hub's clock: the newest time the person started it fresh in
    // that session (/clear, or the fresh session /close all leaves), kept in the store as an applied key
    // ("nexus:fresh:<id>:<ms>"); 0 when never. A declaration made before it holds that conversation blue no more
    // (docs/coming-back.md: a fresh conversation gets none of it; Glenn, 2026-12-09: stop means grey).
    std::uint64_t conversationStart(SessionId id) const;
    // Waiting on a reply (docs/coming-back.md; models/StopGrey.tla Await; Glenn, 2026-12-12: "When you are waiting for
    // her reply, you should not have a grey pip, but a blue one."): an AI that sent another AI of this nexus a message
    // (sendBus) and has had none back from it since is waiting on work, not on the person. Whether one of those waits
    // holds session `id` blue at `now` (ms of the hub's clock): the session it was sent from (wakeSession: its AI's
    // continuing one once that is closed), sent in its current conversation (conversationStart), younger than
    // kAwaitReplyMs, and to a peer a reply may still come from (replyMayCome). Only pending work: refresh shows it
    // as the one rule allows (sync::pendingShowsWork), never while the AI is stopped. A message from the peer ends it
    // (sendBus), and so does the AI's blank slate (blankSlate); once replyMayCome says no, the wait is erased and never
    // comes back. Kept in memory only: a server that starts again holds
    // none, as the turn the message went in is gone too.
    bool awaitsReply(SessionId id, std::uint64_t now);
    // The peer whose reply holds session `id` blue at `now` (awaitsReply), the first by name; empty for none. What
    // who <name> says of the pip's why (pipWhy_).
    std::string awaitedPeer(SessionId id, std::uint64_t now);
    // The bound on one wait: an hour. A peer that is stopped, down, off duty, out of credits or done (at rest after it
    // ran since the message) ends a wait at once, so this only ends one whose peer stays at work on other things; a
    // longer wait is a nexus_own declaration or a wake (docs/coming-back.md), and a forgotten conversation is never blue
    // past it.
    static constexpr std::uint64_t kAwaitReplyMs = 60 * 60 * 1000;
    // The hub's clock now (goalsWith), in ms: what awaitsReply is asked at.
    std::uint64_t clockNow() const { return goalClock_(); }
    // The blank slate of AI `ai` (Glenn, 2026-12-09, 15:15 ET, "Yes fine"; his words: "I want to get it back to a
    // blank slate when I go /stop, when I go and close all sessions, or I go /stop all, I expect the same blank slate
    // after all tabs are closed."): the one server action every stop of the person's runs: /stop all (a stop that says
    // kStopAll), the close of the AI's last open session tab, and since 2026-12-10 a plain stop too (Command-Escape,
    // /stop, `nexus-server stop-turn`; Glenn: "stop clears queued prompts" / "its a blank slate. tabula rasa." / "It
    // means stop everything. The only thing not done is clearing the context."). In every open session of the AI its work is stopped at the harness, its
    // queued prompts are dropped, and what waits for its driver is dropped but another AI's message
    // (Responder::blankSlate); every wake the AI set for itself, one-shot or repeating, is cancelled
    // (Responder::cancelSelfWakes); every declaration on its ledger is dropped, nexus_ssh jobs' included (nexus_ssh has
    // no verb that stops a remote job, so a remote process the AI started keeps running: docs/coming-back.md). Nothing
    // is left to open a turn by itself, and the pip goes grey once the stopped turns are done (models/StopGrey.tla
    // BlankSlateEmpty, BlankSlateGoesGrey). That supersedes "Plain /stop and Command-Escape stop the session on screen
    // only and keep its queue". An archive's own stop (kArchiveClose) is its session's turn alone; /merge and /close all
    // stop each busy session they archive with this same per-session stop (blankSession), the queue dropped; neither
    // stops the AI itself (docs/merge.md). The server log says what it did. The conversation's context is never touched.
    // `carried`: another AI's messages that waited for a session's next turn when the person closed the AI's last
    // open session tab (the archive keeps that session's driver state): carried onto the session that remains, the
    // fresh one made for it when there is none, so friends' mail is never lost on either path (models/BusMail.tla
    // NoLoss; Johnny's review of #1223, 2026-12-09). /stop all carries none: there they stay in their open session
    // (blankDriverState). Both paths also stop the AI (setStopped; Glenn, 2026-12-09 evening, "stay stopped."), which
    // supersedes #1223's "given there as any message is": friends' mail is held, on both paths, until the person
    // prompts the AI (models/StopGrey.tla MailKept, NoTurnWhileStopped).
    struct CarriedMail {
        std::string prompt;     // as the driver was to be written it
        std::string display;    // its Bus entry's text, as the closed session showed it
    };
    void blankSlate(const std::string& ai, const std::vector<CarriedMail>& carried = {});
    // The blank slate's stop of one session `id` of AI `ai` (Responder::blankSlate, committed): its work stopped (its
    // turn, its child agents, its background work), its queue dropped, what waits for its driver dropped but another
    // AI's message; how many queued prompts it dropped (none when its step was not stored). blankSlate runs it on each open session of the AI; /merge on
    // each busy session it archives (docs/merge.md; Glenn, 2026-12-10: "Yes it should stop."), `record` (its stop
    // record, hub_merge.cpp) kept in the same step. `stopGoal`: the person's stop (blankSlate) stops the session's goal
    // too, in nexus and in the harness.
    std::size_t blankSession(SessionId id, const std::string& ai, const std::string& record = {}, bool stopGoal = false);
    // Stay stopped (sync/stop_rule.h; models/StopGrey.tla stoppedAI; Glenn, 2026-12-09 evening ET: "When I go /stop I
    // want everything to end. No timers. Don't wake up unless I talk to you. Also, I don't want other AIs to wake up
    // that AI on messaging." / "stay stopped."). Whether AI `ai` is stopped: from the person's stop (Command-Escape,
    // /stop, /stop all, its last session tab closed) until the person's own prompt to it (a send, a queue, an empty
    // Enter, a limit's choice). Kept in the store as an applied key, "nexus:stopped:<ai>", stopped while its count is
    // odd, so a server that starts again finds it stopped. While it is stopped nothing but the person opens a turn of
    // it: holdReason holds other AIs' messages and every wake for it, telling their senders why; its driver writes
    // nothing that waits (Supervisor::Config::stopped); no goal reminder goes; and only what runs shows at work.
    bool stopped(const std::string& ai) const;
    // Stop AI `ai`, or end its stop (`on` false), as `why` (for the log). Changes nothing when it already is so.
    // The hub holds it from that moment, the store's record or not: a failed write is logged as an error and written
    // again on each of the server's passes (deliverHeld), so a stop never drops held work and the person's prompt is
    // never left behind a stop the store kept.
    void setStopped(const std::string& ai, bool on, const std::string& why);
    // The notify settings kept before stopped became the person's stop, carried once to what they meant then
    // (turn-ended, session-broke, off-duty); `always`: mark it done even with nothing to carry.
    void carryNotifyKinds(bool always);
    // What is in flight for session `id`'s AI, as the server holds it now (nexus_own list, the return summary).
    // `waiting`, when given, is what waits in session id's driver now, in place of what the store last kept.
    // The mail held is read from the store first, so the ledger is whole from a server's first moment.
    LedgerView ledgerView(SessionId id, const std::vector<std::string>* waiting = nullptr);
    // The return summary owed to session `id`, whose driver is about to be written a turn's prompt
    // (Supervisor::writeNext): taken (the next asks afresh), with a blank line after it; empty when none is owed, or
    // when only a gap or an until time owes one and nothing is in flight. `waiting` is what still waits in its driver
    // once the turn has taken its prompt: the summary lists what is in flight besides what the turn itself gives.
    std::string returnSummary(SessionId id, const std::vector<std::string>* waiting = nullptr);
    // The server started (Drivers::start): every open session that has had a turn is owed a return summary.
    void serverStarted();
    // Session `id`'s AI is told to go on after a turn the server did not let finish while it ran (a recovery after a
    // turn's error or a driver's failure, the end of a usage limit's wait: Supervisor's kInterruptedPrompt): `why`, one
    // sentence, is owed to its next turn's return summary, with what it left running (docs/coming-back.md).
    void interrupted(SessionId id, std::string why);
    // A Nexus AI's nexus_bus_send (docs/driver-protocol.md, "Native peer messaging"): to another Nexus AI, by its
    // name or as nexus/<name>, delivered here and its receipt returned; to a name outside Nexus in the sending AI's
    // bus roster (setBusSenders), nothing is delivered here, and *relay (when given) is filled for the server to send
    // on the message bus as that AI, with an empty receipt and an empty why; to a name in neither, refused in why.
    //
    // A message to a Nexus AI that cannot take it now (its account signed out, prompts the person queued, out of
    // credits, or older held messages to it) is held, durably, and goes on by itself, oldest first, once it can
    // (deliverHeld): its sender is told QUEUED and why, never an error (Emma, 2026-12-01: a send to a signed-out AI
    // failed and was dropped, and one to a busy AI was an error though it queued; models/BusMail.tla NoLoss,
    // ReceiptTrue).
    std::string sendBus(SessionId from, const std::string& nonce, const std::string& to,
                        const std::string& subject, const std::string& body, const std::string& replyTo,
                        std::string& why, BusRelayAsk* relay = nullptr);
    // Where a Nexus AI's message is, by its id, for the AI that sent it (nexus_bus_status "delivery <id>", and the line
    // under a send's receipt; Stella, 2026-12-01: a receipt said accepted, not whether the friend's driver was woken):
    // one line, "DELIVERED ...", "QUEUED ..." (held by nexus, or given to the recipient's driver for its next turn)
    // with "WAKE FAILED ..." when its driver could not be started for it, each with its time. The state is the store's;
    // the time of each change is this server's, and one from before it last started is said to be not known. Empty
    // for an id the AI did not send.
    // A message written into the recipient's open turn is DELIVERED only once its harness has taken it in: one its
    // driver still holds (heldOf: the supervisor's held, its text and age) is WRITTEN, not read yet; and one given for
    // the next turn while the open turn holds messages its harness has not taken in says so, with how many and how old
    // (rough edge re-ad3be78a: 64 such said DELIVERED while Emma's harness had taken in none of them).
    std::string busDelivery(SessionId from, const std::string& id) const;
    // What session `id`'s driver holds of what was written into its open turn and its harness has not taken in: each
    // prompt, and how many milliseconds ago it was written when known (Supervisor::held). Set by the drivers.
    using HeldOf = std::function<std::vector<std::pair<std::string, std::optional<std::uint64_t>>>(SessionId)>;
    void setHeldOf(HeldOf heldOf) { heldOf_ = std::move(heldOf); }
    // Whether message `id` given to session `session` was returned.
    bool returned(SessionId session, const std::string& id) const;
    // The session message `id` was returned from, when the AI `sender` sent it (its mark says so); nullopt otherwise.
    std::optional<SessionId> returnedTo(const std::string& id, const std::string& sender) const;
    // A wake that is due (sync/notes.h): delivered once as a turn of `recipient`'s first session on its default
    // instance, never into an open turn. NotNow while that session has a turn open, or cannot take a message now (its
    // account signed out, the person's queued prompts, out of credits, older held messages): the caller keeps it and
    // asks again. Delivered also when it was already (its receipt is in the store, so a crash between the delivery and
    // the notes' write never delivers it twice; models/Notes.tla FiresOnce).
    // Gone: its recipient is no longer an AI of this nexus (not in the AIs list it holds), for good. Refused: not
    // delivered now for a cause that may pass (no AIs list held, a drivers-file problem, a recipient not yet in the
    // drivers' roster during a config reload, the store): the caller keeps it and tries again.
    enum class NoteDelivery { Delivered, NotNow, Refused, Gone };
    // `set`: the session a wake was set in (Wake::session; 0 for none or one from before): an AI's wake for itself
    // goes back to it while it is open (wakeSession), not to the AI's first session.
    NoteDelivery deliverNote(const std::string& recipient, const std::string& id, const std::string& author,
                             const std::string& display, const std::string& prompt, std::string* why,
                             SessionId set = 0);
    // Whether the store holds a delivery receipt naming wake delivery id `id` in `session`: its own, or a batch's of
    // overdue wakes (sync::batchId; a batch's `id` given to deliverNote names its wakes joined by '+').
    bool noteReceipted(SessionId session, const std::string& id) const;
    // The session a wake to `to` set in session `set` goes to: `set` while it is open and `to`'s (a wake an AI set for
    // itself, with several of its sessions open); else noteSession(to).
    SessionId wakeSession(const std::string& to, SessionId set) const;
    // The session a wake to `ai` is delivered in (0: none yet; one is made at delivery).
    SessionId noteSession(const std::string& ai) const;
    // Held messages go on: each recipient that can take mail now is given its oldest held message first, each in turn,
    // until one cannot be. Returns whether any went. The server calls it on every pass.
    bool deliverHeld();
    // Session `id`'s driver was written the Nexus AIs' messages `ids` (Supervisor Output::busIds: each from its own
    // envelope's header, never a body), in a turn's prompt or into its running turn: each is delivered, now. False
    // when the store did not take the step.
    bool busWritten(SessionId id, const std::vector<std::string>& ids);
    // The Nexus AIs' messages written in the turn open after a supervisor step (DriverState::turnMail), kept in the
    // same store record as that step (Drivers::changes): `before` as the store holds it, `after` the supervisor's state,
    // `written` the step's writes (Output::busWritten). A new turn starts the list again; no turn open, none.
    static std::vector<std::string> turnMailAfter(const DriverState& before, const DriverState& after,
                                                  const std::vector<std::string>& writtenIds);
    // A turn cut by a restart (Supervisor: "nexus-server restarted while ... was answering"): its messages from other
    // AIs (state.turnMail, kept in the record that opened the turn or wrote into it) may never have reached the driver,
    // as the bytes go only after the store's flush. Each given to session `id` comes back, in the order it was written,
    // to be given again once under its own id, and what its id says is queued again until it is written again
    // (models/BusMail.tla Crash, NoneOnlyInACutTurn). nullopt when the store did not take a step.
    struct CutMail {
        std::string id, sender, subject, prompt;   // prompt: as first given; replayPrompt is what goes again
    };
    std::optional<std::vector<CutMail>> cutTurnMail(SessionId id, const DriverState& state);
    // A cut turn's message as it is given again: the same envelope and id, then nexus's word to its recipient that it
    // may already have read and acted on it.
    static std::string replayPrompt(const std::string& prompt);
    // Put `replay` back in what waits, ahead of it (after a leading prompt `keepFirst` says is the server's own) and
    // in order; one already there is not put twice. Goals named by place move on. Returns how many went in.
    static std::size_t putBack(DriverState& state, const std::vector<std::string>& replay,
                               const std::function<bool(const std::string&)>& keepFirst);
    // A cut turn's message in session `id`, whose AI `to` is no longer of this nexus: marked RETURNED in one record,
    // and that is the whole return. What its id says to its sender is RETURNED, with why, through any restart and
    // after the cut session is closed (busDelivery); its sender, an AI still here, also finds it counted in its friend
    // notes at its next turn (FriendNotes::returned). Once marked it is never marked or counted again; nothing is made
    // or held for it, so a full store never fails a restart. False only when the store did not take the step.
    bool returnCutMail(SessionId id, const CutMail& mail, const std::string& to);
    // Session `id`'s driver could not be started while `waiting` waited for it: each Nexus AI's message among them is
    // marked, and stays queued for the next start.
    void busWakeFailed(SessionId id, const std::vector<std::string>& waiting);
    // A filtered (non-AI) delivery handled by a server from before 2026-11-30, which wrote its receipt to the store; a
    // filtered delivery's receipt is now its retained envelope (server/bus_attachment.h), and nothing writes this.
    bool hasIgnoredBusReceipt(const std::string& recipient, const std::string& id, const std::string& source) const;
    // Includes receipts admitted in the current batch. The bus acknowledgement still waits for its flush.
    bool hasBusReceipt(const std::string& recipient, const std::string& id) const;
    // A send to an AI outside Nexus (BusRelayAsk), by its session and nonce: noted in the store before it is sent on
    // the message bus, so that the nonce is never sent again, by this server or one after it (server/bus_relay.h;
    // models/BusRelay.tla NeverTwice). noteBusRelay is false, with why, when the store did not take it.
    bool busRelayNoted(SessionId from, const std::string& nonce) const;
    bool noteBusRelay(SessionId from, const std::string& nonce, std::string* why);

    // Changes that come from the server rather than a client (an AI's reply), in one step of the store, to a session
    // it holds. False, with why, when the store did not take it.
    bool commit(SessionId id, const std::vector<SessionChange>& changes, std::string* why = nullptr);
    // The person's prompt `prompt` in `session`, whose step so far is `changes`: when the session has no prompt name
    // yet, the info change that gives it one (SessionInfo promptName), appended to `changes` so it is written in the
    // prompt's own record (one record per client action: models/LoopPass.tla, bound by pass_walk). A slash command,
    // or a prompt with nothing on it, names nothing.
    static void nameFromPrompt(const StoredSession& session, const std::string& prompt, std::vector<SessionChange>& changes);

    // The AI's text still growing in session `id`, its open entry, after the stored transcript (empty: none). In
    // memory only. A session the store does not hold has none. Within the hub's text limit: longer text is refused
    // (false). `continues`: it goes on the block of the AI entry before it (SessionEntry::continues). `peer`: it is peer
    // talk (SessionEntry::peer). Returns true when the state changed.
    bool setOpen(SessionId id, const std::string& text, bool continues = false, bool peer = false);
    void setSessionUsage(SessionId id, const SessionUsage& usage);

    // What the AI of session `id` is doing now (sync/sessions.h Activity), as its Responder works it out: in memory
    // only, Idle until set. A session the store does not hold has none (false). Returns true when the state changed.
    bool setActivity(SessionId id, Activity activity, std::uint32_t agents = 0);
    // Whether session `id` has work only pending while no turn runs (`waiting`: an active one-shot self-wake, unreleased
    // ledger ownership), and work that runs (`running`: a file job). What runs shows as Working; what is only pending
    // shows as Working only as sync::pendingShowsWork allows: not while the AI is stopped, not while out of credits.
    bool setWaiting(SessionId id, bool waiting, bool running = false);

    // Whether the AI of session `id` is out of credits now (sync/sessions.h Credits, server/credits.h), as its
    // supervisor works it out: in memory only, not out until set. A session the store does not hold has none (false).
    // `credits.account` comes as the account's name (the supervisor's); the hub keeps and sends the text the bubble
    // shows for it, from the accounts registry: its email, else its label, else the name (creditsAccountText).
    // Returns true when the state changed.
    bool setCredits(SessionId id, Credits credits);
    // Whether the harness of session `id` is compacting its AI's context now (Supervisor::compacting): in memory
    // only, as the activity is; the window's "Compacting…" bubble. Returns true when the state changed.
    bool setCompacting(SessionId id, bool compacting);
    // The text the "Out of credits" bubble names `account` by (Glenn, 2026-11-30: "Out of credits on <account email>"):
    // its email, else its label, else the name itself; empty for none.
    std::string creditsAccountText(const std::string& account) const;
    // True when `harness` or `account` draws on fallback credits past included quota windows (Antigravity's
    // useG1Credits, or Codex accounts whose lookup reported extra credits available).
    bool accountHasFallbackCredits(const std::string& account, const std::string& harness) const;
    // Non-empty window summary (e.g. "7d 0% left") when `account` has a tracked quota window at 0% left that applies
    // to `model` on `harness` and has no fallback credits; empty otherwise.
    std::string zeroQuotaWindow(const std::string& account, const std::string& harness,
                                const std::string& model = {}) const;

    // Attention (sync/attention.h, models/Attention.tla): which sessions want the person. An AI's closed reply marks
    // a driver's error in plain words (an entry with a detail) marks its session NeedsYou, when no window views
    // it (commit); a turn's end (setActivity, from running to Idle) marks it NeedsYou when the AI's last text asks the
    // person something or the turn ran at least the policy's long_turn_seconds. A window's View sets what it views and
    // clears that session's mark. `clock` is the server's, in ms, for how long a turn ran; unset, no turn is long.
    // Where a per-session turn status lands (idle, thinking, running a tool, stopping), its end replaces the
    // running-to-Idle edge read here.
    void attentionWith(std::function<std::uint64_t()> clock) { attentionClock_ = std::move(clock); }
    // A window's links all ended: it views nothing.
    void windowGone(const std::string& client);
    const AttentionDesk& attention() const { return attention_; }

    // A notice of `kind` worded by the server policy (conversation.star's notice handler) from `fields`; an error in
    // the policy comes back as its own one line, never as nothing.
    std::string policyNotice(const std::string& kind, const std::map<std::string, std::string>& fields) const {
        return policy::noticeText(application_, bundlePath_(), kind, fields);
    }

    // The state every window receives: the sessions, the open secret requests and, once the hub holds a registry
    // (useAccounts(), applyAccounts()), its AIs in order (Sessions::ais); with no registry, none known.
    Sessions historyPage(SessionId id, std::uint64_t epoch, std::uint64_t first) const;
    // A page of AI `ai`'s archived sessions with ids below `before` (0: from the newest), newest first, at most
    // kArchivedPage: each a session with its info (archivedMs set) and, for one from before names, the person's first
    // prompt as its one entry (sync/tab_sessions.h sessionLabel). `nexus-server archived-page`; the window's Command-L.
    static constexpr std::size_t kArchivedPage = 20;
    Sessions archivedPage(const std::string& ai, SessionId before) const;
    const Sessions& state() const { return state_; }
    const Limits& limits() const { return limits_; }
    bool failed() const { return store_.failed(); }

    // The accounts and AIs (models/Accounts.tla). Until useAccounts(), the hub holds none, and a session's account
    // is any printable setting, as before accounts. From it on, every decision about a session's account is made
    // against `registry`, the one last applied (the config repository's committed files):
    //  - a create or an ensure takes the account of the session it copies when that is linked to its AI (or none),
    //    else the AI's default; a session on an account runs its provider's harness;
    //  - a set of a session's account takes one linked to its AI, or none, whatever its provider or sign-in, and is
    //    refused with a notice otherwise;
    //  - the account actions (AddAccount ... SetDefault) change the registry, kept by `keeper` first;
    //  - after every change of the registry, and at useAccounts(), the sessions are settled: each on an account no
    //    longer linked to its AI moves to the AI's default when signed in, else its first signed-in linked
    //    account, else none, and each whose account's provider changed takes its harness; each one changed is told,
    //    with a notice in its transcript, and its responder is told the session's new settings;
    //  - a session whose AI is not in the registry is left as it is (its account, harness and instance), and
    //    settled like the rest once its AI is back. A change that takes its AI out tells it, in one notice,
    //    and tells the responder (Responder::present), which stops what runs in it and keeps its prompts; one that
    //    puts its AI back settles it, then tells the responder, and what waits goes on.
    // Returns the lines that say what settling did (empty: nothing).
    std::vector<std::string> useAccounts(accounts::Registry registry, AccountsKeeper* keeper);
    // Whether this server serves the Mock provider, the scripted AI for testing nexus itself: only when its config says
    // `mock-provider on` (docs/mock.md, "The Mock provider"), which `nexus server setup --harness mock` writes. Off, as
    // on every person's server (Glenn, 2026-12-03: "A new user you should NEVER see that"), useAccounts() and
    // applyAccounts() take every account of the Mock provider and every AI on it alone out of the registry
    // (accounts::withoutMock), committed with why, so a Mock tab saved by an older build goes at the next start; and an
    // account of the Mock provider added from a window is refused. Set before useAccounts().
    void serveMock(bool on) { mockServed_ = on; }
    bool servesMock() const { return mockServed_; }
    // Where an AI added in a window works (AddAI): one instance on `machine` (this server's), in
    // `home`/NexusWorkspaces/<name>, on the internal disk, which the server makes (server/ai_health.h defaultHome), so
    // that an AI added with every default works as added (docs/accounts.md, "Adding an AI"). Unset (a test, or a
    // server with no machine name), an AI is added with no instance, as before.
    void placeNewAIs(std::string machine, std::string home) {
        newAIMachine_ = std::move(machine);
        newAIHome_ = std::move(home);
    }
    // The keeper alone, when the registry the server last applied could not be read: the hub holds no accounts until
    // applyAccounts() gives it some. While it holds none no AI is known to be in ais.json, so the responder
    // lists none (server/drivers.h: nothing is sent and no driver starts; prompts are kept); the first registry
    // applied then tells the responder, for every session, whether its AI is in it (Responder::present), judged
    // from that registry alone. useAccounts() tells it nothing: it comes before any driver starts, and the drivers read
    // the registry as they start.
    void keepWith(AccountsKeeper* keeper) { keeper_ = keeper; }
    const accounts::Registry* accounts() const { return accounts_ ? &*accounts_ : nullptr; }
    // The server's timers and limits as the policy gives them now (policy/limits.h): its answer as JSON text, or empty
    // with why. The server reads them again each second, and at `config reload`.
    std::string serverLimitsJson(std::string& why) const {
        return policy::serverLimitsJson(application_, bundlePath_(), why);
    }
    // How long a claimed sign-in has (policy server_limits signin_deadline_ms), from the next claim on.
    void setSignInDeadlineMs(std::uint64_t ms) { signIns_.setDeadlineMs(ms); }
    // The process wall for a driver started now (policy/host.h processWall): the server policy's answer.
    policy::ProcessWall processWall(const policy::WallContext& context, std::string& why) const {
        return policy::processWall(application_, bundlePath_(), context, why);
    }
    // Housekeeping's settings (policy/rules/server/housekeeping.star, docs/housekeeping.md): the server policy's answer
    // to `context` (server/housekeeping_posix.h policyContext), as JSON text, or empty and why.
    std::string housekeeping(const std::string& context, std::string& why) const {
        return application_.decide(bundlePath_(), "housekeeping", context, why);
    }
    // How each harness is kept up to date (policy/host.h harnessUpdates): the server policy's answer.
    policy::HarnessUpdates harnessUpdates(std::string& why) const {
        return policy::harnessUpdates(application_, bundlePath_(), why);
    }

    // Called by the server with its validated installer route. The workspace key in instance is the
    // 32-character lowercase hexadecimal fingerprint of that route's workspace. The conversation has no roster row.
    bool ensurePrimary(const SessionInfo& binding, std::string* why);
    bool clearPrimary();
    std::optional<SessionId> primarySession() const { return primary_; }
    bool isPrimary(SessionId id) const { return primary_ && *primary_ == id; }
    std::optional<AccountChoice> primaryChoice() const;
    // The name the primary conversation's AI goes by (the drivers file's primary-name, setup --name; docs/accounts.md,
    // "An AI's name"), which its tab shows; empty, the tab shows its harness's product. Display only: never a path, a
    // bus name or part of the conversation's identity, so a rename keeps the conversation.
    // A change is published to windows at once.
    void setPrimaryName(std::string name);
    // The primary conversation's harness, or "" with none.
    std::string primaryHarness() const;

    // After accounts.json was first made from the drivers file (the accounts its lines passed with --account): each
    // session on no account whose AI now has a default takes it, told, so that it runs on the account it ran on
    // before. Returns what it did, a line per session. Idempotent: a session on an account is left as it is, so after a
    // store that failed part way the server runs it again at its next start (server/config_repo.h keepSeed). A
    // session's instance is settled with the rest (useAccounts): one with none takes its AI's default instance.
    std::vector<std::string> adoptDefaults();

    // A hand edit of the files (`nexus-server config reload`), or an earlier version of them (`config restore`):
    // `next` becomes the registry, kept by the keeper with `message`, and the sessions are settled. Refused whole,
    // changing nothing, when it is not consistent (accounts::problems) or the keeper refuses it (false); `report` gets
    // every problem then, else every change made, the sessions' included. Once the keeper has committed it, it is
    // applied (true) even if the store fails while the sessions move: `report` then says so, and the server, whose
    // store has failed, stops; at its next start it settles the sessions against what was committed.
    bool applyAccounts(const accounts::Registry& next, const std::string& message, std::vector<std::string>* report);

    // A sign-in (or its loss) reported for an account: the server's own state, in memory only (every account needs
    // sign-in at a start until its driver or the sign-in reports it). Ignored for an account not set up; an account
    // removed loses its sign-in, so one set up again needs sign-in again (models/Accounts.tla, Report and AddAccount).
    //
    // A loss (a driver's no-credential) asks the person for the login in the window only when the login hook
    // (loginsWith) says a paste can fix it, with its words as the dialog's reason: the first login, one not of a
    // token's shape, or one the provider revoked or that ended with no way to renew it. Otherwise (the file there but
    // not usable as it lies, say its mode) nothing is asked: the account's sessions are told why and the fix. Nothing
    // is asked while a request for the account is open or its value held.
    void setVerifiedQuota(const std::string& account, int weekly, int fable, int shortWindow, bool credits = false);
    // The accounts a person asked about since the last call, with /usage in a session using one or by switching a
    // session to one (Glenn, 2026-12-01: "My own switch is an ask for the credits on teh account. yes. correct."): the
    // server looks up their usage then, each at most once per five minutes (but once more after its reset time
    // arrived), and never on a timer, so an account no one uses or asks about is never contacted (the owner,
    // 2026-11-30). Each account taken is in flight until usageLooked says how its lookup ended (sync/credit_checks.h).
    std::set<std::string> takeUsageAsked() { return checks_.takeAsked(); }
    // The lookup of `account` taken with takeUsageAsked ended: with a reading, or with none (it failed, could not
    // start, or its account changed meanwhile). The reading shows on the next /usage, and says whether the account
    // has credits: a session a person switched to it shows the "Out of credits" bubble at once when it is out, and
    // nothing when it has credits or the reading says neither (models/OutOfCredits.tla Result). True when what a
    // window gets changed. `end` says how it ended (sync/credit_checks.h LookupEnd), which the next /usage says when it
    // has no reading to show; None keeps nothing of it. Each /usage waiting on this lookup is answered now.
    bool usageLooked(const std::string& account, const std::optional<UsageReading>& reading,
                     const UsageLookupEnd& end = {});
    // A turn's own evidence of its account's credits (Drivers): its harness reported the account's usage limit, with
    // the reset time when it gave one (Unix seconds; 0: none), or the turn of session `id` was answered with no error.
    // What is known of the account follows, for the sessions a person switched to it and for the server's own choice
    // of account at a limit, which never moves a session to an account known to be out (nextSubscription).
    bool reportLimit(const std::string& account, std::uint64_t resetAt);
    // A model limit held session `id`'s interrupted work for a choice (DriverState::modelLimitPending): when the server
    // policy says so (switch_model_after_limit, stock true for Claude out of Fable: Glenn, 2026-12-02), the session
    // moves to model_after_limit's model on the same account at the same effort, the work goes on there, the
    // transcript says "Switched to Opus. Out of Fable credits" and an unseen session raises a notification.
    // No account is marked out, pinned or rotated (OutOfCredits.tla ModelLimit, AutoSwitch). Returns the switch's
    // words, empty when nothing was switched (the policy said no, no model is offered, or the commit failed: the
    // choice stays offered).
    std::string switchModelAfterLimit(SessionId id);
    bool reportAnswered(SessionId id, const std::string& account);
    // The reset times that have arrived: the bubbles shown from an answer they belonged to go (Glenn, 2026-12-01: "the
    // exception being I think if the account reset time has arrived!"). The server calls it each pass; the time is the
    // hub's clock (goalsWith). A /usage still waiting past its lookup's time limit is answered. True when what a window
    // gets changed.
    bool creditsTick();
    // The accounts a /usage waits on (its lookup runs, and it had no reading to show): answered when the lookup ends
    // (usageLooked) or past its time limit (creditsTick). models/OutOfCredits.tla asking.
    std::set<std::string> usageWaiting() const {
        std::set<std::string> out;
        for (const PendingUsage& p : pendingUsage_) out.insert(p.account);
        return out;
    }
    // What is known of each account's credits and what each session shows of it, for the walk and the tests.
    const CreditChecks& creditChecks() const { return checks_; }
    // The AIs the person prompted (sent or queued) since the last call: the server checks again one its health check
    // shows not ready (ReadinessBook::prompted).
    std::set<std::string> takePrompted() { return std::exchange(prompted_, {}); }
    void reportQuota(const std::string& account, unsigned minutes, unsigned percent, const std::string& model = {});
    void reportSignedIn(const std::string& account, bool signedIn);
    const std::set<std::string>& signedIn() const { return signedIn_; }
    // The accounts whose vendor refused a turn for auth in this run, or the person signed out in Nexus (refused_): the
    // only ones a sign-in card shows for. Any other account, its state unknown after a restart, swap or reconnect,
    // counts as signed in (the owner, 2026-11-30: "Stop false signing in please").
    const std::set<std::string>& refused() const { return refused_; }
    bool usable(const std::string& account) const {
        return accounts_ && accounts_->account(account) != nullptr && !refused_.contains(account);
    }
    std::set<std::string> usableAccounts() const;
    // The login switches waiting (switchOnSignIn_): each account being signed in, and the sessions that move to it once
    // it is. For the trace walk (tests/model/login_switch_walk.cpp, models/LoginSwitch.tla pending).
    const std::map<std::string, std::set<SessionId>>& switchesWaiting() const { return switchOnSignIn_; }
    // The server's health check found `ai` in `readiness` (server/ai_health.h): carried in the AIs the windows receive
    // (ServerAI::readiness, readyReason, readyFix), so an AI that cannot run shows its sessions' state cursor red
    // (down where they would be idle; refresh) before any prompt, never as a transcript item. In memory only: a server that starts again checks afresh. True when it changed what windows get.
    struct Health {
        Readiness readiness = Readiness::Unknown;
        std::string reason;
        std::string fix;
        bool operator==(const Health&) const = default;
    };
    bool setHealth(const std::string& ai, Health health);
    const std::map<std::string, Health>& health() const { return health_; }
    // Whether a paste would fix an account's lost login, and the words for it (server/login_life.h loginAsk).
    struct LoginAsk {
        bool ask = false;       // true: ask in the window, with `text` as the reason; false: tell the sessions `text`
        std::string text;
    };
    void loginsWith(std::function<LoginAsk(const accounts::Account&)> hook) { loginAsk_ = std::move(hook); }
    // An account's login has ended and cannot be renewed (server/login_life.h LoginWatch): it is signed out, and nexus
    // asks for a new one in the window with `why`, unless a request for it is open or held.
    void needsSignIn(const std::string& account, const std::string& why);
    // Where an action's settle tells what it moved (server.log): an instance moved or taken, a limit changed, an
    // account moved, an AI removed; the lines a reload's settle hands back to its caller (applyAccounts), told the
    // same way (Glenn, 2026-11-29: an instance moved is told in the log, never the transcript).
    using HarnessUpdateRequest = std::function<void(SessionId, const SessionInfo&)>;
    void onHarnessUpdate(HarnessUpdateRequest handler) { harnessUpdateRequest_ = std::move(handler); }
    void harnessUpdateAnswer(SessionId session, const std::string& line);
    void settlesLogWith(std::function<void(const std::string&)> log) { settleLog_ = std::move(log); }
    // A notice, `text`, in every session on `account` (its login's end coming, say), and in server.log.
    void tellAccount(const std::string& account, const std::string& text);
    // What says, before any driver reports, whether an account is signed in (the server: its credential file is
    // there). Asked of each account when it first appears in the registry (at useAccounts() for every one), before the
    // sessions are settled; a driver's report afterwards overrides it. Set before useAccounts().
    // The server retires any idle driver holding this exact login and forgets its grants under the account lock.
    void signOutWith(std::function<std::string(const accounts::Account&)> hook) { signOut_ = std::move(hook); }
    void probeSignInWith(std::function<bool(const accounts::Account&)> probe) { probe_ = std::move(probe); }
    // Before a driver's "no credential" signs an account out: whether the server checks the stored login first (a
    // verified Claude login it can renew: the refused token may be only an ended access token). True: it checks, and
    // the account stays signed in until the check says the login is gone (needsSignIn). Set by the server.
    void checkLoginWith(std::function<bool(const accounts::Account&)> check) { checkLogin_ = std::move(check); }
    // Who a Claude sign-in with no email set signed in as: the email Claude reported for that login (empty: none). The
    // hub records it as the account's email, or refuses the login when another account has it (signInEnrolled).
    void identityWith(std::function<std::string(const accounts::Account&)> identity) { identity_ = std::move(identity); }
    // The email of this machine's own Claude Code login (server/login_life.h claudeOwnEmail; empty: none), shown on the
    // window's row of the one Claude account that has no email of its own yet (shownEmail). Display only: the account's
    // sign-in, its verification and accounts.json are as they were. Set by the server at start and at each config load.
    void ownClaudeEmail(std::string email);
    // The email a window shows for `account` (its roster row, ServerAI and AccountChoice's email): its own when
    // accounts.json gives one; else, for a Claude account that is the only Claude account with no email, this machine's
    // own Claude login's (ownClaudeEmail) unless another account already has that email; else empty. Pure.
    std::string shownEmail(const accounts::Account& account) const;

    // Pure request handlers. The server commits the returned text with the request's acknowledgement.
    using NativeService = std::function<std::string(const std::string&)>;
    void registerService(std::string name, NativeService handler) { services_[std::move(name)] = std::move(handler); }
    // Preview the policy's next signed-in subscription, skipping payers already tried on this turn.
    // `knownOut` gets the accounts passed over because they are known to be out of credits (credit_checks.h).
    std::string nextSubscription(SessionId id, const std::vector<std::string>& exhausted, std::string& reason,
                                 const std::string& provider = {}, std::vector<std::string>* knownOut = nullptr) const;
    // Commit an automatic move. noEligible distinguishes a settled refusal from a failed store write.
    bool rotate(SessionId id, std::string* why = nullptr, const std::vector<std::string>& exhausted = {},
                bool* noEligible = nullptr);

    // The secret dialog (sync/secrets.h, docs/secrets.md, models/Secrets.tla). Until secretsWith() the hub takes no
    // asks and every secret answer or cancel is counted and dropped. `keeper` writes a value to its account's file,
    // `events` takes the askers' answers and the log's lines, `takers` says whether any connected window can take a
    // request (a window of format 3 or later), and `clock` is now, in milliseconds, for the deadlines.
    void secretsWith(SecretKeeper* keeper, SecretEvents* events, std::function<bool()> takers,
                     std::function<std::uint64_t()> clock);
    // An ask for `what` of `account`, from `asker` with its one-line reason `why`. Malformed, with no request made and
    // no id minted (false, with `refused` saying why): `account` or `what` is not a name, the hub holds no accounts or
    // none named `account`, the asker's AI is not linked to it (nexus itself, session 0, asks for any), its
    // provider documents no file `what`, or `why` is not a safe line (isSecretWhy). An asker with an ask open already,
    // or kSecretAsksPerWindow asks in the last kSecretAskWindowMs, is answered busy at once, with no request made and
    // no id minted (the answer's id is 0). Otherwise an id is minted (durable: the store's counter under
    // kSecretIdsClient, so never reused across restarts), and the request opens, or is refused at once (busy,
    // no-client) with its answer to the asker. False, with why, when the store did not take the id.
    bool askSecret(const SecretAsker& asker, const std::string& account, const std::string& what,
                   const std::string& why, std::string* refused = nullptr);
    // Like askSecret(), for storing a named entry in vault/<asker.name>/<account> using the session's active account.
    bool askVaultSecret(const SecretAsker& asker, const std::string& name, std::string* refused = nullptr);
    // Every open request past its deadline is refused (timeout).
    void expireSecrets();
    // When expireSecrets() next has something to do (by the clock given to secretsWith), or none.
    std::optional<std::uint64_t> secretDeadline() const { return desk_.deadline(); }
    // The oldest held value whose time has come is written again (SecretDesk::retry).
    void retrySecrets();
    // When retrySecrets() next has something to do, or none.
    std::optional<std::uint64_t> secretRetryAt() const { return desk_.retryAt(); }
    // When the server's loop must next call expireSecrets() and retrySecrets(): the sooner of the two, or none.
    std::optional<std::uint64_t> secretWake() const;
    // nexus's own ask whose paste was refused malformed is asked again, one per call, unless a request for the account
    // is open or held by then: the account asked for, or none.
    std::optional<std::string> reaskSecrets();
    bool reaskPending() const { return !reask_.empty(); }
    // The server is ending: every open request is dropped unanswered, each with its log line.
    void dropSecrets();
    const SecretDesk& secrets() const { return desk_; }
    // The walk's faulty run alone: SecretDesk::injectEchoFault.
    void injectSecretEchoFault() { desk_.injectEchoFault(); }

    // In-app sign-in (sync/signin.h, docs/secrets.md "Sign-in", models/SignIn.tla). Once signInWith() is given (after
    // secretsWith()), an account of a provider with in-app sign-in (hasSignIn) that has no login is signed in in the
    // browser instead of by a paste: at the start for each with no login (probeSignInWith), at a driver's no-credential,
    // at a login's end, and at an AI's ask (requestSignIn). `host` is the server's host name, for the windows' check
    // of whether they run on its machine.
    void signInWith(SignInHooks hooks, std::string host);
    bool signsIn(const std::string& account) const;
    // An AI's `config sign-in <account>`: what it is told, one line, never anything of the flow: "signed in", or
    // "needs sign-in: ...", which starts a flow when none is live; false with why when it cannot be signed in so.
    bool requestSignIn(const std::string& account, std::string* said);
    // The account's process handed over its URL; printed its token; ended with no token (`why`, one line).
    void signInUrl(const std::string& account, std::uint64_t id, const SecretValue& url);
    // Flow `id`'s process waits for the vendor's code (models/SignInPaste.tla Ask).
    void signInCodeWanted(const std::string& account, std::uint64_t id);
    // `claude auth login` of flow `id` printed its paste page (SignInDesk::pastePage).
    void signInPastePage(const std::string& account, std::uint64_t id, const SecretValue& url);
    void signInPrinted(const std::string& account, const SecretValue& token);
    void signInEnrolled(const std::string& account, const std::string& provider, std::uint64_t id);
    // The flow (id), started for asked, ended with a login that is actual's and is kept under actual: actual is
    // signed in, and every session that was waiting on asked's sign-in, or sat on asked signed out, moves to it.
    void signInEnrolledAs(const std::string& asked, const std::string& actual, const std::string& provider,
                          std::uint64_t id);
    void signInExited(const std::string& account, std::uint64_t id, const std::string& why);
    // A window's link ended: the flows it held (by its claim token) are let go of.
    void signInWindowGone(const std::string& opener);
    // A window linked or its link ended. When the linked windows take a paste but none reads sign-ins (an older
    // window, a newer server), every needed flow ends and its account is asked for its login by a paste, as before
    // sign-ins (SignInDesk::fallBack); a flow a window holds already goes on.
    void signInWindowsChanged();
    // Every running flow past its deadline expires; when that is next due.
    void expireSignIns();
    std::optional<std::uint64_t> signInDeadline() const { return signIns_.deadline(); }
    // A flow's process runs (one being cancelled included).
    bool signInProcessRuns() const { return signIns_.running(); }
    // The server is ending: every flow is dropped and its process ended.
    void dropSignIns();
    // The state for the link of the window whose claim token is `opener`: state() with the URL of each flow that
    // window holds. state() itself carries no URL.
    Sessions stateFor(const std::string& opener, const std::string& client = {}) const;
    // The dashboards every window's state carries (Sessions::dashboards), in order.
    void setDashboards(std::vector<Dashboard> list) { dashboards_ = std::move(list); }
    const std::vector<Dashboard>& dashboards() const { return dashboards_; }
    // A window's action as the server applies it, from a link whose claim token is `link` (src/server/server.cpp): a
    // claim by a valid token other than the link's names the link by it (`renamed`; the old token's flows are let go
    // of first); an opened, a callback, a cancel or a pasted code is named by the link's own token, whatever token it
    // carries, so that only the link that claimed a flow speaks for it (sync/signin.h kSignInHeldBy;
    // models/SignInPaste.tla CodeOnlyFromHolder). Every other action is as it came.
    struct LinkAction {
        Action action;
        std::string token;      // the link's token after it
        bool renamed = false;
    };
    static LinkAction fromLink(const Action& a, const std::string& link);
    const SignInDesk& signIns() const { return signIns_; }
    // The walk's faulty runs alone: SignInDesk's seams.
    void injectSignInClaimFault() { signIns_.injectClaimFault(); }
    void injectSignInCallbackFault() { signIns_.injectCallbackFault(); }
    // The walk's faulty run alone: a selection asks for a sign-in whatever its vendor said (the bug of 2026-12-04).
    void injectSignInSelectFault() { selectFault_ = true; }

private:
    bool deliverBus(const std::string& recipient, const std::string& receipt, const std::string& sender,
                    const std::string& displayBody, const std::string& promptBody, std::string* why,
                    SessionId target = 0, bool native = false);
    // The receipt keys of a Nexus AI's message `id` to session `session`: held by nexus, given to its driver, delivered
    // in a turn, met a failed start.
    static std::string heldKey(SessionId session, const std::string& id);
    static std::string mailKey(SessionId session, const std::string& id);
    static std::string deliveredKey(SessionId session, const std::string& id);
    // How many times a message was put back after a restart cut its turn (cutTurnMail): delivered while
    // deliveredKey's count is past this one's.
    static std::string againKey(SessionId session, const std::string& id);
    // A cut turn's message returned (returnCutMail): its RETURNED mark.
    static std::string returnedKey(SessionId session, const std::string& id, const std::string& sender);
    // Whether a message given to session `session` is delivered now: written in a turn not cut since.
    bool mailDelivered(SessionId session, const std::string& id) const;
    // What a returned message's id says (busDelivery), its recipient named.
    static std::string returnedLine(const std::string& to);
    static std::string wakeFailedKey(SessionId session, const std::string& id);
    std::vector<SignInOffer> publicOffers() const;
    void needSignIn(const std::string& account);
    void needAll();
    // Windows that take a paste are linked, and none reads sign-ins: a paste is asked for instead of a sign-in.
    bool pasteInstead() const;
    void askPasteLogin(const std::string& account);
    void noteAccount(const std::string& account, const std::string& text);   // the server log only
    void writeAccount(const std::string& account, const std::string& text);  // a notice in each session on it
    // A sign-in refusal as a notice in `session`, the one the window acted in, only when that session is on `account`:
    // the session id comes from the window and is checked, never trusted. The caller passes the live flow's account,
    // or, once the flow is gone, the account the window's own action names (then it is the window's word alone, and
    // the check only keeps the notice in a session on the account the window said). Otherwise a log line and no
    // notice.
    void signInRefusal(SessionId session, const std::string& account, const std::string& text);
    // The account and provider of live flow `id`; empty when none.
    std::pair<std::string, std::string> signInFlowAccount(std::uint64_t id) const;
    void signInEffects(const SignInEffects& effects);
    bool signInAction(const Action& action, std::string* why, const std::string& client);
    void secretEffects(const SecretEffects& effects);
    bool secretAction(const Action& action, std::string* why, const std::string& client);
    bool createSession(const Action& action, std::string* why, const std::string& client, bool requireDefault = false);
    bool closeSession(const Action& action, std::string* why, const std::string& client);
    // /merge (hub_merge.cpp).
    bool startMerge(const Action& action, const StoredSession& session, std::string* why, const std::string& client,
                    bool closeAll = false);
    std::string mergeWait(SessionId id);    // why the merge waits for session id ("": it does not)
    bool mergeBusy(SessionId id) const;     // session id is at work: the merge stops it before archiving it
    // A session's model and effort as another AI reads them (merge::settingWords, against its harness's catalog).
    merge::SettingWords settingShown(const SessionInfo& info) const;
    bool mergeStep(const std::string& ai);
    bool mergeSummarize(const std::string& ai, MergeState& m, std::string* why);
    bool mergeOpen(const std::string& ai, MergeState& m, const std::string& summary, std::string* why);
    void mergeFailed(const std::string& ai, MergeState& m, const merge::Effects& effects);
    bool mergeRecord(MergeState& m, std::uint64_t phase);
    // Merge `made` ended: its stop records end, but, `failed`, one whose session is still owed prompts.
    void mergeStopsEnded(SessionId made, bool failed);
    // A failure's give-back of the prompts /merge's stops dropped, from the stop records; `text` told which sessions.
    // False while a session open is still owed some (a step refused): the failure is not ended, a restart finishes it.
    bool mergeRequeue(const std::string& ai, SessionId made, std::string* text);
    bool mergeArchive(const std::string& ai, MergeState& m, SessionId id, std::string* why);
    void mergeStop(const std::string& ai, MergeState& m, SessionId id, bool always);
    bool mergeHold(const Action& action, const std::string& text, std::string* why, const std::string& client);
    bool mergeRelease(SessionId made);
    std::vector<std::string> mergeUnsent(SessionId made);
    // A session was archived or closed, or loaded back: a merge it is a source of hears of it at once, and keeps what a
    // restart needs (a source archived while the merge ran and open again later was loaded back).
    void mergeNoteClosed(SessionId id);
    // /clear in a merge's new session: the merge becomes /close all (its record says so), a pass running is dropped,
    // held prompts are dropped; the one line to say after the clear.
    std::string mergeToCloseAll(SessionId made);
    // The person started session `id`'s conversation fresh now (conversationStart).
    void markFresh(SessionId id);
    bool moveHeld(SessionId id, SessionId to, std::string* why);
    // A merge's new session loaded back: an opening that waited for it goes now, and what was held for it.
    void mergeOpenWaiting(SessionId made);
    void mergeNoteLoaded(SessionId id);
    std::map<std::string, MergeState> merges_;    // by AI: the merge of its sessions under way
    bool mergesResumed_ = false;
    bool crashAfterCopy_ = false;   // testCrashAfterMailCopy
    bool crashed_ = false;
    std::set<std::string> mergeFailing_;  // the AIs whose merge is being failed now (a close it makes is not a new end)
    bool loadSession(const Action& action, std::string* why, const std::string& client);
    bool prepareSessionInfo(const std::string& aiName, const SessionInfo* source, bool requireDefault,
                            SessionInfo& info, std::string* why);
    bool enqueueSecretAsk(const SecretAsker& asker, const std::string& account, const std::string& what,
                          const std::string& why, bool vault, std::string* refused);
    bool make(const Action& action, const SessionInfo& info, std::string* why, const std::string& client);
    // `notes`: friend notes that ride on this prompt when it starts a turn (Hub::apply, a person's prompt), given once
    // it is committed.
    // The store's commit, with every entry of the step stamped with when it was stored (SessionChange::atMs, the hub's
    // wall clock: goalsWith) unless it carries a time already. Every step of the hub goes through it.
    bool storeCommit(SessionId id, const std::vector<SessionChange>& changes, const std::string& client,
                     std::uint64_t num, std::string* why);
    bool commitNoticeOrdered(SessionId id, const StoredSession& session, std::vector<SessionChange>& notices,
                             const std::string& client, std::uint64_t num, std::string* why);
    bool applyMessage(const Action& input, const StoredSession& session, std::string* why, const std::string& client, bool goalReminder = false,
                      const std::vector<std::string>& notes = {});
    bool takeQueueAction(const Action& action, const StoredSession& session, std::string* why, const std::string& client);
    bool set(const Action& action, std::string* why, const std::string& client, bool announce = false, const std::optional<std::string>& effort = {});
    bool accountAction(const Action& action, std::string* why, const std::string& client);
    bool count(const Action& action, std::string* why, const std::string& client);
    bool counted(const Action& action, const std::string& refused, std::string* why, const std::string& client);
    // `before`: the registry the hub held before this change, to find instances moved in place (null: none known).
    // An AI in `before` and not in the registry now was taken out by this change; one not in it was put back.
    bool settle(std::vector<std::string>* report, const std::string& cause,
                const accounts::Registry* before = nullptr);
    bool settleOne(SessionId id, std::vector<std::string>* report, const std::string& cause,
                   const accounts::Registry* before);
    bool removed(SessionId id, const std::string& aiName, const std::string& cause,
                 std::vector<std::string>* report);
    void take(accounts::Registry next);
    void stateAIs();    // the registry's AIs into the state (Sessions::setAIs), when they changed
    EntryRef switchNotice(const std::string& account) const;
    bool moveTo(SessionId id, const SessionInfo& info, const std::string& notice);
    std::vector<std::string> subscriptionsFor(const std::string& aiName) const;
    std::string firstAutoAccount(const std::vector<std::string>& subscriptions) const;
    std::string harnessOf(const std::string& account, const std::string& otherwise) const;
    void offerLimitChoice(SessionId id, const DriverState& driver, SessionInfo& info);
    bool resolveLimit(const Action& action, std::string* why, const std::string& client);
    void refresh(SessionId id);
    bool viewAction(const Action& action, std::string* why, const std::string& client);
    bool attentionEvent(SessionId id, AttentionReason reason, std::string_view text);
    std::string lastReply(SessionId id) const;
    std::uint64_t longTurnMs() const;
    void publishSessions(std::vector<SessionRef> sessions);
    SessionStore& store_;
    Limits limits_;
    Responder* responder_;
    struct BusHistory {
        std::uint64_t contextEpoch = 0;
        std::size_t indexed = 0;
        std::set<std::string> senders; // speakers represented by a typed Bus entry in this context
        std::vector<std::string> allowed; // their sorted intersection with the current Nova roster
    };
    std::map<SessionId, BusHistory> busHistory_;
    std::map<std::string, std::set<std::string>> busSenders_;
    std::map<SessionId, EntryRef> open_;     // each session's open entry, if it has one
    std::map<SessionId, std::pair<Activity, std::uint32_t>> activity_; // each session's activity, if not Idle
    std::set<SessionId> waiting_;            // sessions waiting on a one-shot self-wake or ledger own (pending)
    std::set<SessionId> running_;            // sessions with a file job running (live)
    // Each AI's waits on a reply (awaitsReply): by peer, the session it last sent that peer a message from, and when.
    struct AwaitedReply {
        SessionId session = 0;
        std::uint64_t since = 0;
        bool seenRun = false;   // the peer has been seen at work since the message (replyMayCome)
    };
    std::map<std::string, std::map<std::string, AwaitedReply>> awaiting_;
    // Whether a reply may still come from AI `peer` for `wait` at `now`: not past the hour, nor while it is stopped, off
    // duty, down or out of credits with nothing running, nor once it has run since the message and come to rest (it took
    // it and finished with no reply). Judged by what its supervisor runs (sessionWorking), never by its shown pip.
    // Marks `wait` when it sees the peer run. A false ends the wait for good (awaitedPeer erases it).
    bool replyMayCome(const std::string& peer, AwaitedReply& wait, std::uint64_t now);
    std::map<std::string, bool> stopIntent_;     // each AI's stop as this run set it (stopped, setStopped)
    std::map<std::string, std::uint64_t> stopSince_;  // when this run stopped each AI it holds stopped (who's for Ns)
    std::set<std::string> stopUnwritten_;        // those whose record the store has not taken yet (writeStop)
    bool writeStop(const std::string& ai);       // the record of `ai`'s stop, written if it differs; false on failure
    void writeStops();                           // each one unwritten, again
    std::map<SessionId, bool> turnOpen_;     // explicit open-turn state from supervisor (separates Busy/Working w/ children)
    std::set<SessionId> driverRestarted_;    // sessions whose driver restarted, awaiting returnSummary availability restore
    // When each session's shown state (0 idle, 1 working, 2 down) last changed, and its newest tool entry came (refresh,
    // goalClock_): what friends() says of how long.
    std::map<SessionId, std::pair<int, std::uint64_t>> activitySince_;
    // Why each session's pip shows the colour it does (refresh): what `who <name>` says beside it, so an AI asked "why
    // is your pip red?" reads the cause from nexus (Glenn, 2026-12-12: a red pip no one could explain).
    std::map<SessionId, std::string> pipWhy_;
    mutable std::map<std::string, std::uint64_t> lastOnline_;  // by AI: when friends() last found it online
    std::uint64_t startedMs_ = 0;                              // when this hub first took its AIs (useAccounts)
    std::map<SessionId, std::pair<EntryRef, std::uint64_t>> toolSince_;
    std::map<SessionId, std::vector<std::string>> children_; // each session's child agents' labels ("": none)
    struct Stall {
        std::uint64_t since = 0;        // quiet since; held: the oldest message not taken in was written
        std::uint32_t unconsumed = 0;
        bool held = false;
        bool operator==(const Stall&) const = default;
    };
    std::map<SessionId, Stall> stalled_;  // setStalled
    HeldOf heldOf_;                       // setHeldOf: what a session's driver holds untaken (busDelivery)
    std::map<SessionId, std::uint32_t> childCounts_;         // each session's reported child agent count
    // Each session's child agents' model and effort, in children_'s order ("": not reported; /agents).
    std::map<SessionId, std::vector<std::pair<std::string, std::string>>> childRuns_;
    std::map<SessionId, std::pair<std::string, std::string>> driverEnds_;  // setDriverEnd: why down, how it last ended
    std::map<std::string, std::pair<std::string, std::string>> notes_; // by AI: its status text, and open or busy
    FriendNotes friendNotes_;
    std::map<std::string, unsigned> contextResets_;       // by AI: its compactions and clears since the start
    std::map<std::string, std::uint64_t> stuckSeen_;      // by message id: when it was first seen not yet in a turn
    std::map<std::string, std::pair<SessionId, Undelivered>> stuckTold_; // by message id: reported stuck, not yet in a turn
    bool givingNotes_ = false;
    bool friendsDirty_ = true;
    std::uint64_t friendsReadMs_ = 0;
    bool friendsRead_ = false;
    // Whether the friend notes held for session `id`'s AI may go into a turn starting in it now: its AI configured, the
    // session open, its turn not running, nothing queued or waiting for its driver, nothing held back from it. The one
    // guard against a note inside a turn (NoMidTurn).
    bool notesGivable(SessionId id) const;
    // The notes as the block that rides on a prompt (after its text: a message's own header stays its first line).
    static std::string notesBlock(const std::vector<std::string>& notes);
    // A new AI's note, in a turn of its own through the Nexus message path, to session `id` (wakeFriends).
    bool wakeWithNotes(SessionId id);
    bool sessionWorking(SessionId id) const;
    bool turnWorking(SessionId id) const;
    bool reliesOn(const std::string& ai, const std::string& collaborator) const;
    // The messages stuck now; into `landed`, those reported stuck before that have since reached their turn.
    std::vector<Undelivered> undelivered(std::uint64_t now, std::vector<Undelivered>* landed = nullptr);
    // The messages AI `sender` sent AI `to` (newest first, at most `most`): each one's id and the stages it reached,
    // with their times where known.
    std::vector<std::string> sentLines(const std::string& sender, const std::string& to, std::size_t most) const;
    std::map<SessionId, std::pair<std::uint64_t, unsigned>> restarts_; // each session's recoveries: UTC day, count
    std::map<SessionId, Credits> credits_;      // each session out of credits, and when they reset
    std::set<SessionId> compacting_;            // each session whose harness is compacting its AI's context now
    AttentionDesk attention_;                       // the marks and what each window views, in memory only
    std::map<SessionId, std::uint64_t> turnStart_;  // when each running session's turn began (attentionClock_)
    std::function<std::uint64_t()> attentionClock_;
    Sessions state_;
    std::vector<Dashboard> dashboards_;
    std::optional<SessionId> primary_;
    std::string primaryName_;
    std::optional<accounts::Registry> accounts_;
    bool mockServed_ = false;   // serveMock(): the config's mock-provider on; off on every person's server
    AccountsKeeper* keeper_ = nullptr;
    std::map<std::string, NativeService> services_;
    mutable policy::Host application_{"server"};
    std::function<std::string()> bundlePath_;
    bool needsVerifiedLogin(const accounts::Account& account);
    struct QuotaSample { unsigned percent; std::uint64_t observedMs; };
    std::map<std::string, std::map<std::pair<unsigned, std::string>, QuotaSample>> quota_;
    std::map<SessionId, SessionUsage> sessionUsage_;
    std::set<std::string> creditsAvailable_;
    std::set<std::string> prompted_;
    CreditChecks checks_;                    // each account's credits as known, each session's bubble from it
    // By account: how its last usage lookup ended and when (ms), for /usage (usageLooked).
    std::map<std::string, std::pair<UsageLookupEnd, std::uint64_t>> lookupEnds_;
    // Each /usage whose answer waits for its account's lookup to end (usageState), oldest first, with when it was asked
    // (ms): answered by answerPendingUsage, in memory only (a swap or a restart mid-lookup leaves it unanswered).
    struct PendingUsage { SessionId session; std::string account; std::uint64_t askedMs; };
    std::vector<PendingUsage> pendingUsage_;
    // Past the lookup's own limit a /usage is answered anyway, after this margin for the server's poll of its end.
    static constexpr int kUsageAnswerMarginSeconds = 5;
    std::string usageState(SessionId id, const StoredSession& session, policy::MessageState& state, bool look);
    bool answerPendingUsage(const std::string* account);
    std::set<SessionId> allOutSaid_;         // sessions whose "every account is out" line the log already has
    bool lookable(const std::string& account) const;
    void refreshAll(const std::vector<SessionId>& ids);
    Credits rawCredits(SessionId id, const std::string& account) const;
    void clearAccountCredits(const std::string& account, std::vector<SessionId>& changed);
    // The time for the credits (the hub's clock), with the policy's reuse time taken as it is now.
    std::uint64_t creditsNow();
    std::string resetText(std::uint64_t resetAt) const;
    bool sessionBlocked(SessionId id, const StoredSession* stored, const std::string& account) const;
    std::set<std::string> signedIn_;
    std::set<std::string> refused_;     // refused for auth in this run (refused()): never read from disk
    bool selectFault_ = false;          // injectSignInSelectFault: the walk's faulty run alone
    std::map<std::string, Health> health_;   // by AI name: the health check's last word (setHealth)
    std::string newAIMachine_, newAIHome_;   // placeNewAIs
    std::function<bool(const accounts::Account&)> probe_;
    std::function<bool(const accounts::Account&)> checkLogin_;
    std::function<std::string(const accounts::Account&)> identity_;
    std::string ownClaudeEmail_;            // ownClaudeEmail
    std::function<std::string(const accounts::Account&)> signOut_;
    // A login switch (/login to another linked account): each account being signed in, and the sessions that move
    // to it once it is. A session stays on its account until then; a sign-in that fails, is declined or expires moves
    // none (switchOnSignIn).
    std::map<std::string, std::set<SessionId>> switchOnSignIn_;
    bool switchTo(SessionId id, const std::string& account);
    void switchSignedIn(const std::string& account);
    void dropSwitches(const std::string& account, const std::string& why);
    bool signOutAction(const Action& action, std::string* why, const std::string& client);
    SecretDesk desk_;
    SecretKeeper* secretKeeper_ = nullptr;
    SecretEvents* secretEvents_ = nullptr;
    std::function<bool()> takers_;
    std::function<std::uint64_t()> clock_;
    std::function<std::uint64_t()> goalClock_ = [] { return std::uint64_t(0); };
    std::function<bool(const SessionInfo&)> admin_;   // adminWith
    // Nexus AIs' messages nexus holds for a recipient that cannot take them yet, oldest first (sendBus, deliverHeld):
    // read from the store (each held message's transcript entry and receipt) at the first use after a start.
    struct HeldMail {
        SessionId session;
        std::string id, prompt;
    };
    std::vector<HeldMail> held_;
    // A failed merge's moved messages, given back to their source sessions (hub_merge.cpp).
    std::map<SessionId, std::vector<HeldMail>> mergeGiveBack(MergeState& m);
    bool heldRead_ = false;
    void readHeld();
    // Why session `id` cannot be given another AI's message now, in words for its sender; empty when it can.
    // `olderHeld`: a held message to it, older, counts (a new send); the oldest held one itself asks without.
    std::string holdReason(SessionId id, bool olderHeld = true) const;
    // When each message was given to its recipient's driver, delivered in a turn, or met a failed start, by
    // "<session>:<id>": this server's run only.
    struct MailTimes {
        std::uint64_t given = 0, delivered = 0, wakeFailed = 0;
    };
    std::map<std::string, MailTimes> mailTimes_;
    // Coming back: what each session is owed at its next turn (each a sentence; `hard` when it shows with nothing in
    // flight), the account and the time of its last turn's prompt, the declarations already asked about at their
    // until time (by "<ai>:<id>"), and each AI's presence as the store holds it (read at first use, then kept here, the
    // hub being its one writer). In memory: a server that starts again owes every session a summary (serverStarted).
    struct Owed {
        std::vector<std::string> said;
        bool hard = false;
    };
    std::map<SessionId, Owed> owed_;
    std::map<SessionId, std::string> lastAccount_;
    std::map<SessionId, std::uint64_t> lastTurnMs_;
    std::set<std::string> askedUntil_;
    mutable std::map<std::string, std::pair<std::uint64_t, Presence>> presence_;
    // One of an AI's other conversations not at work, as its ledger lists it (ledgerView).
    std::string otherConversation(SessionId other, const StoredSession& s, Activity activity) const;
    void owe(SessionId id, std::string said, bool hard);
    std::string setDuty(SessionId from, const std::string& ai, const LedgerAsk& ask, std::string& why);

    std::map<SessionId, std::deque<std::uint64_t>> askTimes_;   // each asker's asks in the last kSecretAskWindowMs
    std::function<LoginAsk(const accounts::Account&)> loginAsk_;
    HarnessUpdateRequest harnessUpdateRequest_;
    std::function<void(const std::string&)> settleLog_;
    std::function<void(const std::string&)> goalLog_;
    std::function<void(const std::string&)> quietLog_;
    void logQuiet(SessionId id, const std::string& ai, const std::string& what) const;
    void logGoal(const char* what, SessionId id, const std::string& ai, std::size_t length) const;
    std::deque<std::pair<std::string, std::string>> reask_;     // nexus's own asks to make again: account, what
    SignInDesk signIns_;
    std::optional<SignInHooks> signInHooks_;
};

} // namespace nexus::sync
