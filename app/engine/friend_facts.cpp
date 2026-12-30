#include "app/engine/friend_facts.h"

#include "app/bus/presence.h"
#include "app/drivers/meter.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace nexus::app::engine {
namespace {

constexpr std::uint64_t kDayMs = 86'400'000;

// One line of at most `max` bytes, whole UTF-8 characters.
std::string cut(std::string text, std::size_t max) {
    for (char& c : text) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    const auto first = text.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    text = text.substr(first, text.find_last_not_of(' ') - first + 1);
    if (text.size() <= max) return text;
    std::size_t end = max;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    return text.substr(0, end) + "...";
}

std::string without_stop(std::string text) {
    while (!text.empty() && (text.back() == '.' || text.back() == ' ')) text.pop_back();
    return text;
}

// v1 quotaWindowText (src/sync/hub.cpp:411): "5h 63% left", "7d Fable 12% left".
std::string window_text(unsigned minutes, const std::string& model, unsigned used) {
    const std::string span = minutes % 1440 == 0 ? std::to_string(minutes / 1440) + "d"
                             : minutes % 60 == 0 ? std::to_string(minutes / 60) + "h"
                                                 : std::to_string(minutes) + "m";
    return span + (model.empty() ? "" : " " + model) + " " + std::to_string(100 - std::min(used, 100u)) + "% left";
}

// Why the session shows down, in a few words a friend can act on (v1 Supervisor::downWhy, supervisor.cpp:973-997).
std::string down_why(const drivers::SessionSnapshot& snap) {
    if (snap.sign_in_held) {
        const std::string& account = snap.config.account;
        return (account.empty() ? std::string("its harness") : "its account " + account) +
               " needs a sign-in, which only the person can give";
    }
    if (snap.last_turn_errored && !snap.last_error_message.empty()) {
        const std::string said = without_stop(cut(snap.last_error_message, 300));
        return (snap.last_error_code == "driver_exit" || snap.driver_down ? "its driver failed: "
                                                                          : "its last turn ended in an error: ") + said;
    }
    return "its driver is down";
}

// A driver that is down with no error said of it is merely not running (one the last server left): its next prompt
// starts it, and v1 showed such a session at rest.
bool merely_not_running(const drivers::SessionSnapshot& snap) {
    return snap.driver_down && !snap.sign_in_held && !snap.turn_errored && !snap.last_turn_errored;
}

}  // namespace

std::string FriendFacts::Seen::shown_as() const {
    std::string all;
    for (const std::string* field : {&ai, &account, &harness, &model, &effort, &goal, &down_why, &tool, &last_end}) {
        all += *field;
        all += '\x1f';
    }
    for (const std::string& child : children) {
        all += child;
        all += '\x1e';
    }
    for (const auto& w : usage) all += std::to_string(w.minutes) + w.model + "=" + std::to_string(w.used_percent) + ",";
    for (const std::uint64_t n : {static_cast<std::uint64_t>(rank), std::uint64_t{waits}, std::uint64_t{pips}, std::uint64_t{credits_out}, std::uint64_t{signed_out},
                                  reset_at, std::uint64_t{restarts}, restart_day}) {
        all += std::to_string(n) + ",";
    }
    return all;
}

void FriendFacts::look(Seen& s, const drivers::SessionSnapshot& snap, bool made, std::uint64_t now_ms) {
    // Its driver: ended, and why; started again to recover one that ended with work open.
    const bool told = snap.driver_ends != s.ends;
    const bool gone = s.alive && (!snap.driver_alive || snap.last_driver_pid != s.pid);
    if (!made && (told || gone)) {
        s.last_end = told ? snap.last_end : "ended by nexus";
        // One the person's stop ended had its work stopped first: the next one recovers nothing.
        s.recovery_owed = s.recovery_owed || (told && s.working && snap.last_end != drivers::kEndedAfterStop);
    } else if (made) {
        s.last_end = snap.last_end;
    }
    if (!made && snap.driver_alive && s.recovery_owed && (told || gone || !s.alive)) {
        const std::uint64_t day = now_ms / kDayMs;
        if (s.restart_day != day) s.restarts = 0;
        s.restart_day = day;
        ++s.restarts;
        s.recovery_owed = false;
    }
    s.alive = snap.driver_alive;
    s.pid = snap.last_driver_pid;
    s.ends = snap.driver_ends;
    s.working = snap.open_turn != 0 || snap.child_count != 0;
    // A conversation cleared: its transcript starts again.
    if (!made && snap.transcript.size() < s.transcript) ++context_resets_[s.ai];
    s.transcript = snap.transcript.size();

    // Whether its turn answers what comes into it. Every message into a turn stays in one of these lists until its end.
    const std::size_t into = snap.pending_steers.size() + snap.in_flight_steers.size() + snap.delivered_steers.size() +
                             snap.refused_steers.size() + snap.queue.size();
    const bool same_turn = s.stall.open() == snap.open_turn;
    s.stall.turn(snap.open_turn, now_ms);
    if (same_turn && into > s.into_turn) s.stall.delivered(static_cast<std::uint32_t>(into - s.into_turn));
    s.into_turn = into;
    if (snap.heard != s.heard) s.stall.output(now_ms);
    s.heard = snap.heard;
    std::map<std::uint64_t, std::uint64_t> untaken;
    for (const std::uint64_t id : snap.in_flight_steers) {
        const auto known = s.untaken.find(id);
        untaken[id] = same_turn && known != s.untaken.end() ? known->second : now_ms;
    }
    s.untaken = std::move(untaken);
}

