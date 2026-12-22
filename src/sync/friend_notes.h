// What one Nexus AI's friends are told of it without asking (Glenn, 2026-12-02: "Perfect! This is big I think. Let's
// add this now."): the changes of a friend's state (Hub::friends, the one place it is read) that matter to the others,
// one line each, held for each recipient and given it at the start of its next turn, never in one that runs; a burst
// within kCoalesceMs goes as one note, a friend's flips between working and idle as one line. A new AI joining is its own note, at once, and wakes every AI that is not
// working (Glenn: "adding a new AI is a big deal"). Each AI chooses which kinds it gets, every one on unless it turned it
// off (Glenn: "OK so each AI can filter them then"); filtering comes before coalescing. Never a note about a child
// agent's pip coming or going, and never one to the AI it is about. models/FriendPush.tla, bound by
// tests/model/friend_push_walk.cpp (FriendPushTrace.tla). Time is an argument: nothing here reads a clock.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::sync {

// What one Nexus AI is doing, from state the hub already holds (Hub::friends; nexus_bus_status who).
struct FriendStatus {
    std::string name;
    // working, idle, down (red: broken), configured (no session yet), or stopped: the person stopped it (Hub::stopped),
    // whatever runs, until the person prompts it (Glenn, 2026-12-10: "All friends are stopped except you. You should be
    // able to see this?"); or stalled: working, its turn quiet with messages delivered into it unanswered
    // (Hub::setStalled, server/turn_stall.h), which counts as working everywhere else.
    std::string state = "configured";
    std::optional<std::uint64_t> stalledSinceMs;   // stalled: its turn's last output (hub's clock, ms)
    std::uint32_t unconsumed = 0;                  // stalled: the messages delivered into it since
    bool stalledHeld = false;                      // stalled: its harness takes in nothing written into its turn,
                                                   // its driver still talking (rough edge re-ad3be78a)
    std::uint32_t pips = 0;                // cells of the working strip the window draws: the AI's turn and each child
    std::vector<std::string> children;     // one per child agent or background program: its harness's label, or ""
    std::vector<std::uint64_t> childSessions;  // in children's order: the session of the AI that started each one
    std::optional<std::uint64_t> forMs;    // how long it has been in that state, when the hub saw it change
    std::string goal, model, effort;
    std::string harness;                   // the harness its sessions run (its default one before it has any)
    std::string account;                   // as the window shows it: its email, else its label, else its name
    bool outOfCredits = false;
    std::uint64_t resetAt = 0;             // with outOfCredits: when they come back (Unix seconds; 0: not said)
    std::vector<std::string> credits;      // what is left of each usage window read, "5h 63% left"
    std::optional<unsigned> leastLeft;     // the least percent left of any of those windows, where one was read
    std::string tool;                      // while working, the name of the tool its turn shows last (never its arguments)
    std::optional<std::uint64_t> toolMs;   // and how long since it came
    std::size_t waiting = 0;               // Nexus messages from other AIs waiting for its next turn
    unsigned restartsToday = 0;            // recoveries of its sessions since 00:00 UTC (Supervisor, kMaxRecoveries)
    std::string note;                      // what it says it works on (status text), "" for nothing said
    std::string taking;                    // "open" or "busy" as it said (status open|busy), "" for not said
    std::vector<std::string> seat;         // what its seat grants, by name only: admin (Hub::adminWith), limited
    unsigned maxSubagents = 1024;          // the sub-agents it may run at once (ais.json max_subagents, Registry::maxSubagents)
    bool blocked = false;                  // a prompt to the person (secret, sign-in, model-limit) holds it now
    unsigned contextResets = 0;            // its compactions and clears since the server started
    // Online, or offline and why (Glenn, 2026-12-02: "who is online, who is offline"): "" online; else "never started",
    // "driver down since <UTC>: <why>", "signed out of <account>", "out of credits, back <time>".
    std::string offline;
    // How its last driver ended, its exit and the server's reason ("exited with status 0: retired at idle for a new
    // build"), "" when none has in this server's run (who <name>, docs/continuity.md).
    std::string lastEnd;
    std::optional<std::uint64_t> lastOnlineMs;   // when this server last saw it online (in memory: since its start)
    bool offDuty = false;                  // Nexus presence is off duty (Hub::presenceOf)
    bool operator==(const FriendStatus&) const = default;
};

