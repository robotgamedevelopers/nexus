// The drivers' half of nexus_bus_status start and restart: an AI with fleet admin mends another AI's driver (v1.0.80
// Drivers::adminStart and adminRestart, src/server/drivers.cpp:2954-3134; Supervisor::adminStart, downWhy, supervisor.cpp:
// 973-1021). Who may ask, the bus's half and the tick that carries it out are the engine's (app/engine/admin_mend.cpp).
//
// A start mends a driver that is down: the hold after failed starts and the failure shown go, and what waits goes on. It
// never lifts a hold for a sign-in, and never sends an account at its limit anything.
//
// A restart is the person's stop (the very blank_slate /stop runs), then the driver ended with what it started. The stop
// ends with it, so that what waits, other AIs' messages, goes to a fresh driver on the same conversation; with nothing
// waiting none is started. An AI the person had stopped stays stopped. A hold for a sign-in stays too: /restart is the
// person's, and lifts it (restart.cpp); this is another AI's.
#include "sessions.h"

#include "credits.h"
#include "give_back.h"
#include "meter.h"

#include <algorithm>
#include <deque>
#include <iterator>
#include <string>
#include <vector>

namespace nexus::app::drivers {

namespace {

using Waits = SessionSnapshot::Limit::Waits;

// One line of at most 300 bytes, whole characters, without its last full stop.
std::string said(std::string line) {
    if (line.size() > 300) {
        std::size_t end = 300;
        while (end > 0 && (static_cast<unsigned char>(line[end]) & 0xC0) == 0x80) --end;
        line.resize(end);
    }
    for (char& c : line) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    while (!line.empty() && (line.back() == '.' || line.back() == ' ')) line.pop_back();
    return line;
}

std::size_t of_the_persons(const SessionSnapshot& s) {
    return static_cast<std::size_t>(
        std::count_if(s.queue.begin(), s.queue.end(), [](const auto& q) { return !q.is_peer && !q.is_wake; }));
}

}  // namespace

std::string DriverSessionManager::down_why(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return {};
    const Runtime& rt = it->second;
    const SessionSnapshot& s = rt.snap;
    if (s.open_turn != 0 || s.child_count != 0) return {};
    if (held_for_sign_in(session_id)) {
        return (s.config.account.empty() ? std::string("its harness") : "its account " + s.config.account) +
               " needs a sign-in, which only the person can give";
    }
    if (s.limit.waits != Waits::No) return "it waits for the person's choice after a limit";
    if (s.starts_held) {
        return "nexus stopped starting its driver after " + std::to_string(s.failed_starts) + " failed starts; the last: " +
               said(s.last_error_message);
    }
    if (rt.start_refused && !rt.proc) return "its driver could not start: " + said(s.last_error_message);
    if (!s.last_turn_errored && !s.turn_errored) return {};  // at rest: with no driver, its next prompt starts one
    const std::string why = said(s.last_error_message);
    return (s.driver_down || !rt.proc ? "its driver failed" : "its last turn ended in an error") + (why.empty() ? "" : ": " + why);
}

std::string DriverSessionManager::admin_start_says(const std::string& session_id, bool& starts) const {
    starts = false;
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return {};
    const SessionSnapshot& s = it->second.snap;
    const std::string& name = s.config.ai_name;
    const std::string whose = s.config.account.empty() ? name + "'s harness" : name + "'s account " + s.config.account;
    const std::string why = down_why(session_id);
    if (!why.empty() && held_for_sign_in(session_id)) {
        return whose + " needs a sign-in, which only the person can give: ask them to open " + name + "'s tab and press Enter "
               "on the sign-in card. nexus started nothing and asked for no login.";
    }
    if (s.credits.out() && s.open_turn == 0) {
        return name + " is out of credits" +
               (s.credits.reset_at() != 0 ? ", back at " + utc_of(s.credits.reset_at() * 1000) : std::string()) +
               ", not down: nothing to start, and nexus sends nothing to its account before then";
    }
    if (why.empty()) {
        const SessionActivity shown = session_activity(session_id, last_now_ms_);
        const bool busy = shown == SessionActivity::Working || shown == SessionActivity::Busy;
        return name + " is not down (" + (busy ? "busy" : "idle") + "): nothing to start. Its next prompt or message starts "
               "its driver when it has none";
    }
    if (all_starts_held_) {
        return name + " is down: " + why + ". A start does not mend that: no AI starts until the person has said that this "
               "server, brought over from nexus v1, may go on.";
    }
    const std::string zero = zero_quota_window(s.config.harness, s.config.account_has_fallback,
                                               s.meter ? s.meter->quota : std::vector<MeterQuota>{}, s.config.model);
    if (!zero.empty()) {
        return whose + " has 0% credits left (" + zero + "), so " + name +
               " was not started: switch its account or wait for its credits to reset.";
    }
    if (s.limit.waits != Waits::No) {
        return name + " is down: " + why + ". A start does not mend that: the person chooses a model or an account in " + name +
               "'s tab.";
    }
    starts = true;
    const bool goes = !s.queue.empty() && !s.stopped_by_person && !s.await_person;
    return name + " was down (" + why + "). nexus lifted the hold and cleared the failure: " +
           (goes ? "its driver starts now for what waits." : "it shows idle, and its next prompt or message starts its driver.") +
           " It is told who started it and why it was down.";
}

Status DriverSessionManager::start_by_admin(const std::string& session_id, const std::string& by, std::uint64_t now_ms) {
    bool starts = false;
    (void)admin_start_says(session_id, starts);  // asked before this tick: what was so then may be over
    if (!starts) return Status::ok();
    Runtime& rt = sessions_.find(session_id)->second;
    SessionSnapshot& s = rt.snap;
    const std::string told = "[nexus: " + by + " asked nexus to start your driver again. It was down: " + down_why(session_id) +
                             ".]\n\n";
    s.note_owed += scrub_text(told);
    s.starts_held = false;
    s.failed_starts = 0;
    s.driver_down = false;
    s.turn_errored = s.last_turn_errored = false;
    s.last_error_code.clear();
    s.last_error_message.clear();
    rt.start_refused = rt.start_failed = false;
    if (Status ps = persist_session(s); !ps.is_ok()) return ps;
    // What waits goes on, by the polls when no driver is up. A recovery owed runs at its time.
    if (!rt.proc) {
        start_what_waits(rt);
        return Status::ok();
    }
    return drain_queue_internal(rt, now_ms);
}

std::string DriverSessionManager::admin_restart_ends(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return {};
    const Runtime& rt = it->second;
    const SessionSnapshot& s = rt.snap;
    std::string what;
    const auto add = [&what](const std::string& part) { what += (what.empty() ? "" : "; ") + part; };
    if (!rt.proc) {
        add("no driver runs");
    } else {
        add(s.open_turn != 0 ? "turn " + std::to_string(s.open_turn) + " stopped" : std::string("no turn open"));
        if (s.child_count != 0) {
            std::string labels;
            for (const std::string& l : s.child_labels) {
                if (!l.empty()) labels += (labels.empty() ? "" : ", ") + l;
            }
            add(std::to_string(s.child_count) + " child agent(s) stopped" + (labels.empty() ? "" : " (" + labels + ")"));
        }
        if (s.open_turn == 0 && rt.adapter && rt.adapter->own_turn_running()) add("its harness's own turn stopped");
        add("its driver (pid " + std::to_string(rt.proc->pid()) + ") and every background program it started ended, each "
            "program named in the notice of ended work");
    }
    const std::size_t dropped = of_the_persons(s);
    const auto kept = std::count_if(s.queue.begin(), s.queue.end(), [](const auto& q) { return q.is_peer && !q.timer_only; });
    if (dropped != 0) add(std::to_string(dropped) + " queued prompt(s) of the person's dropped");
    if (kept != 0) add(std::to_string(kept) + " message(s) from other AIs kept for its fresh driver");
    return what;
}

Status DriverSessionManager::restart_by_admin(const std::string& ai_name, const std::string& told, bool stays_stopped,
                                              std::uint64_t now_ms) {
    if (now_ms != 0) last_now_ms_ = now_ms;
    Status first = Status::ok();
    for (auto& [sid, rt] : sessions_) {
        if (rt.snap.config.ai_name != ai_name || rt.snap.closed || !session_is_live(sid)) continue;
        const bool ran = rt.proc != nullptr;
        // The first line of its notice of ended work, before each program that ends with the driver.
        if (ran) rt.snap.ended.note({scrub_text(told)}, rt.snap.next_turn);
        // Another AI's message written into the turn that its harness has not taken in is the fresh driver's (v1: a stalled
        // turn's held messages are given again). A stop alone would leave it to the turn it ends.
        std::deque<SessionSnapshot::QueuedPrompt> untaken;
        for (const auto& steer : rt.snap.open_turn != 0 ? rt.snap.peer_steers_sent : std::vector<SessionSnapshot::PendingSteer>{}) {
            const auto& flight = rt.snap.in_flight_steers;
            if (std::find(flight.begin(), flight.end(), steer.steer_id) == flight.end()) continue;
            untaken.push_back({steer.text, true, false, false, shown_already(steer)});
            untaken.back().give = steer.give;
        }
        const std::string cut = ran && rt.snap.open_turn != 0
            ? "This turn was ended by the restart: its driver was ended with its child agents before the turn's end."
            : "";
        Status done = blank_slate_internal(sid, nullptr, /*restarting=*/true);
        // blank_slate ends a driver that would not take its stop line, and says so in the session.
        end_driver_by_person(rt, last_now_ms_, rt.proc == nullptr ? "" : cut);
        if (Status as = apply_next_account(rt, last_now_ms_); !as.is_ok() && done.is_ok()) done = as;
        SessionSnapshot& s = rt.snap;
        s.queue.insert(s.queue.begin(), std::make_move_iterator(untaken.begin()), std::make_move_iterator(untaken.end()));
        // Not recorded as stopped, the AI is left as the memory has it, stopped: no turn opens on a guess.
        s.stopped_by_person = stays_stopped || !done.is_ok();
        s.await_person = false;
        rt.go_on_owed = false;
        rt.reach = {};
        s.driver_down = false;
        s.failed_starts = 0;
        s.starts_held = false;
        s.turn_errored = s.last_turn_errored = false;
        s.last_error_code.clear();
        s.last_error_message.clear();
        rt.start_refused = rt.start_failed = false;
        rt.start_owed = false;
        if (Status ps = persist_session(s); !ps.is_ok() && done.is_ok()) done = ps;
        if (!done.is_ok()) {
            s.stopped_by_person = true;
            if (first.is_ok()) first = done;
            continue;
        }
        if (stays_stopped) continue;
        // The next poll says that the old driver is gone; the one after it is gone starts the fresh one, when anything waits.
        start_what_waits(rt);
        rt.polled_since_open = false;
    }
    return first;
}

}  // namespace nexus::app::drivers
