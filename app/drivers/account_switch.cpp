// A session goes to another of its AI's accounts, as the person chose: v1.0.80's Hub::set (src/sync/hub.cpp:3075-3205) and
// Supervisor::setAccount and accountSwitched (src/server/supervisor.cpp:648-691). Which settings it has there, its home
// above all, is the engine's to say (app/engine/sign_in_engine.cpp switch_session_account).
#include "sessions.h"

#include <utility>

namespace nexus::app::drivers {

Status DriverSessionManager::switch_account(const SessionConfig& to, const std::string& text, std::size_t email_end,
                                            std::uint64_t now_ms) {
    const auto it = sessions_.find(to.session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + to.session_id);
    if (to.account.empty() || email_end > text.size()) return Status::refused("no account to switch to");
    if (now_ms > 0) last_now_ms_ = now_ms;
    Runtime& rt = it->second;
    const bool stays = to.account == rt.snap.config.account;
    if (stays || rt.snap.open_turn != 0 || rt.closing_since_ms || rt.codex_boot_reaping) {
        std::string was = std::exchange(rt.snap.next_account, stays ? std::string() : to.account);
        if (was == rt.snap.next_account) return Status::ok();
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) rt.snap.next_account = std::move(was);
        return ps;
    }
    if (rt.proc) {
        // Never two on one home: the next one is another account's, and waits for this one's end all the same.
        park_stopped_driver(rt, last_now_ms_, /*graceful=*/true);
        rt.started_key.clear();
        reset_dead_driver(rt);
        rt.snap.return_carried = false;
        rt.snap.owe_cut_instructions();
    }
    end_start_wait(rt);
    const SessionSnapshot before = rt.snap;  // a failed commit changes nothing but that the driver has ended
    rt.snap.next_account.clear();
    if (!text.empty()) rt.snap.transcript.push_back(account_switch_item(text, email_end));
    // Nothing waits, so the AI is told to go on, once, as the server's own word (Glenn, 2026-12-04).
    if (rt.snap.queue.empty() && rt.snap.next_turn > 1 && !rt.snap.stopped_by_person && !rt.snap.await_person) {
        rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::string(kSwitchedGoOn), false, /*is_wake=*/true});
    }
    Status moved = create_or_update_session(to);
    if (!moved.is_ok()) {
        rt.snap = before;
        rt.adapter = std::make_unique<HarnessAdapter>(before.config.harness);
        configure_adapter_context(rt);
        start_what_waits(rt);
        return moved;
    }
    start_what_waits(rt);
    return Status::ok();
}

std::vector<std::string> DriverSessionManager::accounts_to_switch() const {
    std::vector<std::string> out;
    for (const auto& [id, rt] : sessions_) {
        if (!rt.snap.next_account.empty() && rt.snap.open_turn == 0 && !rt.closing_since_ms && !rt.codex_boot_reaping) out.push_back(id);
    }
    return out;
}

Status DriverSessionManager::drop_account_switch(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    std::string was = std::exchange(rt.snap.next_account, {});
    if (was.empty()) return Status::ok();
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        rt.snap.next_account = std::move(was);
        return ps;
    }
    if (!rt.proc) start_what_waits(rt);
    return drain_queue_internal(rt, last_now_ms_);
}

} // namespace nexus::app::drivers