// Changes within this long of a note's first go as one note.
inline constexpr std::uint64_t kCoalesceMs = 30'000;
// Friend notes are read (Hub::serveFriendNotes) only when a friend's state changed, at most this often, and at least
// this often for the changes time makes (a person's quiet spell ending, a message going stuck).
inline constexpr std::uint64_t kFriendsEveryMs = 1000;
inline constexpr std::uint64_t kFriendsHeartbeatMs = 60'000;

// What starts the notes that ride after a prompt's own text on its way to the driver (Hub::notesBlock): a scripted
// driver answers the prompt before it (src/driver/scripted.cpp).
inline constexpr std::string_view kNotesHeading = "\n\nnexus friend status (from nexus itself; no reply is needed):";

// A message another AI sent that has not reached the recipient's turn in this long is told to its sender.
inline constexpr std::uint64_t kStuckMs = 10 * 60'000;
// The most changes held for one AI; older ones are let go, and the note says how many.
inline constexpr std::size_t kMaxHeld = 50;
// Credits under this percent left are low, told once per account until they are back above it.
inline constexpr unsigned kLowCreditsPercent = 10;

// The kinds an AI chooses among (nexus_bus_status notify), by the names it uses. wake-from-others is a setting other
// work reads (whether timed notes from others wake it); no change is told by it. stopped is the person's stop and its
// end, nothing else (Glenn, 2026-12-10: "Nobody else but me can stop an AI so the name seems somewhat redundant."); a
// turn ending, a session breaking and going off duty are kinds of their own ("it seems that a turn ended, and a
// session broke are different states."). The names are what the store keeps (Hub::notifyOff); the order is not.
enum class NoteKind : std::uint8_t {
    Working, TurnEnded, SessionBroke, OffDuty, Stopped, Credits, CreditsLow, Online, Account, Model, Goal, Compaction,
    AiAdded, AiRemoved, Restart, Delivery, WakeFromOthers, Blocked, Stalled, Count
};
// Working, as the strip shows it: a stalled AI is still working (its turn is open).
bool friendWorking(const FriendStatus& f);
const char* kindName(NoteKind kind);
std::optional<NoteKind> kindNamed(const std::string& name);
// The kinds an AI turned off, as bits of NoteKind; 0 is every kind on, the default.
using KindsOff = std::uint32_t;
constexpr KindsOff bit(NoteKind kind) { return KindsOff(1) << static_cast<unsigned>(kind); }

// One change to tell: its kind, the AI it is about, its line, and, for a delivery, the one AI it goes to. A flip (an AI
// starting or stopping work: any child agent or background program counts as working, so it can flip all day) is held
// once per friend for each recipient, its latest, with when that came and how many came since the recipient's last
// turn: the note says where the friend is now, never fifty alternating lines (the cold reader's audit, 2026-12-05).
// Every other kind is real news and is held as it comes.
struct FriendEvent {
    NoteKind kind;
    std::string about;
    std::string line;
    std::string only{};
    bool flip = false;
    bool immediate = false;                // hard availability changes (credits, blocked, recovery) go without delay
    std::uint64_t since = 0;               // held: when its latest flip came
    std::size_t flips = 0;                 // held: the flips it stands for
    std::size_t returned = 0;              // a removal: the recipient's messages to it returned (FriendNotes::returned)
    // Held: when it came. Going offline (driver down, signed out, off duty): why, as `who` says it (FriendStatus::offline),
    // so that a friend that goes down and comes back again and again is one line with its first and last cause
    // (FriendNotes::ready; 2026-12-07: six restarts were 18 lines).
    std::uint64_t at = 0;
    std::string cause{};
    // A line that says how many children the friend runs (offline, 0% credits, waiting on a prompt): that count when
    // it came. FriendNotes::ready says the count `who` reads at the time it gives the note, and this one beside it
    // when they differ (2026-12-19: "Emma offline for credits; 48 children running" given four minutes after her
    // children ended, while `who emma` said 0).
    std::optional<std::size_t> children{};
    bool operator==(const FriendEvent&) const = default;
};

// A message an AI sent that has not reached its recipient's turn (Hub: held, or given to the driver and waiting).
struct Undelivered {
    std::string id, sender, recipient;
    bool operator==(const Undelivered&) const = default;
};