void FriendFacts::session_seen(const drivers::SessionSnapshot& snap, std::uint64_t sid, bool live,
                               drivers::SessionActivity shown, std::uint64_t now_ms, bool waits) {
    if (!live) {
        if (sessions_.erase(sid) != 0) dirty_ = true;
        return;
    }
    const auto [it, made] = sessions_.try_emplace(sid);
    Seen& s = it->second;
    const std::string before = made ? std::string() : s.shown_as();
    const Rank rank_before = s.rank;
    const auto resets_before = context_resets_[snap.config.ai_name];
    // Online until this look finds otherwise.
    if (!made && online_.count(s.ai) != 0) last_online_ms_[s.ai] = now_ms;

    s.ai = snap.config.ai_name;
    look(s, snap, made, now_ms);
    s.account = snap.shown_account();
    s.harness = std::string(drivers::harness_name(snap.shown_harness()));
    s.model = snap.config.model;
    s.effort = snap.config.effort;
    s.goal = cut(snap.goal, 200);
    s.fallback = drivers::account_has_fallback_credits(snap.config.harness, snap.config.account_has_fallback);
    s.credits_out = snap.credits.out() && !s.fallback && s.account == snap.config.account;
    s.usage.clear();
    if (const auto known = config_.usage ? config_.usage(s.account) : std::nullopt) {
        // The limit's own mark is no window: the session is out of credits then, and says so.
        for (const auto& w : known->windows) {
            if (w.minutes != drivers::UsageBook::kLimitMinutes) s.usage.push_back(w);
        }
    }
    // An account the book does not keep: what this session's driver said of it (as DriverSessionManager::usage_report_of).
    if (s.usage.empty() && s.account == snap.config.account && snap.meter) {
        for (const auto& q : snap.meter->quota) {
            s.usage.push_back({q.minutes, q.model, static_cast<unsigned>(std::clamp(std::lround(q.used_percent), 0L, 100L)), 0});
        }
    }
    s.reset_at = s.credits_out ? snap.credits.reset_at() : 0;
    s.rank = shown == drivers::SessionActivity::Working || shown == drivers::SessionActivity::Busy ? Rank::Working
             : shown == drivers::SessionActivity::Down && !merely_not_running(snap)                ? Rank::Down
                                                                                                   : Rank::Idle;
    s.down_why = s.rank == Rank::Down ? down_why(snap) : std::string();
    // One at rest whose AI the last health check found cannot run shows down from then on (v1 Hub::refresh).
    if (s.rank == Rank::Idle && config_.not_ready) s.down_why = cut(config_.not_ready(s.ai), 300);
    if (!s.down_why.empty()) s.rank = Rank::Down;
    s.waits = waits && s.rank == Rank::Idle;
    if (s.waits) s.rank = Rank::Working;
    s.signed_out = config_.signed_out && config_.signed_out(s.account);
    s.pips = s.rank == Rank::Working ? std::max(1u, snap.child_count + (snap.open_turn != 0 ? 1u : 0u)) : 0u;
    s.children = snap.child_labels;
    s.children.resize(std::min<std::size_t>(snap.child_count, 1024));
    s.tool = snap.open_turn != 0 ? cut(snap.tool, 80) : std::string();
    s.tool_at_ms = snap.tool_at_ms;
    if (made || s.rank != rank_before) s.since_ms = now_ms;
    dirty_ = dirty_ || made || before != s.shown_as() || resets_before != context_resets_[s.ai];
}

std::string FriendFacts::account_text(const std::string& account) const {
    const auto it = config_.account_text.find(account);
    return it == config_.account_text.end() ? account : it->second;
}

