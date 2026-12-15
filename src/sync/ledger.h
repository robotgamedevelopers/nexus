// Coming back (docs/coming-back.md; models/Ledger.tla): each AI's ledger of what it has in flight, the return summary
// its next turn opens with after an interruption, and its presence (on duty, available, off duty), which it sets itself
// and only itself.
//
// What an AI declares it owns (nexus_own) and its presence (nexus_duty) are kept in the server's store, as the store's
// applied keys (SessionStore::appliedFrom): each declaration one key holding it ("nexus:own:<ai>:<id>:<hex>"), its
// counter 1 while held and 2 once released; each presence the AI sets one key ("nexus:duty:<ai>:<n>:<hex>", n from 1,
// the newest the one in force), counter 1. So both are durable with the sessions, through a restart, a swap to a new
// build (which reads the same store) and every driver restart, with no new record kind in the store's format: an older
// server reads them as applied counters it never asks about. The rest of the ledger is what the server already holds:
// the sessions, their drivers' state, the held mail (Hub::sendBus).

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::sync {

using LedgerSession = std::uint64_t;

// The AI's presence (the AIs living in Nexus, 2026-12-01: "available" should feel separate from "on duty"):
//   On         work is delivered as it always was: a message arriving while the AI works goes into its running turn.
//   Available  messages arrive, and wake it when idle, but never into a turn it is in: one that comes while it works
//              waits for its next turn (Supervisor::bus).
//   Off        other AIs' messages wait: a Nexus AI's is held by nexus (Hub::holdReason), one over the message bus stays
//              in the bus inbox, and a /goal reminder is skipped; the person's prompts and the AI's own harness's wakes
//              still go.
enum class Duty : std::uint8_t { On = 0, Available = 1, Off = 2 };

const char* dutyName(Duty duty);                           // "on duty", "available", "off duty"
std::optional<Duty> dutyNamed(std::string_view word);      // "on", "available", "off"

struct Presence {
    Duty duty = Duty::On;
    std::uint64_t since = 0;    // Unix ms it was set (0: never set: on duty since the AI was made)
    std::uint64_t until = 0;    // Unix ms the AI said it expects to be back (0: not said); never acted on
    std::string note;           // one line the AI gave, for its senders
    bool operator==(const Presence&) const = default;
};

// Something an AI declared it owns, which Nexus cannot see (nexus_own declare).
struct Ownership {
    std::string id;             // "own-<n>", unique within the AI
    std::string what;           // one line
    std::string howToStop;      // one line; may be empty
    std::uint64_t since = 0;    // Unix ms it was declared
    std::uint64_t until = 0;    // Unix ms the AI expects it to end (0: not said); never acted on but to ask
    LedgerSession session = 0;  // the conversation that declared it
    bool operator==(const Ownership&) const = default;
};

inline constexpr std::size_t kMaxOwnWhat = 200;
inline constexpr std::size_t kMaxOwnHowToStop = 400;
inline constexpr std::size_t kMaxDutyNote = 200;
inline constexpr std::size_t kMaxOwnedPerAI = 32;
// The most messages each list of the ledger names one by one; the rest are counted (the summary goes before a prompt,
// within the protocol's line).
inline constexpr std::size_t kMaxLedgerMail = 20;
// A gap since an AI's last turn longer than this owes it a return summary at its next (docs/coming-back.md). A
// judgement, not measured: long enough that a working afternoon's pauses give none.
inline constexpr std::uint64_t kReturnGapMs = 2ull * 60 * 60 * 1000;

// The store's keys.
std::string ownPrefix(std::string_view ai);
std::string ownIdPrefix(std::string_view ai, std::string_view id);
std::string ownKey(std::string_view ai, const Ownership& own);
std::optional<Ownership> ownFromKey(std::string_view ai, std::string_view key);
std::string dutyPrefix(std::string_view ai);
std::string dutyKey(std::string_view ai, std::uint64_t n, const Presence& presence);
// The presence a key holds and its number n.
std::optional<std::pair<std::uint64_t, Presence>> dutyFromKey(std::string_view ai, std::string_view key);
// Whether a declaration was named in an earlier return summary of conversation `session` (Hub::returnSummary; Stella,
// 2026-12-08: about thirty remote jobs from two days before came back in every summary, burying the current timer):
// one key per declaration and conversation ("nexus:told:<ai>:<session>:<id>:<since>"), its counter 1 once it was named
// there, 2 once it was named there past its until time. A summary names a declaration again only when it changed since
// (it passed its until time); the rest are one count line. Per conversation: each of an AI's conversations is told
// what it was not (after a restart every one is owed a summary), never only the first to open a turn.
std::string toldKey(std::string_view ai, std::uint64_t session, const Ownership& own);

// An AI's `until`: "+<n>m" or "+<n>h" from now (n from 1, at most 7 days), or a UTC time "2026-12-01T18:00:00Z".
// Nothing for anything else, or a time not after now.
std::optional<std::uint64_t> untilOf(std::string_view text, std::uint64_t nowMs);
// A Unix ms time as "2026-12-01T18:00:00Z"; "a time not known" for 0.
std::string utcOf(std::uint64_t ms);
// One line of text an AI gave: no control character, not blank, within `bytes`.
bool oneLine(std::string_view text, std::size_t bytes);

// What the ledger or the return summary says, as the hub gathers it (Hub::ledgerView).
struct LedgerView {
    std::uint64_t now = 0;
    std::vector<std::string> changed;       // what changed while the AI was away, each one sentence
    std::vector<std::string> working;       // its other conversations at work, each one line
    // Its other conversations not at work (idle, stopped, out of credits), each one line with its state, oldest first:
    // a conversation of its own that stalled while it was away shows here (Emma, 2026-12-08: secondary sessions sat
    // idle across a credit pause and a restart, and nothing told her). Not in flight: nothing runs in them.
    std::vector<std::string> others{};
    std::vector<Ownership> owned;           // what it declared, oldest first
    // The return summary only: how many more it declared, named in an earlier summary and unchanged since, counted in
    // one line rather than named (toldKey). nexus_own list names every one.
    std::size_t ownedFolded = 0;
    struct Mail {
        std::string who;                    // the recipient (sent) or the sender (waiting)
        std::string subject;
        std::string sent;                   // "2026-12-01T14:03:07Z", or "a time not known"
        std::string where;                  // sent: where it is and why ("QUEUED ..."); waiting: "held" or "given"
        std::string id{};                   // sent: its message id, for nexus_bus_status delivery (empty: not known)
    };
    std::vector<Mail> sent;                 // messages it sent not yet given to their recipient, oldest first
    std::vector<Mail> waiting;              // messages waiting for it, oldest first
    std::size_t personQueued = 0;           // the person's prompts queued for it
    // nexus_own list only: each notice of ended work not yet confirmed received by a driver of the AI's (its head,
    // then its lines), so the facts stay readable while they wait (Supervisor::noteEndedWork).
    std::vector<std::string> endedWork{};
    std::vector<std::string> unavailable{}; // unavailable collaborators relevant to this AI (credits, down, signed out)
    Presence presence;
};

// Newer evidence about lines of an ended-work notice (server/supervisor.h noteEndedWork; each line opens with the
// process it is about, "zsh (pid 102): "): each `later` line replaces the line about the same process in `lines`, or
// is added after them, marked as an update (kEndedWorkUpdate) when `mark`.
inline constexpr std::string_view kEndedWorkUpdate = " (an update: newer evidence than an earlier notice gave)";
void supersedeEndedWork(std::vector<std::string>& lines, const std::vector<std::string>& later, bool mark);

// Whether anything is in flight (owned, sent, waiting, working, the person's queue).
bool inFlight(const LedgerView& view);
// The ledger as text, under `head`: each part only when it has something; "Nothing is in flight." when nothing is.
// In this order: what changed, who is waiting for the AI (new requests), what it left running (declared work marked
// unknown to nexus), what it sent not yet given, its presence. Of what it sent, the newest `sentNamed` are named one
// by one and the rest counted, with where to read every one. Pure: rendering changes nothing it lists.
// Of its other conversations not at work, the newest `othersNamed` are named and the rest counted.
std::string renderLedger(const LedgerView& view, std::string_view head, std::size_t sentNamed = kMaxLedgerMail,
                         std::size_t othersNamed = kMaxLedgerMail);
// How many of the messages the AI sent and not yet given its return summary names one by one: after a long outage
// they are old, and the requests waiting for it come first (Glenn, 2026-12-05, from Stella's swap of 2026-12-04).
inline constexpr std::size_t kReturnSentNamed = 3;
// How many of its other conversations not at work the return summary names; nexus_own list names up to kMaxLedgerMail.
inline constexpr std::size_t kReturnOthersNamed = 5;
// The head of the return summary, and of nexus_own list.
inline constexpr std::string_view kReturnHead = "[nexus: since you were last here]";
inline constexpr std::string_view kLedgerHead = "[nexus: your ledger]";

// How an AI's presence reads to another AI: "off duty until 2026-12-01T18:00:00Z (\"reading\")"; "said until" once
// that time has passed.
std::string presenceLine(const Presence& presence, std::uint64_t now);

} // namespace nexus::sync