// Shared collaborator availability helpers (used by FriendNotes and Ledger/returnSummary).
std::string displayAiName(std::string_view name);
std::string childrenCountText(std::size_t count);
bool friendSignedOut(const FriendStatus& f);
bool friendDownOrSignedOut(const FriendStatus& f);
bool friendZeroCredits(const FriendStatus& f);
bool friendUnavailable(const FriendStatus& f);
std::string friendUnavailableLine(const FriendStatus& f, std::string_view dutyText = {});

class FriendNotes {
public:
    // The changes between two readings of every AI, in their order: what each kind says (the coordinator's list,
    // Glenn's rules). The first reading tells nothing. Credits low is told once per AI and account until they are back.
    std::vector<FriendEvent> changes(const std::vector<FriendStatus>& before, const std::vector<FriendStatus>& after);

    // A reading of every AI at `now`, and the messages not yet in a turn: each change goes to every AI in `after` but
    // the one it is about (a delivery only to its sender), that has not turned its kind off (`off`), held for it.
    // `landed`: messages told stuck that have since reached their turn; each sender is told so, once (Johnny,
    // 2026-12-05: notes "sat queued for hours with no signal when they landed").
    // `reliesOn(recipient, about)`: when true, hard offline changes (session-broke: driver down or signed out; off-duty;
    // blocked) still deliver even if the recipient turned their kind off.
    void observe(std::uint64_t now, const std::vector<FriendStatus>& after, const std::vector<Undelivered>& stuck,
                 const std::function<KindsOff(const std::string&)>& off, const std::vector<Undelivered>& landed = {},
                 const std::function<bool(const std::string&, const std::string&)>& reliesOn = {});

    // What `recipient` would be given now: the new AIs first (each its own note), then the changes held since at least
    // kCoalesceMs as one note. A friend that went offline twice or more, or had its driver restarted twice or more, is
    // one line in it, where its last such change stands: how often it went offline and came back, its first and last
    // cause with their times, how often it was restarted, and whether it is online now; its other news as it came. Empty: nothing to give. Whether its turn runs is the hub's to know (Hub::notesGivable):
    // nothing here gives into a turn. Nothing is removed: `given` does that once they are delivered.
    std::vector<std::string> ready(const std::string& recipient, std::uint64_t now) const;
    // What `ready` gave at `now` was delivered to `recipient` (committed with the turn it rides on): it goes. A
    // delivery refused keeps them for the next turn.
    void given(const std::string& recipient, std::uint64_t now);
    // The AIs a note waits for that wakes them (a new AI joined; a friend stalled, to an admin AI), not working now.
    std::vector<std::string> toWake(const std::function<bool(const std::string&)>& working) const;
    // `recipient` turned `kind` off: what it holds of that kind goes.
    void turnedOff(const std::string& recipient, KindsOff off);
    // An AI removed: what it holds goes.
    void forget(const std::string& recipient);
    // One more of `sender`'s messages to `to`, an AI removed, was returned (Hub::returnCutMail: marked once, so counted
    // once): held for `sender` as the removal's note, which says how many, one line however many there are.
    void returned(std::uint64_t now, const std::string& sender, const std::string& to);

    struct Held {
        std::uint64_t first = 0;               // when the oldest held change came
        std::vector<FriendEvent> events;       // in order, the newest kMaxHeld of them
        std::size_t dropped = 0;               // older ones let go past kMaxHeld
        bool operator==(const Held&) const = default;
    };
    const std::map<std::string, Held>& held() const { return held_; }
    const std::map<std::string, std::vector<FriendEvent>>& joined() const { return joined_; }
    const std::vector<FriendStatus>& last() const { return last_; }

private:
    std::vector<FriendStatus> last_;
    bool read_ = false;
    std::map<std::string, Held> held_;                       // by recipient: changes held for its next turn
    std::map<std::string, std::vector<FriendEvent>> joined_; // by recipient: new AIs to tell at once, each alone
    std::set<std::pair<std::string, std::string>> lowSaid_;  // (AI, account) told low until back above
    std::set<std::pair<std::string, std::string>> zeroSaid_; // (AI, account) at 0% until back above
    std::set<std::pair<std::string, std::string>> zeroTold_; // (AI, account) told 0% directly (suppresses outOfCredits double-fire)
    std::set<std::string> stuckSaid_;                        // message ids told stuck
};

} // namespace nexus::sync
