// Down, server to client: the sessions as nexus-server holds them, the state mosh's Transport carries from nexus-server
// to the window (src/link). The server is its only writer. Per session: its id, what it is (the AI it is with, its
// harness, account, model and effort), the tail of its transcript (the newest entries, where an entry may grow until
// it is closed) and its queue. Nothing in it names a tab, a selection or an order the window shows: which session a
// tab shows is the window's own business (sync/mirror.h). models/Link.tla is the model; tests/sync/link_walk.cpp binds
// this code to it.
//
// Cheap to copy: a state is one shared pointer to an immutable list of immutable sessions, and a session's entries are
// shared immutable entries, so the server's store, every state mosh keeps and every client's copy share one copy of
// each entry. A change makes a new list and a new session for the session it touches; the rest are shared.
//
// Bounded diffs: a state holds only each transcript's tail (Tail: the newest entries up to a count and a byte budget,
// always the newest entry whole), so a diff from a state however far behind sends at most each session's tail and its
// queue, never the whole history. A queue has no bound: from format 7 a diff sends only the prompts after the run of the
// queue the state diffed from holds (queueRun), and the server's link sends a queue longer than one frame over several
// (sync/pacer.h). The client keeps what it has seen (sync/mirror.h) and marks the entries it never
// saw. The diff from a state that holds an entry still open sends only the text that entry grew by.
//
// Across versions: a diff is written in the format of the link it goes on (sync/formats.h, docs/formats.md), which a
// window and a server of different versions agree on when the link is made, as schema's SessionsDiff table
// (schema/Nexus.schema). What a diff says is worked out here; the codec only writes it and reads it back. An entry
// kind this build does not know shows as a notice and an activity it does not know as busy; neither ever fails the
// read.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "model.h"
#include "sync/attention.h"
#include "sync/dashboards.h"
#include "sync/formats.h"
#include "sync/secrets.h"
#include "sync/signin.h"
#include "sync/terminal_state.h"
#include "sync/ui_bundle.h"

