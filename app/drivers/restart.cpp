// /restart: the restart of one AI, on the server (v1 #2018, rowan/restart-on-1903 @ ede2c0499: Drivers::restartAnswer,
// restartAsk, Supervisor::restart, restartCut, exited; Glenn, 2026-12-11: "Restart should restart. It takes priority." /
// "Just. Restart." / "you should probably implicitly /stop before you restart" / "both should clear everything";
// 2026-12-12: "restart is only meant to restart that AI that is driving the session", "blank slate").
//
// For every session of the AI (never another AI's):
//   1. the person's stop: blank_slate, the very call /stop makes (app/common/stop_rule.h), so whatever /stop clears a
//      restart clears too and the two cannot drift;
//   2. the old driver ends: at once with no turn open (its sub-agents with it); with a turn open, at that turn's end
//      after the stop, or at the driver's exit, or past the stop's deadline (10 s, v1 Timing::stop), the turn then cut
//      with the restart named. Never shown as a crash and owed no RETURNED: the person asked for it;
//   3. a fresh driver starts on the same vendor session (the context is the one thing kept). The person's restart lifts
//      a sign-in hold; another's keeps it. The AI is told at its next prompt what of its old driver's background work
//      ended (v1 endedWorkBlock), and nothing else.
// Nothing in it refuses or asks. The answer, in v1's words, says what it did; a failed start is said there.
#include "sessions.h"

#include <ctime>

namespace nexus::app::drivers {

namespace {

constexpr std::uint64_t kRestartStopDeadlineMs = 10'000;  // v1 main src/server/supervisor.h Timing::stop

std::string utc_of(std::uint64_t now_ms) {
    const std::time_t secs = static_cast<std::time_t>(now_ms / 1000);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &secs);
#else
    gmtime_r(&secs, &tm);
#endif
    char buf[64];
    const std::size_t n = std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return std::string(buf, n);
}

// How a driver ended, as nexus words it.
std::string exit_how(const ProcessExit& ex) {
    if (ex.signal) return "was ended by signal " + std::to_string(*ex.signal);
    if (ex.status) return "exited with status " + std::to_string(*ex.status);
    return "closed its output";
}

} // namespace

Status DriverSessionManager::restart_driver(const std::string& session_id, bool person, std::uint64_t now_ms,
                                            std::string* answer_out) {
    if (answer_out) answer_out->clear();
    const auto me = sessions_.find(session_id);
    if (me == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (now_ms != 0) last_now_ms_ = now_ms;
    const std::uint64_t now = last_now_ms_;
    const std::string name = me->second.snap.config.ai_name;

    // Every session of the AI (v1 liveSessionsOf), and what ran in them before the stop (v1 restartAnswer's busy/alive).
    std::vector<std::string> sids;
    bool busy = false;
    bool alive = false;
    for (const auto& [sid, rt] : sessions_) {
        if (rt.snap.config.ai_name != name) continue;
        sids.push_back(sid);
        busy = busy || rt.snap.open_turn != 0 || rt.snap.child_count != 0;
        alive = alive || (rt.snap.driver_alive && rt.proc != nullptr);
    }

    std::vector<std::string> failed;
    bool pending = false;
    for (const std::string& sid : sids) {
        Runtime& rt = sessions_.find(sid)->second;
        std::string why;
        // Only the person's own restart lifts a hold for a sign-in (v1 Supervisor::restart keepSignIn, re-8ef092a8).
        const bool keep_sign_in = !person && rt.snap.sign_in_held;
        if (keep_sign_in) {
            why = "its harness needs a sign-in, which only the person gives: ask them to sign in in " + name + "'s tab";
        } else if (rt.snap.sign_in_held) {
            rt.snap.sign_in_held = false;
            rt.snap.driver_down = false;
        }
        // 1. The person's stop, /stop's own code.
        (void)blank_slate(sid);
        // 2 and 3. A turn open waits for its end (restart_step at each poll); anything else ends and starts now.
        if (rt.snap.open_turn != 0 && rt.proc != nullptr && rt.snap.driver_alive) {
            rt.restart_pending = true;
            pending = true;
            rt.restart_requested_by_person = rt.restart_requested_by_person || person;
            if (!rt.restart_since_ms && now != 0) rt.restart_since_ms = now;
            (void)persist_session(rt.snap);
            continue;
        }
        rt.restart_requested_by_person = person;
        if (keep_sign_in) {
            restart_end_and_start(rt, sid, now, std::string(), nullptr);  // ends; the hold stops the start below
        } else {
            restart_end_and_start(rt, sid, now, std::string(), &why);
        }
        if (!why.empty()) failed.push_back((sids.size() > 1 ? "in session " + sid + ", " : std::string()) + why);
    }

    // The command can return before a replacement starts or completes its harness handshake.
    std::string line = "Restarting " + name + (sids.size() > 1 ? "'s " + std::to_string(sids.size()) + " drivers"
                                                                  : std::string("'s driver"));
    if (!failed.empty()) {
        line += busy ? ": what ran was stopped, but the start failed: " : ": the start failed: ";
        for (std::size_t i = 0; i < failed.size(); ++i) line += (i ? "; " : "") + failed[i];
        line += ".";
    } else {
        line += pending ? ": waiting for open turns to stop before starting replacements"
                        : alive ? ": it ends now and starts again" : ": it starts now";
        line += " on the drivers file and its launcher's files as they are now, resuming this conversation.";
        line += " As /stop does, this clears queued person prompts and self-wakes. Peer mail stays held.";
    }
    if (answer_out) *answer_out = scrub_text(line);
    return Status::ok();
}

Status DriverSessionManager::restart_step(Runtime& rt, const std::string& session_id, std::uint64_t now_ms,
                                          const ProcessExit& ex, bool eof) {
    if (!rt.restart_since_ms) rt.restart_since_ms = now_ms;
    std::string cut;
    if (ex.exited || eof) {
        if (rt.snap.open_turn != 0) cut = "This turn was ended by the restart: its driver " + exit_how(ex) + " before the turn's end.";
    } else if (rt.snap.open_turn != 0) {
        if (now_ms < *rt.restart_since_ms + kRestartStopDeadlineMs) return Status::ok();
        cut = "This turn was ended by the restart: its driver did not stop it within " +
              std::to_string(kRestartStopDeadlineMs / 1000) + " s.";
    }
    std::string why;
    restart_end_and_start(rt, session_id, now_ms, cut, &why);
    if (!why.empty()) {
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::Notice, 0,
            scrub_text("Restarting " + rt.snap.config.ai_name + "'s driver: the start failed: " + why + ".")});
        (void)persist_session(rt.snap);
    }
    return Status::ok();
}

