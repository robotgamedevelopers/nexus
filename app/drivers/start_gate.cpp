// Where a driver's start waits for what it needs, and the only place it does.
//
// v1's launcher did both while the driver's process was already there: it read the AI's definition from nova-config
// (policy/nexus_policy.py ai-driver, ai_identity.py resolve) and the driver checked its login, and either could refuse the
// start. In v2 both are answered off the engine's loop, so a start may have to wait for them with no driver:
//
//   start_driver -> pass_start_gate: 1. the AI's committed definition (set_definition_required)
//                                    2. its account's login            (set_login_gate; and sign_in.cpp, for a provider
//                                       that cannot be reached)
//                                    then the launch
//
//   A need that is not there yet: start_driver returns ok with no driver, and waits_to_start says so. Prompts wait in the
//     session's queue meanwhile, and another AI's message stays the bus's (driver_not_ready).
//   What was waited for has come (definition_landed, login_answered, login_reached): start_arrived, which starts again from the first
//     need. A definition that landed is good for the one start it was read for, however long that waits for its login.
//   Refused, at any need: refuse_start. The queue is kept and the reason is said once. A start that belongs to a /restart
//     fails that restart instead (fail_pending_restart), which says it.
//
// A start that is not ok is one of two things, and start_was_refused is the only place that says which:
//   Refused: something it needs is missing (a login, the definition, a wall or an admin rule that says no). It is no
//     failure and counts no try. It waits until that changes (clear_account_sign_in_hold, definition_landed), or for the
//     next prompt; another AI's message waits in the bus for new mail (bus_wake_sink.cpp).
//   Failed: its process did not come up, or died before its first turn, or something could not be asked for or read (the
//     definition, while its registry does not answer). It is tried again by itself while work waits,
//     kMaxFailedStarts times in a row (v1 supervisor.cpp:1893-1929) with the recovery's waits (recovery.h), then held and
//     said. Model: app/drivers/models/AppOwedWork.tla (RefusedNeverCounts, FailedIsTried).
//   The person's stop, /clear, another /restart: end_start_wait. An answer that comes after it starts nothing.
//
// The old driver of a /restart goes first (start_after_old_driver, restart.cpp): the gate is asked once it has gone.
// The models: app/bus/models/AppRestart.tla (a start of a restart, a prompt or a message that waits; Needs) and
// app/engine/models/StartDefinition.tla (one session and the definition's read).
#include "sessions.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

Status DriverSessionManager::pass_start_gate(Runtime& rt, bool& ready) {
    ready = false;
    rt.login_wait = false;
    // The driver of the account it left may still store a login it renewed, and that account may be this one again: no start
    // while it ends, whoever asks. The poll goes on from here once it has gone (start_after_old_driver).
    rt.old_driver_wait = account_driver_ends(rt);
    if (rt.old_driver_wait) return Status::ok();
    if (needs_definition(rt) && rt.definition != DefinitionWait::Fresh) {
        if (rt.definition == DefinitionWait::None) rt.definition = DefinitionWait::Wanted;
        return Status::ok();
    }
    if (network_cut(rt)) {  // its provider cannot be reached: login_reached goes on from there (sign_in.cpp)
        rt.login_wait = true;
        return Status::ok();
    }
    if (login_gate_ && rt.snap.config.harness != Harness::Mock) {
        std::string why;
        switch (login_gate_(rt.snap.config, why)) {
            case StartAnswer::Ready: break;
            case StartAnswer::Waits: rt.login_wait = true; return Status::ok();
            case StartAnswer::Refused:
                end_start_wait(rt);
                return Status::refused(why.empty() ? std::string("its login was refused") : std::move(why));
        }
    }
    end_start_wait(rt);
    ready = true;
    return Status::ok();
}

Status DriverSessionManager::start_arrived(Runtime& rt, std::uint64_t now_ms) {
    if (closed_meanwhile(rt)) return Status::ok();
    const std::string session_id = rt.snap.config.session_id;
    const std::uint32_t failed_before = rt.snap.failed_starts;
    Status ss = start_fresh_driver(rt, session_id, now_ms);
    if (!ss.is_ok()) {
        // One that failed inside the start, after its process was there, has counted itself.
        if (rt.snap.failed_starts != failed_before && !rt.restart) return ss;
        return end_waited_start(rt, ss);
    }
    if (waits_to_start(rt)) return Status::ok();
    return drain_queue_internal(rt, now_ms);
}

bool DriverSessionManager::start_was_refused(const Runtime& rt, const Status& why) {
    // A login found missing as the harness booted has set its hold (sign_in.cpp): it is that hold, no failure.
    return why.code() == Status::Code::Refused || rt.snap.sign_in_held;
}

void DriverSessionManager::retry_failed_start(Runtime& rt) const {
    if (faults_.strand_failed_start) return;
    // A harness that opens its session first is tried again after the recovery's wait, as after a boot that failed later
    // (fail_codex_boot); any other at the next poll.
    if (rt.recovery.owed && boots_before_prompt(rt.snap.config.harness)) rt.work_owed = false;
    else start_what_waits(rt);
}

Status DriverSessionManager::end_waited_start(Runtime& rt, const Status& why) {
    if (rt.restart || start_was_refused(rt, why) || store_.failed()) return refuse_start(rt, why);
    if (closed_meanwhile(rt)) return Status::ok();
    end_start_wait(rt);
    rt.start_failed = true;
    start_did_fail(rt, why);
    return why;
}