namespace nexus::sync {

inline constexpr std::size_t kMaxClientCallBytes = 128 * 1024;

// A session's id: minted by the server from 1, never reused, the one name a session has on the wire and in the store.
using SessionId = std::uint64_t;

struct AccountChoice {
    std::string name;
    std::string label{};
    bool needsSignIn = false;    // the server can sign this linked account in and has no login for it
    std::string email{};         // configured sign-in address; empty when omitted or sent by an older server
    bool operator==(const AccountChoice&) const = default;
};

// What a session is, apart from its transcript and queue: the AI it is with (an attribute, so that a window can
// group sessions by AI; it names no tab), the harness its driver runs (Claude, for now), the account the driver
// runs under, the model and effort each turn is sent with, and the AI's instance it belongs to (the machine and
// directory it runs in), so that a window can also group sessions by instance. An empty account, model or effort is
// the harness's default.
struct SessionInfo {
    std::string aiName;
    std::string harness;
    std::string account;
    std::string model;
    std::string effort;
    std::string instance{};     // which of its AI's instances (accounts/registry.h): a machine and a directory; empty
                                // before the server holds the AI's instances, or when the AI has none
    bool autoAccount = false;    // account names the concrete credential in both modes
    // Published by the server while a turn is paused. Empty targets are unavailable options.
    std::uint64_t limitRequest = 0;
    std::string limitAccount{};
    std::string limitModel{};
    std::uint64_t contextEpoch = 0;
    std::string catalog{}; // server-advertised harness model and effort choices in JSON
    std::optional<AccountChoice> primaryAccount{}; // current bound account status, projected for windows only
    std::string primaryName{}; // the primary conversation's AI's own name (setup --name), projected for windows only
    std::string goal{};
    std::uint64_t goalNextMs = 0; // server wall-clock deadline, persisted with the goal and accepted turn
    // The session's names (AGENTS.md "Sessions"; sync/tab_sessions.h sessionName): the person's own (/name), the
    // harness's for it (following its renames), and a short one the server took from the person's first prompt in it;
    // the window shows the first that is not empty.
    std::string name{};
    std::string harnessName{};
    std::string promptName{};
    // Clean: made new, and nothing in it yet the person typed (AGENTS.md "Sessions": "so there is a dirty flag
    // per-session, and if not dirty, no confirm"; Glenn, 2026-12-05: "when I cmd-w on a session, "Let's begin" is
    // marking it dirty, and it shouldn't :)"). The server keeps it (store::Info::clean, applyStoredStep): only the info
    // that makes a session sets it; notices, and the AI's and its tools' entries (its answer to Command-N's opening
    // prompt, which keeps no entry), keep it (keepsClean); a person's or a bus entry, a queued prompt, or a cleared
    // context clears it for good.
    bool clean = false;
    // An archived session's (Command-W): when it was archived, in ms of the server's wall clock (0: not known, or not
    // archived). Only a page of archived sessions carries it (Hub::archivedPage, `nexus-server archived-page`); a live
    // session's is 0.
    std::uint64_t archivedMs = 0;
    bool operator==(const SessionInfo&) const = default;
};

struct SessionEntry {
    EntryKind kind = EntryKind::Notice;
    std::string text;
    bool closed = true;     // an open entry may still grow by text appended to its end; a closed one never changes
    std::uint32_t accountEmailEnd = 0;
    // A notice in plain words with its technical detail after it (a driver's error, server/driver_messages.h): the
    // byte where the detail starts; the window shows the text before it, and the detail one click away. Zero: none.
    std::uint32_t detailStart = 0;
    // A notice that answers the person's own command or act (Hub::applyMessage, Hub::set: /info, /usage, a setting, a
    // refusal; client/window.star _COMMANDS): the window's hide mode shows it (view.h hideModeKeeps). False otherwise.
    bool answer = false;
    // An AI entry whose text goes on the AI's text block of the AI entry before it: the server cut the block there,
    // where a message was taken into the turn or at the entry limit (server/supervisor.h Effect::continues).
    bool continues = false;
    // Peer talk (docs/peer-talk.md, models/PeerTalk.tla): another AI's bus message that opens a turn of its own or goes
    // into such a turn, and the AI's text and tool lines in that turn before anything the person wrote into it. Stock
    // hide mode ("show") hides the bus and tool entries while keeping the AI's prose; "fold" hides all of it except an
    // ending question (docs/peer-talk.md). Never the person's entry or a notice.
    bool peer = false;
    // A notice that says the AI's context was compacted (Supervisor's compaction end, or the person's /compact): the
    // window draws it as the light blue compaction bubble, in hide mode too (docs/compaction.md). False otherwise.
    bool compaction = false;
    bool operator==(const SessionEntry&) const = default;
};

using EntryRef = std::shared_ptr<const SessionEntry>;

inline constexpr char kAutoAccountTarget[] = "!auto";  // reserved SetAccount intent, invalid as a registry name

// An AI the server holds (accounts/registry.h, its ais.json): what a window needs to show the AI's tab and
// to start a session with it (an ensure naming it). The server is the authority on who the AIs are; the window
// shows them. A later version adds fields here and in schema/Nexus.schema's AI.
// Whether an AI can run, as the server's health check last found it (server/ai_health.h, models/AIReadiness.tla):
// Unknown before its first check (and from a server from before the check); Checking while a check runs (at the
// start, after a config reload, a change of the drivers file, a sign-in, or on demand); Ready when its driver line
// started in check mode and said it can start; NotReady with the plain reason and the one action that fixes it. An
// unknown value (a later server's) reads Unknown, which claims least.
enum class Readiness : std::uint8_t { Unknown = 0, Checking = 1, Ready = 2, NotReady = 3 };

struct ServerAI {
    std::string name;
    std::vector<AccountChoice> accounts{};   // in link order, empty with an older server
    bool canAutoAccount = false;
    Readiness readiness = Readiness::Unknown;
    std::string readyReason{};               // with NotReady: why it cannot run, in one plain sentence
    std::string readyFix{};                  // with NotReady: the one action that fixes it
    bool operator==(const ServerAI&) const = default;
};

// What the AI of a session is doing, as the server holds it now (server/supervisor.h Supervisor::activity): Busy
// while a turn is open or about to begin (a prompt waits, the driver starts, a stop is out); Idle when nothing runs and
// nothing will until the person sends (every queued prompt taken); Down when the AI cannot run (its driver crashed,
// failed to start too many times in a row, or has no login) until the person's next prompt. In memory only, never in
// the store: a server that starts again works it out afresh. The window's state cursor shows it (sync/client.h).
enum class Activity : std::uint8_t { Idle = 0, Busy = 1, Down = 2, Working = 3 };

// Whether the AI of a session is out of credits (server/credits.h, models/OutOfCredits.tla): its harness reported its
// account's usage limit and no other account could take the work. The window shows one "Out of credits" bubble under
// the transcript while `out`, never a transcript entry, and none once it is not (Glenn, 2026-11-30). `resetAt`: when
// the harness said the credits come back, Unix seconds; 0 when it did not say. `account`: the account that ran out, as
// the bubble names it ("Out of credits on <account>", Glenn, 2026-11-30): its email, else its label, else its name, as
// the hub resolves it (Hub::setCredits; the supervisor holds the account's name); empty from an older server, and the
// bubble then says "Out of credits" alone. In memory only, like the activity.
struct Credits {
    bool out = false;
    std::uint64_t resetAt = 0;
    std::string account;
    bool operator==(const Credits&) const = default;
};

struct SessionUsage {
    std::optional<std::uint64_t> contextUsed{};
    std::optional<std::uint64_t> contextWindow{};
    std::uint64_t inputTokens = 0;
    std::uint64_t outputTokens = 0;
    std::uint64_t cacheReadTokens = 0;
    std::uint64_t cacheWriteTokens = 0;
    bool hasTokens = false;
    std::optional<double> costUsd{};
    bool empty() const {
        return !contextUsed && !contextWindow && !hasTokens && !costUsd;
    }
    bool operator==(const SessionUsage&) const = default;
};

// Whether an entry of `kind` leaves a clean session clean (SessionInfo::clean; the same rule as store::Store::apply's):
// a notice, an AI's entry or a tool's, none of which the person typed. The person's prompt and a bus message do not.
constexpr bool keepsClean(EntryKind kind) {
    return kind == EntryKind::Notice || kind == EntryKind::AI || kind == EntryKind::Tool;
}

struct SessionView {
    SessionId id = 0;
    SessionInfo info;
    Activity activity = Activity::Idle;
    std::uint64_t first = 0;            // the transcript index (from 0) of entries[0]
    std::vector<EntryRef> entries;      // the transcript's tail, oldest first, through its newest entry
    std::vector<std::string> queue;     // prompts queued for later, oldest first
    std::uint32_t activeAgents = 0;
    Credits credits{};                  // out of credits, and when they reset (server's alone)
    bool compacting = false;            // its harness is compacting the AI's context now (server's alone, in memory)
    // Visible bus senders, sorted and unique. An older server supplies no roster.
    std::optional<std::vector<std::string>> busSenders{};
    AttentionMark attention{};          // whether it wants the person (sync/attention.h); the server's alone
    std::uint64_t total() const { return first + entries.size(); }  // the transcript's length
    bool operator==(const SessionView& x) const;
};

using SessionRef = std::shared_ptr<const SessionView>;

// Whether Command-W archives the session with no question, as far as its state tells (AGENTS.md "Sessions": "so there
// is a dirty flag per-session, and if not dirty, no confirm"): the server holds it clean (SessionInfo::clean), or, from
// what the window holds, nothing from its transcript's start is the person's and nothing is queued: every entry a
// notice, an AI's or a tool's (keepsClean), but for `opening` first, Command-N's opening prompt (ui_text
// session_new_prompt) the window sent by itself, sent or queued, which a server from before Action::opening keeps as
// the person's entry: Glenn, 2026-12-04, it is still "new session until i actually type something", and 2026-12-05,
// "when I cmd-w on a session, "Let's begin" is marking it dirty, and it shouldn't :)", so neither the opening nor the
// AI's answer to it makes it dirty. An empty `opening` is none. The window adds its own prompt's draft, queue and held
// message (view.cpp ArchiveSession).
inline bool archivesWithoutAsking(const SessionView& v, std::string_view opening = {}) {
    if (v.info.clean) return true;
    if (v.first != 0) return false;
    bool first = true;
    const auto isOpening = [&](std::string_view text) {
        const bool was = first;
        first = false;
        return was && !opening.empty() && text == opening;
    };
    for (const EntryRef& e : v.entries) {
        if (!e) return false;
        if (keepsClean(e->kind)) continue;
        if (e->kind != EntryKind::Person || !isOpening(e->text)) return false;
    }
    for (const std::string& q : v.queue)
        if (!isOpening(q)) return false;
    return true;
}

// Whether the serialized sender and body of a Bus entry may be displayed under this session's roster.
bool visibleBus(std::string_view text, const SessionView& view);

// How much of a transcript a state carries: the newest entries, at most `entries` of them, while their text totals at
// most `bytes`; the newest entry always, whatever its size.
struct Tail {
    std::size_t entries = 16;
    std::size_t bytes = 16 * 1024;
};

// The run of a queue `had` that a queue `now` starts with: `now` is had[skip, skip + keep) and then the prompts after
// them. A prompt taken from the front, prompts added at the end, or both, find the whole run; keep 0 when none is found.
// What a diff of format 7 or later sends of a changed queue (Sessions::diff_from), and what sync/pacer.h counts.
struct QueueRun {
    std::size_t skip = 0;
    std::size_t keep = 0;
};
QueueRun queueRun(const std::vector<std::string>& had, const std::vector<std::string>& now);

// A session's tail of a whole transcript, by those rules; `open`, when given, is the newest entry, after the tail, and
// outside its rules (it is within the hub's text limit): the newest closed entry is always carried with it.
SessionView tailOf(SessionId id, SessionInfo info, const std::vector<EntryRef>& transcript,
                   std::vector<std::string> queue, Tail tail, EntryRef open = nullptr,
                   std::optional<std::vector<std::string>> busSenders = std::nullopt);

class Sessions {
public:
    Sessions();
    // The sessions in order of id, no two with one id and none with id 0; throws std::logic_error otherwise.
    explicit Sessions(std::vector<SessionRef> sessions);

