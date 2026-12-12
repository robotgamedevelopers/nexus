// Up, client to server: the person's actions as an append-only numbered list, the state mosh's Transport carries from
// the window to nexus-server (src/link). The client is its only writer. Each action gets the next number, 1, 2, 3 and
// so on, and keeps it; the server applies each number once, in order (Applier), however often or out of order mosh
// delivers the diffs that carry it. models/Link.tla is the model; tests/sync/link_walk.cpp binds this code to it.
//
// mosh's interface (src/network/transportsender-impl.h, networktransport-impl.h in mosh 1.4.0): the transport copies
// whole states all the time, so a copy is one shared pointer; it calls subtract(acknowledged state) on every state it
// keeps, so a state holds only the actions not yet known to be received, while its numbers stay absolute.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "sync/secrets.h"
#include "sync/sessions.h"

namespace nexus::sync {

// Each action names a session by its id (sync/sessions.h), never a tab: a window keeps which session each of its tabs
// shows to itself. What an action does is decided by the server, against the sessions it holds when it applies it.
//
// Across versions (docs/formats.md): the actions are schema's ActionsDiff table (schema/Nexus.schema), so a reader
// skips the fields it does not know and reads an action of a kind it does not know as Unknown (counted, never
// applied). Every server a window links to (format 6 on, sync/formats.h kActsFormat) carries out every kind below.
enum class ActionKind : std::uint8_t {
    Unknown = 0,    // read, never written: a kind from a later window, which the server counts and does not apply
    Send = 1,       // a prompt sent in a session: it goes in the transcript
    Queue = 2,      // a prompt queued in a session, for later
    Stop = 3,       // stop the AI's work in a session (no text): applied at once, never queued behind anything
    Create = 4,     // a new session with an AI (aiName): its account, model and effort copied from `session`,
                    // or, with session 0, the AI's defaults
    Ensure = 5,     // a session with an AI (aiName) only if the AI has none: what a window sends for each
                    // AI it shows, so that each has a session to show
    // A SetAccount text beginning with "+" names a command in server account policy. Real account IDs cannot
    // start with "+". A window sends these commands only when the server advertises linked accounts.
    SetAccount = 6, // the session's account, model or effort becomes `text` (empty: the harness's default), from its
    SetModel = 7,   // next turn on
    SetEffort = 8,
    // The accounts and AIs (accounts/registry.h, docs/accounts.md), decided by the server against its own:
    AddAccount = 9,     // an account (`account`) set up with its provider (`text`)
    RemoveAccount = 10, // an account (`account`) removed: every link to it goes, and its sessions move off it
    AddAI = 11,     // an AI (aiName) set up, with no accounts
    LinkAccount = 12,   // the AI (aiName) may run on the account (`account`), after those it has
    UnlinkAccount = 13, // the AI no longer runs on the account: its sessions on it move off it
    SetDefault = 14,    // the AI's default account becomes `account` (empty: none)
    // The secret dialog (sync/secrets.h):
    SecretAnswer = 15,  // the value the person pasted (`secret`) for request `request`
    SecretCancel = 16,  // the person cancelled request `request` (Escape)
    // In-app sign-in (sync/signin.h; schema's ActionKind SignInClaim, SignInOpened, SignInCallback):
    SignInClaim = 17,   // the window claims sign-in flow `request`, by its claim token (`text`)
    SignInOpened = 18,  // the window holding flow `request` (`text`, its claim token) opened its URL in the browser
    SignInCallback = 19,// the window's gate took flow `request`'s callback: its query (`secret`), from `text`'s window
    SignOut = 20,       // Claude logout, only when session still selects the exact named account
    ResolveLimit = 21, // accept a paused turn's offered target (aiName) for account, request and choice kind (text)
    SignInCancel = 22, // stop exactly one owned enrollment before its accepted callback is being verified
    // The code a vendor's sign-in page showed (`secret`), pasted into the window holding flow `request` (`text`, its
    // claim token), from the tab of session `session` (sync/signin.h signsInByPastedCode). A server from before it
    // reads it as Unknown and counts it; nothing of it is kept. (On the wire each kind rides under its name, so the
    // number here is this build's alone.)
    SignInCode = 23,
    // The person closes session `session` (sync/hub.h Hub::apply): it leaves every window's state and frees its place
    // under the limit on sessions; the server keeps it, its transcript included, and never reuses its id. A server
    // from before it reads it as Unknown and counts it, and the session stays open.
    Close = 24,
    // The window views session `session` (0: none): its selected AI tab while the window is shown and has the keyboard
    // (sync/attention.h). The server holds it per window, clears that session's attention mark, and tells the window
    // what it holds (Sessions::viewing). A server from before it reads it as Unknown and counts it.
    View = 25,
    // Enter on an empty prompt while the AI of session `session` works with prompts queued (no text): the person wants
    // the AI to stop and read them. The server decides (its policy's take_queue, sync/hub.h Hub::apply): with a turn
    // open and prompts queued, the turn is stopped as by Stop, and the next turn carries every queued prompt, in order,
    // as one prompt (server/supervisor.h Supervisor::takeQueue); otherwise nothing. A server from before it reads it as
    // Unknown and counts it.
    TakeQueue = 26,
    // The server's terminals (sync/terminal_state.h, docs/terminals.md). A server from before them reads each as
    // Unknown, counts it and applies nothing; the window offers none to a server whose state does not say it serves
    // them (SessionsChange::terminalsServed), so it sends none there.
    TerminalCreate = 27,    // a new terminal: `text` the window's opener token, `account` its directory (empty: home),
                            // `columns` and `rows` its screen
    TerminalInput = 28,     // bytes typed into terminal `terminal`, in `secret` (wiped once acknowledged)
    TerminalResize = 29,    // terminal `terminal`'s screen becomes `columns` by `rows`
    TerminalClose = 30,     // terminal `terminal` closes: its shell is ended
    // Command-L's pick: archived session `session` open again under its id (sync/hub.h Hub::loadSession). `request`
    // is the session the window's tab showed, where a refusal (the limit on open sessions) is said; 0 for none. The
    // window sends it only for a session a page of archived sessions named (`nexus-server archived-page`), which a
    // server from before it does not serve; one that read it anyway would read it as Unknown and count it.
    Load = 31,
};

// The last kind this build knows.
constexpr ActionKind kLastActionKind = ActionKind::Load;

// Whether `kind` is one of the terminals' four.
constexpr bool isTerminal(ActionKind kind) {
    return kind >= ActionKind::TerminalCreate && kind <= ActionKind::TerminalClose;
}

struct Action {
    std::uint64_t num = 0;  // its place in the list, from 1, never reused
    ActionKind kind = ActionKind::Send;
    SessionId session = 0;  // the session it names; a create's to copy from (0: none); an ensure's is 0
    std::string aiName; // a create's and an ensure's AI; empty for the rest
    std::string text;
    std::string account;    // the account an account action names; empty for the rest (and not on the wire for them)
    std::uint64_t request = 0;  // a secret answer's or cancel's request id; 0 for the rest
    SecretValue secret{};   // a secret answer's value, or a terminal's input; empty for the rest. Wiped when the action
                            // is freed, which is when mosh's acknowledgement subtracts it (Actions::subtract)
    bool pastesCode = false;    // a claim's: the window takes a vendor's pasted code in its tab (SignInCode); a window
                                // from before leaves it false, and is refused a flow that needs one (Hub, SignInClaim)
    bool opening = false;       // a send's: Command-N's opening prompt (ui_text session_new_prompt), which names no
                                // session (Hub::nameFromPrompt) and goes to the AI only, with no person's entry
                                // (Hub::applyMessage); a window from before leaves it false
    bool offMachine = false;    // a claim's: the window's browser cannot reach the server's loopback (not on the server's
                                // machine, no forward): a Codex flow it starts is the device flow (SignInDesk::claim)
    std::uint64_t terminal = 0;     // the terminal a terminal action names; 0 for the rest
    std::uint32_t columns = 0;      // a terminal create's or resize's screen; 0 for the rest
    std::uint32_t rows = 0;
    bool operator==(const Action&) const = default;
};

// What an action is, for a log or a test's message: its number, its kind and, for a secret's, its request id. Never its
// text or its value.
std::string describe(const Action& action);

class Actions {
public:
    Actions();
    // An empty list whose next action is numbered `next` (1 if 0): the state 0 both ends of a session start from when
    // a window, reconnecting, goes on with its numbers (link/mosh_link.h). Both ends must be given the same number.
    explicit Actions(std::uint64_t next);