Status DriverSessionManager::refuse_start(Runtime& rt, const Status& why) {
    if (closed_meanwhile(rt)) return Status::ok();
    end_start_wait(rt);
    hold_if_no_login(rt, why);
    rt.snap.driver_down = true;
    rt.work_owed = false;  // not tried again by the polls (restart.cpp start_owed_work)
    if (rt.restart) {
        fail_pending_restart(rt.snap.config.ai_name, why.message());
        return why;
    }
    // As a start refused at once (keep_refused_prompt): the person's prompt it was for waits in the queue, and the
    // conversation says why.
    rt.start_refused = true;
    rt.start_failed = false;
    Status ps = say_refused_wait(rt, why);
    return ps.is_ok() ? why : ps;
}

void DriverSessionManager::hold_if_no_login(Runtime& rt, const Status& why) {
    if (rt.snap.open_turn != 0 || why.message().rfind("no-credential: ", 0) != 0) return;
    hold_for_sign_in(rt, 0, last_now_ms_);
}

Status DriverSessionManager::say_refused_wait(Runtime& rt, const Status& why) {
    if (std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(), [](const auto& q) { return !q.is_peer && !q.is_wake; })) {
        say_start_refused(rt, why);
    } else if (rt.snap.last_error_message != scrub_text(why.message())) {  // else the start recorded itself (Codex's boot)
        rt.snap.last_turn_errored = true;
        rt.snap.last_error_code = "driver_start";
        rt.snap.last_error_message = scrub_text(why.message());
    }
    return persist_session(rt.snap);
}

bool DriverSessionManager::closed_meanwhile(Runtime& rt) {
    if (session_is_live(rt.snap.config.session_id)) return false;
    end_start_wait(rt);
    rt.start_owed = false;
    rt.restart.reset();  // it has no part in its AI's restart
    return true;
}

bool DriverSessionManager::starts_before_prompt(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return false;
    const Runtime& rt = it->second;
    return boots_before_prompt(rt.snap.config.harness) || needs_definition(rt) ||
           (login_gate_ && rt.snap.config.harness != Harness::Mock);
}

bool DriverSessionManager::starts_again_first(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return false;
    const Runtime& rt = it->second;
    if (!rt.proc || !rt.snap.driver_alive || rt.snap.open_turn != 0 || rt.closing_since_ms ||
        rt.codex_boot != Runtime::CodexBoot::Ready) {
        return false;
    }
    return launch_key(rt.snap.config) != rt.started_key || start_refused(rt.snap.config) || owes_unread_definition(rt) ||
           login_wants_new_driver(rt) ||
           (setting_needs_new_driver(rt) && rt.snap.child_count == 0 && !rt.adapter->settings_restart_waits(last_now_ms_));
}

bool DriverSessionManager::start_is_refused(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it != sessions_.end() && it->second.start_refused && !it->second.proc;
}

bool DriverSessionManager::start_waits(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it != sessions_.end() && waits_to_start(it->second);
}

// ---- 1. The AI's committed definition ----

bool DriverSessionManager::needs_definition(const Runtime& rt) const {
    return definition_required_ && rt.snap.config.harness != Harness::Mock && definition_required_(rt.snap.config.ai_name);
}

bool DriverSessionManager::owes_unread_definition(const Runtime& rt) const {
    return rt.snap.instructions_owed && rt.startup_context.empty() && rt.snap.open_turn == 0 && needs_definition(rt);
}

DriverSessionManager::DefinitionWait DriverSessionManager::definition_wait(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it == sessions_.end() ? DefinitionWait::None : it->second.definition;
}

std::vector<std::string> DriverSessionManager::take_wanted_definitions() {
    std::vector<std::string> out;
    for (auto& [id, rt] : sessions_) {
        if (rt.definition != DefinitionWait::Wanted) continue;
        rt.definition = DefinitionWait::Loading;
        out.push_back(id);
    }
    return out;
}

Status DriverSessionManager::definition_landed(const std::string& session_id, const Status& read,
                                               const CommittedInstructionsResult& result, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    // A stop, a restart or a reset since: this answer is for a start nobody waits on.
    if (rt.definition != DefinitionWait::Loading) return Status::ok();
    if (!read.is_ok()) return end_waited_start(rt, read);
    if (Status as = apply_committed_instructions(session_id, result); !as.is_ok()) return end_waited_start(rt, as);
    rt.definition = DefinitionWait::Fresh;
    return start_arrived(rt, now_ms);
}

// ---- 2. Its account's login ----

Status DriverSessionManager::login_answered(const std::string& account, std::uint64_t now_ms) {
    std::vector<std::string> waiting;
    for (const auto& [id, rt] : sessions_) {
        if (rt.login_wait && rt.snap.config.account == account) waiting.push_back(id);
    }
    Status first = Status::ok();
    for (const std::string& id : waiting) {
        const auto it = sessions_.find(id);
        if (it == sessions_.end() || !it->second.login_wait) continue;  // another one's refusal ended its wait
        Status ss = start_arrived(it->second, now_ms);
        if (!ss.is_ok() && first.is_ok()) first = std::move(ss);
    }
    return first;
}

}  // namespace nexus::app::drivers