    const std::vector<SessionRef>& sessions() const { return *sessions_; }
    void replaceSessions(std::vector<SessionRef> entries) {
        sessions_ = std::make_shared<const std::vector<SessionRef>>(std::move(entries));
    }
    // The session supplied by the server's primary harness binding, or zero when none is present.
    SessionId primaryChat() const { return primaryChat_; }
    // The open secret requests (sync/secrets.h), oldest first, after the sessions, never a value.
    const std::vector<SecretRequest>& requests() const { return *requests_; }
    void setRequests(std::vector<SecretRequest> requests);
    // The server's AIs, in its AIs file's order, after the requests (schema's SessionsDiff.ais), whole in each diff
    // where they changed and in no other. aisKnown() is false until the server sets them, and from a server that holds
    // no AIs file it could read; a window then shows the AIs of the sessions it holds (sync/client.h aisOf).
    // Empty and known: the server has none.
    const std::vector<ServerAI>& ais() const { return *ais_; }
    // The list itself, shared by every copy of the state and every state a diff that does not carry the AIs is
    // applied to: one pointer until setAIs or clearAIs sets another, so that a window tells a new list from the
    // one it holds without comparing them (sync/ai_strip.h).
    const std::shared_ptr<const std::vector<ServerAI>>& aisList() const { return ais_; }
    bool aisKnown() const { return aisKnown_; }
    void setAIs(std::vector<ServerAI> ais);
    void clearAIs();
    // The AIs of `from`, known or not, its list shared and not copied.
    void shareAIs(const Sessions& from);
    // The live sign-in flows (sync/signin.h), by id, after the secret requests: schema's SessionsDiff.signins. The URL
    // is in an offer only in the state of the link of the window that holds it (Hub::stateFor); never in a state file.
    const std::vector<SignInOffer>& offers() const { return *offers_; }
    void setOffers(std::vector<SignInOffer> offers);
    // First action from this client still unapplied when the server built this exact state.
    std::uint64_t nextAction() const { return nextAction_; }
    void setNextAction(std::uint64_t next) { nextAction_ = next; }
    // The dashboards the server offers (sync/dashboards.h), in order: one tab each at the head of a window's strip.
    const std::vector<Dashboard>& dashboards() const { return dashboards_; }
    // The session the server holds this link's window to view (sync/attention.h; 0: none), in the state of that
    // window's link alone (Hub::stateFor).
    SessionId viewing() const { return viewing_; }
    void setViewing(SessionId session) { viewing_ = session; }
    void setDashboards(std::vector<Dashboard> list) { dashboards_ = std::move(list); }
    // The server's terminals (sync/terminal_state.h, docs/terminals.md), after the sign-in flows: from format 4 on the
    // wire (schema's SessionsDiff.terminals). terminalsServed() is false in a state from a server before them, which
    // runs none and offers none to make; terminalEpoch() names the run of the server whose terminals these are.
    const std::vector<TerminalRef>& terminals() const { return *terminals_; }
    bool terminalsServed() const { return terminalsServed_; }
    std::uint64_t terminalEpoch() const { return terminalEpoch_; }
    // Per-link only. The request disappears in the first diff after a reply or cancellation.
    std::uint64_t clientCallId() const { return clientCallId_; }
    const std::string& clientCall() const { return clientCall_; }
    void setClientCall(std::uint64_t id, std::string body) { clientCallId_ = id; clientCall_ = std::move(body); }