void DriverSessionManager::restart_end_and_start(Runtime& rt, const std::string& session_id, std::uint64_t now_ms,
                                                 const std::string& cut_line, std::string* why_out) {
    const bool person = rt.restart_requested_by_person;
    if (person) rt.snap.sign_in_held = false;
    if (person) rt.go_on_owed = false;  // a blank slate: nothing goes on by itself
    if (person) rt.reach = {};
    rt.restart_pending = false;
    rt.restart_requested_by_person = false;
    rt.restart_since_ms.reset();
    if (!cut_line.empty()) {
        seal_growing_internal(rt, true);
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, scrub_text(cut_line)});
    }
    // What of the old driver's background work ends with it, told to the AI at its next prompt (v1 exited's lines,
    // endedWorkBlock), carried as v2 carries a notice owed (turn_prompt), confirmed at that turn's done.
    std::vector<std::string> ended;
    if (rt.proc != nullptr && rt.snap.child_count != 0) {
        const std::string fate = "nexus ended its driver at " + utc_of(now_ms) + "; outcome unknown";
        for (const auto& label : rt.snap.child_labels)
            ended.push_back("sub-agent or task \"" + label + "\" of your harness: " + fate);
        if (rt.snap.child_count > rt.snap.child_labels.size()) {
            const std::size_t unnamed = rt.snap.child_count - rt.snap.child_labels.size();
            ended.push_back(std::to_string(unnamed) +
                            (unnamed == 1 ? " unnamed sub-agent or task" : " unnamed sub-agents or tasks") +
                            " of your harness: " + fate);
        }
    }
    if (rt.proc) {
        (void)rt.proc->terminate(true);
        rt.proc.reset();
    }
    rt.started_key.clear();
    rt.closing_since_ms.reset();
    rt.closing_polls = 0;
    reset_dead_driver(rt);
    rt.snap.durable_live = false;
    rt.snap.driver_down = false;
    rt.snap.return_carried = false;
    rt.snap.owe_cut_instructions();
    if (!ended.empty()) {
        std::string text = "nexus: notice ended-work-" + std::to_string(rt.snap.next_turn) +
                           ", what became of your previous driver's background work. nexus started none of it again "
                           "for you, and reading this starts nothing; start again only what you still need, after "
                           "checking that it is not still running:";
        for (const auto& l : ended) text += "\n- " + l;
        rt.snap.last_return_notice = scrub_text(text);
        rt.snap.return_owed = 1;
        rt.snap.return_sent_count = 0;
    }
    if (rt.snap.sign_in_held) {
        // Another's restart keeps the hold (restart_driver said why): the driver stays down until the sign-in.
        rt.snap.driver_down = true;
        (void)persist_session(rt.snap);
        return;
    }
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
        if (why_out) *why_out = ps.message();
        return;
    }
    // Its login is with the server's renewer: the driver starts once that has answered (start_owed_driver).
    if (waits_for_login(rt, person)) {
        rt.start_owed = true;
        return;
    }
    Status ss = start_driver(session_id);
    if (ss.is_ok()) ss = drain_queue_internal(rt, now_ms);
    if (!ss.is_ok() && why_out) *why_out = ss.message();
}

} // namespace nexus::app::drivers
