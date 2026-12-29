// Carried from v1.0.80 src/sync/attention.h as it was.
//
// Attention: which sessions want the person, decided by nexus-server and shown by every window (models/AppAttention.tla).
//
// A session is marked NeedsYou when, while no window views it, its turn ends with a question to the person, a long
// turn finishes, or its AI hits an error. Nothing is drawn from the mark: it drives the macOS notification alone. A window reports which session it
// views (ActionKind::View: the session of its selected tab while the window is shown and has the keyboard, else none),
// and the server clears that session's mark: so reading a tab on one machine clears its mark on every window. The
// window keeps none of this itself: its notifications come from the server's state, and it reconciles what
// it reports against what the server says it believes this window views (Sessions::viewing), so a reconnect, which
// ends the server's record of the window, is mended without any timer.
//
// No OS, no time and no I/O here: the server's clock and the long-turn threshold are arguments, so that the unit tests
// (app/sync/tests/attention_test.cpp) and the trace walk (app/sync/tests/attention_walk.cpp) drive exactly this code.

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::sync {

using SessionId = std::uint64_t;

// The mark's level: on the wire schema's Attention (None is absent). Wire value 1 (Unread, a badge no window draws
// any more) is never sent; a reader treats it as None.
enum class AttentionLevel : std::uint8_t { None = 0, NeedsYou = 2 };

// Why: on the wire schema's AttentionReason. Wire value 1 (Posted) is never sent; a reader treats it as None.
enum class AttentionReason : std::uint8_t { None = 0, Question = 2, Finished = 3, Failed = 4 };

// A session's mark as the server holds it and every window receives it (SessionView::attention).
struct AttentionMark {
    AttentionLevel level = AttentionLevel::None;
    AttentionReason reason = AttentionReason::None;
    std::uint64_t seq = 0;      // the event that set it: from 1, rising, so that a window notifies once per event
    std::string text;           // a short excerpt for a notification: the question, or the error's plain sentence
    bool operator==(const AttentionMark& o) const {
        return level == o.level && reason == o.reason && seq == o.seq && text == o.text;
    }
};

// The most bytes of a mark's text, cut between characters.
constexpr std::size_t kAttentionTextBytes = 200;

// The level an event of `reason` marks.
AttentionLevel levelOf(AttentionReason reason);

// Whether `reply` (an AI's last text in a turn) ends by asking the person something: its last non-blank line, with
// trailing Markdown emphasis, closing quotes and brackets taken off, ends with a question mark (ASCII or full-width).
bool asksQuestion(std::string_view reply);

// What a finished turn is: Question when the AI's last text asks one; Finished when it ran `turnMs` at or over
// `longTurnMs` (0: no turn counts as long); None otherwise.
AttentionReason turnEnded(std::string_view lastReply, std::uint64_t turnMs, std::uint64_t longTurnMs);

// A notification's excerpt of `text`: its last non-blank line (a question is usually the last), at most
// kAttentionTextBytes, cut between characters.
std::string excerpt(std::string_view text);

// The server's side. One per hub; in memory only (a restart starts with no marks and no viewers: windows report again
// as soon as they reconnect, models/AppAttention.tla Restart).
class AttentionDesk {
public:
    // Window `client` now views `session` (0: none). Its previous view ends. The session it views loses its mark.
    // Returns the sessions whose mark changed (cleared).
    std::vector<SessionId> view(const std::string& client, SessionId session);
    // Window `client` is gone (its link ended): it views nothing.
    void gone(const std::string& client);
    // The session is gone from every window: it wants nobody any more.
    void forget(SessionId session) { marks_.erase(session); }
    // What the server holds `client` to view (0: none), for that window's own state (Sessions::viewing).
    SessionId viewing(const std::string& client) const;
    // Whether any window views `session`.
    bool viewed(SessionId session) const;
    // An event in `session`: marks it NeedsYou when no window views it. Returns whether its mark changed.
    bool event(SessionId session, AttentionReason reason, std::string_view text);
    // The session's mark; a level None mark when it has none.
    AttentionMark mark(SessionId session) const;
    std::size_t viewers() const { return viewers_.size(); }

private:
    std::map<std::string, SessionId> viewers_;  // only windows that view a session
    std::map<SessionId, AttentionMark> marks_;  // only sessions with a mark
    std::uint64_t seq_ = 0;
};

// The window's side of its view reports. Each frame the window says what it views now (`desired`: its selected AI
// tab's session while it is shown and has the keyboard, else 0) and what the server's newest state says (`believed`,
// Sessions::viewing; `nextAction`, the first of its actions the server has not applied, 0 from a server before
// them). It sends a View when what it views changed, and once more when the server, having applied the last one,
// believes otherwise (it restarted, or the window's link was made anew); never in a loop.
class AttentionReporter {
public:
    // The session to send a View for now, if any. `connected`: the window's link is up.
    std::optional<SessionId> step(SessionId desired, SessionId believed, std::uint64_t nextAction, bool connected);
    // The View just handed to the link got action number `num`.
    void sent(SessionId session, std::uint64_t num);
    std::optional<SessionId> lastSent() const { return lastSent_; }

private:
    std::optional<SessionId> lastSent_;
    std::uint64_t lastNum_ = 0;
    std::optional<SessionId> mendedFrom_;   // the belief a resend already answered: no second resend for it
};

// What a window does about notifications: which to post and which to withdraw (the system's notification centre).
struct NotifyRules {
    bool enabled = true;
    std::set<std::string> quiet;            // AIs with notifications off
    std::uint64_t minIntervalMs = 60'000;   // per AI: at most one notification in this long
};

struct NotifySession {
    SessionId id = 0;
    std::string ai;
    AttentionMark mark;
};

struct Notification {
    SessionId session = 0;
    std::string ai;
    AttentionReason reason = AttentionReason::None;
    std::string text;
    std::uint64_t seq = 0;
    bool operator==(const Notification& o) const {
        return session == o.session && ai == o.ai && reason == o.reason && text == o.text && seq == o.seq;
    }
};

struct NotifyStep {
    std::vector<Notification> post;
    std::vector<SessionId> withdraw;    // sessions whose posted notification no longer stands (their mark cleared)
};

class AttentionNotifier {
public:
    // One state from the server: its sessions with their marks; `attended`, the session the person is looking at now
    // (its tab selected in a shown window with the keyboard; 0: none); `now`, the window's clock in ms. A NeedsYou
    // event not seen before is posted unless it is the attended session's, its AI is quiet, notifications are off,
    // or the AI had one within minIntervalMs (then it is only counted seen: no burst after the interval). The first
    // state seen after a launch posts nothing: its marks are from before. A session with a posted notification and no
    // mark now is withdrawn.
    NotifyStep step(const std::vector<NotifySession>& sessions, SessionId attended, std::uint64_t now,
                    const NotifyRules& rules);
    // The server run the next states come from (Sessions::terminalEpoch: drawn anew each time a server starts; 0, a
    // server that names none). A new run's desk numbers its marks from 0 again (AttentionDesk is in memory only), so
    // the seqs seen are forgotten, and its first state, as a launch's, posts nothing (models/AppAttention.tla OwedIsNew).
    void serverRun(std::uint64_t run);
    // For the walk (app/sync/tests/attention_walk.cpp): the run it last took, and the newest seq seen of `session`.
    std::uint64_t run() const { return run_; }
    std::uint64_t seen(SessionId session) const {
        const auto it = seen_.find(session);
        return it == seen_.end() ? 0 : it->second;
    }

private:
    bool primed_ = false;
    std::uint64_t run_ = 0;                         // the server run the states come from (serverRun)
    std::map<SessionId, std::uint64_t> seen_;       // each session's newest seq seen
    std::map<std::string, std::uint64_t> lastAt_;   // each AI's last notification's time
    std::set<SessionId> posted_;                    // sessions with a notification standing
};

} // namespace nexus::app::sync