    // The client's one write: appends `action` (its num ignored) with the next number and returns that number.
    std::uint64_t add(Action action);

    std::uint64_t first() const { return first_; }              // the number of the oldest action held
    std::uint64_t next() const { return first_ + held_->size(); } // the number the next action gets
    const std::vector<Action>& held() const { return *held_; }  // actions first() .. next() - 1

    // mosh's state interface.
    // The actions numbered existing.next() .. next() - 1, encoded; empty when there are none. Throws std::logic_error
    // if this state no longer holds them (existing is from before what this state subtracted) or existing is ahead of
    // this state: mosh never asks either (its sender diffs from states it sent after the one it subtracted).
    std::string diff_from(const Actions& existing) const;
    std::string init_diff() const;
    // Appends the actions a diff carries that this state lacks; skips those it already passed. Throws BadDiff, changing
    // nothing, on malformed bytes or a diff that starts after next() (a gap).
    void apply_string(const std::string& diff);
    bool operator==(const Actions& x) const;
    bool compare(const Actions& x) const { return !(*this == x); } // mosh's verbose check: true when they differ
    // Forgets the actions numbered below prefix->next(); the numbers of the rest stay.
    void subtract(const Actions* prefix);
    void reset_input() {}

    // Shares a close flag across copies of this state (mosh copies remote states from initial_remote): once closed,
    // apply_string refuses new diffs so a stopping server's shutdown loop never acknowledges actions after its last
    // store flush.
    void trackClose() { closed_ = std::make_shared<bool>(false); }
    void close() {
        if (closed_) {
            *closed_ = true;
        }
    }