// The session shown for its AI: the busiest, the newest among equals.
void FriendFacts::read_session(bus::FriendStatus& f, const Seen& s, std::uint64_t now_ms) const {
    f.state = s.rank == Rank::Working ? "working" : s.rank == Rank::Down ? "down" : "idle";
    f.since_ms = s.since_ms;
    if (s.rank == Rank::Working && f.unconsumed != 0) {
        f.state = "stalled";
        f.since_ms = f.stalled_since_ms;
    } else {
        f.stalled_since_ms.reset();
        f.unconsumed = 0;
        f.stalled_held = false;
    }
    f.goal = s.goal;
    f.model = s.model;
    f.effort = s.effort;
    f.harness = s.harness;
    f.account = account_text(s.account);
    f.out_of_credits = s.credits_out;
    f.reset_at = s.reset_at;
    f.last_end = cut(s.last_end, 300);
    std::string spent;   // the first spent window that applies to its model (v1 Hub::zeroQuotaWindow)
    for (const auto& w : s.usage) {
        f.credits.push_back(window_text(w.minutes, w.model, w.used_percent));
        const bool applies = w.model.empty() ||
                             (!s.model.empty() && bus::ascii_lower(s.model).find(bus::ascii_lower(w.model)) != std::string::npos);
        if (!applies || s.fallback) continue;
        f.least_left = std::min(f.least_left.value_or(100u), 100 - std::min(w.used_percent, 100u));
        if (w.used_percent >= 100 && spent.empty()) spent = f.credits.back();
    }
    if (f.state == "down") {
        f.offline = "driver down since " + bus::utc_time(s.since_ms) + (s.down_why.empty() ? "" : ": " + s.down_why);
        if (!spent.empty() && f.offline.find("0% credits") == std::string::npos &&
            f.offline.find("out of credits") == std::string::npos) {
            f.offline += " (0% credits left)";
        }
    } else if (s.signed_out) {
        f.offline = "signed out of " + f.account;
    } else if (s.credits_out) {
        f.offline = "out of credits, back " + bus::reset_text(s.reset_at);
    } else if (s.rank == Rank::Idle && !spent.empty()) {
        f.offline = "0% credits left (" + spent + ")";
    }
    if (s.rank == Rank::Working && !s.tool.empty()) {
        f.tool = s.tool;
        if (s.tool_at_ms != 0 && now_ms >= s.tool_at_ms) f.tool_since_ms = s.tool_at_ms;
    }
}

std::string FriendFacts::down(std::uint64_t sid) const {
    const auto it = sessions_.find(sid);
    return it == sessions_.end() ? std::string() : it->second.down_why;
}

bool FriendFacts::waits(std::uint64_t sid) const {
    const auto it = sessions_.find(sid);
    return it != sessions_.end() && it->second.waits;
}

std::vector<bus::FriendStatus> FriendFacts::read(std::uint64_t now_ms) {
    std::vector<FriendSeat> seats = config_.seats;
    for (const auto& held : sessions_) {
        const std::string& ai = held.second.ai;
        if (std::none_of(seats.begin(), seats.end(), [&](const FriendSeat& seat) { return seat.ai == ai; })) {
            FriendSeat seat;
            seat.ai = ai;
            seat.admin = config_.is_admin && config_.is_admin(ai);
            seats.push_back(std::move(seat));
        }
    }
    std::vector<bus::FriendStatus> out;
    for (const FriendSeat& seat : seats) {
        bus::FriendStatus f;
        f.name = seat.ai;
        f.harness = seat.harness;
        f.max_subagents = seat.max_subagents;
        if (seat.admin) f.seat.push_back("admin");
        else if (seat.limited) f.seat.push_back("limited");
        if (const auto resets = context_resets_.find(seat.ai); resets != context_resets_.end())
            f.context_resets = resets->second;
        const Seen* shown = nullptr;
        for (const auto& [sid, s] : sessions_) {
            if (s.ai != seat.ai) continue;
            f.pips += s.pips;
            f.children.insert(f.children.end(), s.children.begin(), s.children.end());
            f.child_sessions.insert(f.child_sessions.end(), s.children.size(), sid);
            if (s.restart_day == now_ms / kDayMs) f.restarts_today += s.restarts;
            std::uint64_t oldest = now_ms;
            for (const auto& [id, at] : s.untaken) oldest = std::min(oldest, at);
            // The oldest quiet of its sessions, and the most unanswered.
            const auto stalled = s.stall.stalled(now_ms, static_cast<std::uint32_t>(s.untaken.size()), oldest);
            if (stalled && s.rank == Rank::Working) {
                f.stalled_since_ms = std::min(f.stalled_since_ms.value_or(stalled->since_ms), stalled->since_ms);
                f.unconsumed = std::max(f.unconsumed, stalled->messages);
                f.stalled_held = f.stalled_held || stalled->held;
            }
            if (shown == nullptr || s.rank >= shown->rank) shown = &s;
        }
        if (shown == nullptr) f.offline = "never started";
        else read_session(f, *shown, now_ms);
        if (f.offline.empty()) {
            last_online_ms_[f.name] = now_ms;
            online_.insert(f.name);
        } else {
            online_.erase(f.name);
        }
        if (const auto seen = last_online_ms_.find(f.name); seen != last_online_ms_.end()) f.last_online_ms = seen->second;
        out.push_back(std::move(f));
    }
    return out;
}

}  // namespace nexus::app::engine
