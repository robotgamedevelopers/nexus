#pragma once

#include "ledger_view.h"
#include "traits.h"
#include "types.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

const char* duty_name(Duty d);
std::optional<Duty> duty_named(std::string_view word);
std::string presence_line(const Presence& p, std::uint64_t now_ms);

std::string display_ai_name(std::string_view name);
std::string children_count_text(std::size_t count);
// #1313: an unlabelled background shell's label in who — what it is and the program its command runs,
// never its arguments (a shell's command can hold a secret). "background program" where no name can be read.
std::string program_label(std::string_view command);
bool friend_signed_out(const FriendStatus& f);
// Working, as the strip shows it: a stalled AI is still working (its turn is open).
bool friend_working(const FriendStatus& f);
bool friend_down_or_signed_out(const FriendStatus& f);
bool friend_zero_credits(const FriendStatus& f);
bool friend_unavailable(const FriendStatus& f);
std::string friend_unavailable_line(const FriendStatus& f, std::string_view duty_text = {});
// "2026-12-24 21:05 UTC", as who says when credits come back; "no reset time known" for 0.
std::string reset_text(std::uint64_t reset_at_s);
bool relies_on_mention(std::string_view text, std::string_view collaborator);

const char* kind_name(NoteKind kind);
std::optional<NoteKind> kind_named(std::string_view name);

// The kinds an AI turned off (kept in the store by muted.h; here as the bus holds them).
KindsOff kinds_off_of(const std::map<std::string, RuntimeAvailability>& avail_map, std::string_view ai_name);

// Whether an AI waits on another: a message, a wake or a note of its that the other has not taken (bus.cpp).
bool relies_on_by_mail(const BusState& state, const std::string& ai, const std::string& collaborator);

// What starts the friend notes that ride after a prompt's own text (v1.0.80 friend_notes.h kNotesHeading).
inline constexpr std::string_view kFriendNotesHeading =
    "\n\nnexus friend status (from nexus itself; no reply is needed):";
// The notes as they ride on a turn's prompt (Hub::notesBlock), and as the turn of their own a new AI's note opens
// (Hub::wakeWithNotes: no colon there). Empty for none.
std::string friend_notes_block(const std::vector<std::string>& notes);
std::string friend_wake_prompt(const std::vector<std::string>& notes);
// The same as the person sees it: from "friends", without nexus's heading (WakeDeliveryRequest::bus_shown).
std::string friend_wake_shown(const std::vector<std::string>& notes);

// Returns empty when a session can receive peer mail now; otherwise a human-readable hold reason.
// The hold reason of every message and wake for an AI the person stopped (v1 Hub::holdReason's STOPPED line).
std::string stopped_hold_reason(std::string_view ai_name);
std::string compute_hold_reason(const BusState& state, const SessionEndpoint& sess,
                                const std::map<std::string, RuntimeAvailability>& avail_map,
                                std::uint64_t now_ms, bool from_timer = false,
                                std::string_view timer_author = {}, bool older_held = false, bool cut_replay = false);

// What one AI's friends are told of it without asking, as v1.0.80 (src/sync/friend_notes.h, read as the specification;
// models/FriendPush.tla, bound to this class through BusEngine by tests/friend_push_walk.cpp).
class FriendNotes {
public:
    // The AIs the bus did not know before this run: the first reading tells their friends of them, and of nothing else.
    void new_at_start(std::set<std::string> ais) { new_at_start_ = std::move(ais); }

    struct Held {
        std::uint64_t first = 0;
        std::vector<FriendEvent> events;
        std::size_t dropped = 0;
    };

    std::vector<FriendEvent> changes(const std::vector<FriendStatus>& before,
                                     const std::vector<FriendStatus>& after);

    void observe(std::uint64_t now_ms, const std::vector<FriendStatus>& after,
                 const std::vector<Undelivered>& stuck,
                 const std::function<KindsOff(const std::string&)>& off,
                 const std::vector<Undelivered>& landed = {},
                 const std::function<bool(const std::string&, const std::string&)>& relies_on = {});

    std::vector<std::string> ready(const std::string& recipient, std::uint64_t now_ms) const;
    void given(const std::string& recipient, std::uint64_t now_ms);
    std::vector<std::string> to_wake(const std::function<bool(const std::string&)>& working) const;
    void turned_off(const std::string& recipient, KindsOff off);
    void forget(const std::string& recipient);
    void returned(std::uint64_t now_ms, const std::string& sender, const std::string& to);

    const std::map<std::string, Held>& held() const { return held_; }
    const std::map<std::string, std::vector<FriendEvent>>& joined() const { return joined_; }
    const std::vector<FriendStatus>& last() const { return last_; }

private:
    std::vector<FriendStatus> last_;
    bool read_ = false;
    std::set<std::string> new_at_start_;
    std::map<std::string, Held> held_;
    std::map<std::string, std::vector<FriendEvent>> joined_;
    std::set<std::pair<std::string, std::string>> low_said_;
    std::set<std::pair<std::string, std::string>> zero_said_;
    std::set<std::pair<std::string, std::string>> zero_told_;
    std::set<std::string> stuck_said_;
};

// What such a message says besides when a restart cut the turn it was given in: that nexus gives it again. "" for any other.
std::string again_line(const BusMessage& m);

// What a message not yet given says of itself to its sender (nexus_bus_status delivery, and the ledger).
std::string delivery_line(const BusState& state, const BusMessage& m);

// What the bus does not know of the ledger's mail. Unset: nothing of it is in a driver, and a line is delivery_line's.
struct LedgerMail {
    // Whether a message counted Delivered is still in its driver's queue, for the next turn.
    std::function<bool(const BusMessage&)> in_driver;
    // What it says of itself to its sender.
    std::function<std::string(const BusState&, const BusMessage&)> sent_line;
};

// The ledger's two parts of mail for `ai`: what waits for it (first what its driver has), and what it sent that is not yet
// given, each oldest first. Timed messages are nexus_bus_status scheduled's. `given`: the messages (seq) the turn being
// opened gives, which wait no more.
void fill_ledger_mail(LedgerView& view, const BusState& state, std::string_view ai, const Presence& presence,
                      const std::set<std::uint64_t>& given = {}, const LedgerMail& mail = {});

// What the engine and the bus know of a session's absence besides the bus's state.
struct ReturnFacts {
    LedgerView view;                  // its other conversations, the person's queued prompts, what it left running
    std::string account;                      // the session's now
    std::optional<std::string> last_account;  // at its last turn
    std::vector<std::string> due;             // declarations past their until time that were not said to be, a sentence each
    std::uint64_t server_started_ms = 0;
    std::string back;                         // the way back from off duty, a sentence
    LedgerMail mail;                          // of its mail, what the drivers know
};

// `[nexus: since you were last here]`, v1's Hub::returnSummary (src/sync/hub.cpp:6235-6298): only when something changed
// while the AI was away, and, when that is no more than time, only with something in flight or a collaborator away. A fresh
// conversation gets none (docs/coming-back.md).
std::string build_return_summary(const BusState& state, std::uint64_t session_id,
                                 const std::vector<FriendStatus>& friends,
                                 const std::map<std::string, RuntimeAvailability>& avail_map,
                                 const std::map<std::uint64_t, DriverSessionState>& drivers,
                                 const std::function<bool(const std::string&, const std::string&)>& relies_on,
                                 std::uint64_t now_ms, ReturnFacts facts, const std::set<std::uint64_t>& given = {});

} // namespace nexus::app::bus