    // The actions a diff carries, for the server, which reads them out of mosh's get_remote_diff(). Throws BadDiff.
    // `unknown` (when given) is how many fields and kinds of a later window's it skipped, for the log.
    static std::vector<Action> parse(const std::string& diff, int* unknown = nullptr);

private:
    std::uint64_t first_ = 1;
    std::shared_ptr<const std::vector<Action>> held_;
    std::shared_ptr<bool> closed_;
};

// A named window keeps this resend list across transport receipts. Reconnecting starts at first()
// and resends held() under their original numbers, even after mosh has subtracted those actions.
class ActionOutbox {
public:
    explicit ActionOutbox(std::uint64_t next = 1) : first_(next ? next : 1) {}
    void retain(const Action& numbered);
    void observe(const Sessions& durableState);
    std::uint64_t first() const { return first_; }
    const std::vector<Action>& held() const { return held_; }

private:
    std::uint64_t first_;
    std::vector<Action> held_;
};

// The server's side of one client's list: applies each action exactly once, in number order. apply() takes the actions
// a diff carried (Actions::parse); those numbered at or below applied() were applied before and are skipped. Returns the
// actions newly applied, in order. A list that starts past applied() + 1 would skip an action: it is refused whole,
// nothing is applied, and `refused` (when given) says why.
class Applier {
public:
    // `applied`: the number of the client's last action applied before this session (the store's counter).
    explicit Applier(std::uint64_t applied = 0) : applied_(applied), durable_(applied) {}
    // Only advance on a successful flush. A restart seeds both counters from the store.
    void commit(std::uint64_t through) {
        // Another link naming this client may have advanced the shared store farther.
        // Retire the prefix this link has seen, without acknowledging anything beyond it.
        if (through > durable_) durable_ = through < applied_ ? through : applied_;
    }
    std::uint64_t durable() const { return durable_; }
    std::uint64_t applied() const { return applied_; }
    std::vector<Action> apply(const std::vector<Action>& actions, std::string* refused = nullptr);

private:
    std::uint64_t applied_ = 0;
    std::uint64_t durable_ = 0;
};

} // namespace nexus::sync