    // The server's client UI bundle (sync/ui_bundle.h), after the terminals: in the state of the link of a window
    // that takes it, once its stamp differs from the one the window's Hello said (server/server.cpp stateOf), and in
    // a diff only where its stamp changed from the state diffed from. Null: none (a server from before it, a window
    // that does not take it, or a window already in step). Shared, never copied.
    const UiBundleRef& uiBundle() const { return uiBundle_; }
    void setUiBundle(UiBundleRef bundle) { uiBundle_ = std::move(bundle); }
    // One immutable snapshot for this link. A later template takes effect on the next connection.
    const std::shared_ptr<const std::string>& clientTemplate() const { return clientTemplate_; }
    void setClientTemplate(std::shared_ptr<const std::string> snapshot) {
        clientTemplate_ = snapshot && !snapshot->empty() ? std::move(snapshot) : nullptr;
    }
    // In id order, no two with one id and none with id 0; throws std::logic_error otherwise.
    void setTerminals(bool served, std::uint64_t epoch, std::vector<TerminalRef> terminals);
    const TerminalView* findTerminal(TerminalId id) const;
    const SessionView* find(SessionId id) const;
    // The AI's first session: the one with the lowest id. Null when the AI has none.
    const SessionView* first(const std::string& aiName) const;

    // mosh's state interface.
    // Empty when the states are equal. Otherwise, for every session: unchanged, or what it is, its first index, and
    // from the first entry that `existing` does not hold as it is, each entry (the text it grew by, for one `existing`
    // holds open and that only grew), and its queue if that changed. A session `existing` has and this state lacks is
    // left out.
    std::string diff_from(const Sessions& existing) const;
    std::string init_diff() const;
    // Throws BadDiff, changing nothing, on malformed bytes or a diff from a state other than this one.
    void apply_string(const std::string& diff);
    // The format (sync/formats.h) diff_from writes and apply_string reads: a link's, agreed when it is made. A copy
    // keeps it; equality ignores it.
    std::uint32_t format() const { return format_; }
    void setFormat(std::uint32_t format) {
        format_ = format;
    }
    // How many fields and enum values the last diff applied held that this build does not know and skipped (a later
    // server's: schema's report.unknown), so that the window can log them. A copy keeps it; equality
    // ignores it.
    int unknown() const { return unknown_; }
    bool operator==(const Sessions& x) const;
    bool compare(const Sessions& x) const { return !(*this == x); }  // mosh's verbose check: true when they differ
    void subtract(const Sessions*) {}   // a state is the whole picture, not a stream: nothing to forget
    void reset_input() {}

private:
    std::shared_ptr<const std::vector<SessionRef>> sessions_;
    SessionId primaryChat_ = 0;
    std::shared_ptr<const std::vector<SecretRequest>> requests_;
    std::shared_ptr<const std::vector<ServerAI>> ais_;
    bool aisKnown_ = false;
    std::shared_ptr<const std::vector<SignInOffer>> offers_;
    std::shared_ptr<const std::vector<TerminalRef>> terminals_;
    bool terminalsServed_ = false;
    std::uint64_t terminalEpoch_ = 0;
    std::uint32_t format_ = kStateFormat;
    int unknown_ = 0;
    std::uint64_t nextAction_ = 0;
    std::vector<Dashboard> dashboards_;
    SessionId viewing_ = 0;
    UiBundleRef uiBundle_;
    std::uint64_t clientCallId_ = 0;
    std::string clientCall_;
    std::shared_ptr<const std::string> clientTemplate_;
};

// A state kept in a file, for `nexus --state` (a screenshot of what a server's state draws) and tests' fixtures: the
// line "nexus-state <format>" and the state's init_diff in that format, so the file says how to read it.
std::string stateFile(const Sessions& state);
// The state a file holds, read in its format (a later one than this build's as this build reads a later server's).
// False, saying why in one line, on bytes that are not a state file or a format older than this build's floor.
bool readStateFile(const std::string& bytes, Sessions* out, std::string* why);

} // namespace nexus::sync
