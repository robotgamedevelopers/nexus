#pragma once

#include "traits.h"
#include "types.h"

#include <functional>
#include <map>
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
bool friend_blocked(const FriendStatus& f);
bool friend_down_or_signed_out(const FriendStatus& f);
bool friend_zero_credits(const FriendStatus& f);
bool friend_unavailable(const FriendStatus& f);
std::string friend_unavailable_line(const FriendStatus& f, std::string_view duty_text = {});
bool relies_on_mention(std::string_view text, std::string_view collaborator);

const char* kind_name(NoteKind kind);
std::optional<NoteKind> kind_named(std::string_view name);

// Returns empty when a session can receive peer mail now; otherwise a human-readable hold reason.
// The hold reason of every message and wake for an AI the person stopped (v1 Hub::holdReason's STOPPED line).
std::string stopped_hold_reason(std::string_view ai_name);
std::string compute_hold_reason(const BusState& state, const SessionEndpoint& sess,
                                const std::map<std::string, RuntimeAvailability>& avail_map,
                                std::uint64_t now_ms, bool from_timer = false,
                                std::string_view timer_author = {}, bool older_held = false, bool cut_replay = false);

class FriendNotes {
public:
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
    const std::vector<FriendStatus>& last() const { return last_; }

private:
    std::vector<FriendStatus> last_;
    bool read_ = false;
    std::map<std::string, Held> held_;
    std::map<std::string, std::vector<FriendEvent>> joined_;
    std::set<std::pair<std::string, std::string>> low_said_;
    std::set<std::pair<std::string, std::string>> zero_said_;
    std::set<std::pair<std::string, std::string>> zero_told_;
    std::set<std::string> stuck_said_;
};

// Generates `[nexus: since you were last here]` block when resuming after interruption.
// Fresh sessions (!sess.has_replied) always return empty. `left_running`: what the AI left running and no summary has
// named yet, one line each, and `left_folded`: how many more were named before and are unchanged. After a long gap either
// is reason enough for a summary (v1 src/sync/hub.cpp returnSummary); alone, with nothing changed, not. `due`: what is past the
// time the AI gave it, a sentence each, which is always enough.
std::string build_return_summary(const BusState& state, std::uint64_t session_id,
                                 const std::vector<FriendStatus>& friends,
                                 const std::map<std::string, RuntimeAvailability>& avail_map,
                                 const std::map<std::uint64_t, DriverSessionState>& drivers,
                                 const std::function<bool(const std::string&, const std::string&)>& relies_on,
                                 bool woke_from_off_duty, std::uint64_t now_ms,
                                 const std::vector<std::string>& left_running = {}, std::size_t left_folded = 0,
                                 const std::vector<std::string>& due = {});

} // namespace nexus::app::bus
