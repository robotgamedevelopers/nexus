// A session on another account (v1.0.80 src/sync/hub.cpp Hub::set, src/server/supervisor.cpp setAccount, retire and
// accountSwitched, src/server/drivers.cpp summaryOf), one set aside when it is closed or loaded (Hub::loadSession), and one
// compacted (Hub::applyMessage, src/server/supervisor.cpp resetContext).
// The model of the account is models/AppSessionAccount.tla, bound by tests/session_account_walk.cpp.
//
//   - A running turn is never cut for a change of account, and what it says of its account's credits is said of the
//     account it runs on: the choice waits (SessionSnapshot::next_account, stored) until no turn is open and no child
//     agent runs, then the driver is ended and the next starts on the chosen account. A limit ends the wait for a child
//     agent: on an account that is out, neither it nor the session can go on.
//   - Limits, a sign-in hold and the red they left were the old account's, and go with it.
//   - A harness's conversation is the account's that began it (v1 supervisor.cpp:2183-2209): on another account the harness
//     starts afresh, and its first prompt is preceded by the conversation's newest entries. Logged, and shown nowhere.
//     Another harness starts on its own default model and effort besides.
#include "sessions.h"

#include "json.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {
namespace {

using Item = SessionSnapshot::TranscriptItem;

constexpr std::size_t kSummaryBytes = 16 * 1024;    // v1 src/server/drivers.cpp

// The last `bytes` of `text`, from a character's start.
std::string tail_of(const std::string& text, std::size_t bytes) {
    if (text.size() <= bytes) return text;
    std::size_t from = text.size() - bytes;
    while (from < text.size() && (static_cast<unsigned char>(text[from]) & 0xC0) == 0x80) ++from;
    return text.substr(from);
}

// Every line after the first indented, whatever breaks the line, so that no text said can pass for a line of the
// summary's own (v1 src/sync/bus_envelope.cpp summaryLines).
std::string summary_lines(std::string_view text) {
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    const auto at = [&text](std::size_t i) { return i < text.size() ? static_cast<unsigned char>(text[i]) : 0u; };
    while (!text.empty()) {
        std::size_t n = 0;
        if (at(0) == '\r') n = at(1) == '\n' ? 2 : 1;
        else if (at(0) == '\n' || at(0) == '\v' || at(0) == '\f') n = 1;
        else if (at(0) == 0xc2 && at(1) == 0x85) n = 2;
        else if (at(0) == 0xe2 && at(1) == 0x80 && (at(2) == 0xa8 || at(2) == 0xa9)) n = 3;
        if (n != 0) {
            out += "\n  ";
            text.remove_prefix(n);
        } else {
            out.push_back(text.front());
            text.remove_prefix(1);
        }
    }
    return out;
}

// The conversation's newest entries, oldest first, within kSummaryBytes; empty for one with nothing said in it.
std::string summary_of(const SessionSnapshot& snap) {
    const bool any = std::any_of(snap.transcript.begin(), snap.transcript.end(),
                                 [](const Item& i) { return i.kind != Item::Kind::Notice; });
    if (!any) return {};
    std::vector<std::string> parts;
    std::size_t left = kSummaryBytes;
    for (auto it = snap.transcript.rbegin(); it != snap.transcript.rend(); ++it) {
        // By its kind first: a tool's line, or another AI's message taken into the person's turn, is not the person's word.
        const std::string who = it->kind == Item::Kind::AiText   ? "You: "
                                : it->kind == Item::Kind::Notice ? "nexus: "
                                : it->kind == Item::Kind::Tool   ? "Tool activity: "
                                : it->kind == Item::Kind::Bus    ? "Message bus: "
                                : it->peer                       ? "Message bus: "
                                                                 : "The person: ";
        if (left <= who.size() + 1) break;
        parts.push_back(who + tail_of(summary_lines(it->text), left - who.size() - 1) + "\n");
        left -= parts.back().size();
    }
    std::string text = "[nexus: this conversation with " + snap.config.ai_name +
                       " continues in a fresh harness session. Its newest entries so far, oldest first:]\n";
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) text += *it;
    return text + "[nexus: the prompt follows.]\n\n";
}

// The one place that says a summary is owed, before the harness's next prompt.
void owe_summary(SessionSnapshot& snap, const std::string& heading = {}) {
    snap.summary_text = summary_of(snap);
    snap.summary_owed = !snap.summary_text.empty();
    if (snap.summary_owed) snap.summary_text = heading + snap.summary_text;
}

// The one place that puts a session on another account: what held it on the old one, a sign-in, a limit, a driver that was
// down or would not start, was that account's and goes with it.
void account_is_now(SessionSnapshot& snap, const SessionSnapshot::NextAccount& next) {
    const bool was_out = snap.credits.out();
    snap.config.account = next.account;
    snap.config.account_has_fallback = false;
    snap.config.harness = next.harness;
    snap.config.binary = next.binary;
    snap.config.account_home = next.account_home;
    snap.config.limited = next.limited;
    snap.config.api_billed = next.api_billed;
    snap.credits.account_changed();
    snap.sign_in_held = false;
    snap.driver_down = false;
    if (!was_out) return;
    snap.turn_errored = false;
    snap.last_turn_errored = false;
    snap.last_error_code.clear();
    snap.last_error_message.clear();
    snap.wake_pending = false;
    snap.starts_held = false;       // v1 Supervisor::setAccount: held_ and failed_
    snap.failed_starts = 0;
}

} // namespace

Status DriverSessionManager::set_account(const std::string& session_id, AccountChange change, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (change.next.account.empty()) return Status::refused("a session's account needs a name");
    const auto& cfg = rt.snap.config;
    if (rt.snap.shown_account() == change.next.account) return Status::ok();
    // A choice carried out and cut short before that was recorded comes again: "the next account" is not one further.
    if (!change.request.empty() && change.request == rt.snap.account_request) return Status::ok();

    const auto was = rt.snap.next_account;
    const auto was_request = std::exchange(rt.snap.account_request, change.request);
    const auto entries = rt.snap.transcript.size();
    // Back to the account the driver runs on before the change was made: nothing changes for it.
    if (change.next.account == cfg.account) {
        rt.snap.next_account.reset();
    } else {
        rt.snap.next_account = std::move(change.next);
    }
    if (!change.notice.empty()) append_items_internal(rt, {account_switch_item(rt, change.notice, change.email_end)});
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
        rt.snap.next_account = was;
        rt.snap.account_request = was_request;
        rt.snap.transcript.resize(entries);
        return ps;
    }
    // Idle, with nothing waiting: the person's switch asks the AI to go on (Glenn, 2026-12-04). A session that never
    // had a turn has nothing to go on with, and a stopped or restarted AI waits for the person's prompt.
    const bool go_on = rt.snap.open_turn == 0 && rt.snap.next_turn > 1 && rt.snap.queue.empty() &&
                       !rt.snap.stopped_by_person && !rt.snap.await_person && !change.go_on.empty();
    const std::string before = cfg.account;
    if (Status as = apply_next_account(rt, now_ms); !as.is_ok()) return as;
    if (go_on && cfg.account != before && !rt.snap.driver_down) {
        rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::move(change.go_on), false, true});
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
            rt.snap.queue.pop_back();
            return ps;
        }
    }
    return change.at_open ? Status::ok() : drain_queue_internal(rt, now_ms);
}

// What a session on another account leaves behind, and what it finds: both ways to change the account go through these two,
// the person's (apply_next_account) and the settings' (create_or_update_session). Before config.account changes, and after.
void DriverSessionManager::leave_account(Runtime& rt) {
    // A switch of account takes the out away: the credits that ran out were the old account's. A start held for
    // them lifts (not a sign-in hold), and the limit's own "go on" goes no more: nothing is sent from here (v1
    // Supervisor::setAccount, supervisor.cpp:660-676).
    if (rt.snap.credits.out()) {
        if (!rt.snap.sign_in_held) rt.snap.driver_down = false;
        rt.snap.wake_pending = false;
    }
    const std::string& error = rt.snap.last_error_code;
    const bool no_start = error == "driver_start" || error == "no_credential" || error == "start_failed";
    if (error == "usage-limit" || no_start) {  // the old account's, and over with it
        // A start refused on the old account is tried on the new one, for what waits.
        if (no_start && !rt.snap.sign_in_held && !rt.proc) {
            rt.snap.driver_down = false;
            rt.snap.starts_held = false;
            rt.snap.failed_starts = 0;
        }
        rt.snap.last_turn_errored = false;
        rt.snap.last_error_code.clear();
        rt.snap.last_error_message.clear();
    }
    rt.snap.credits.account_changed();
    // What waited for the old account's login asks for the new one's, at the next poll.
    rt.reach = {};
    rt.go_on_owed = false;
    if (std::exchange(rt.login_wait, false)) {
        rt.start_owed = true;
        rt.start_owed_since_ms.reset();
    }
}

void DriverSessionManager::arrive_at_account(Runtime& rt) {
    // Whether an account may run past its limit is the account's, and the new one has said nothing yet. What the
    // credits book knows of it holds at once.
    rt.snap.config.account_has_fallback = false;
    if (rt.snap.meter) rt.snap.meter->quota.clear();
    if (last_now_ms_ > 0) {
        (void)apply_credits_book_if_idle(rt.snap, last_now_ms_);
        // Out until a time ahead: what waits goes at that reset, or behind the person's next prompt (v1
        // supervisor.cpp:205-220).
        if (rt.snap.credits.held_out(last_now_ms_) && !rt.proc) rt.snap.driver_down = true;
    }
}

Status DriverSessionManager::apply_next_account(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.snap.next_account || rt.snap.open_turn != 0 || rt.closing_since_ms || rt.restart || rt.start_owed ||
        rt.codex_boot_reaping) {
        return Status::ok();
    }
    if (rt.proc && rt.snap.driver_alive && rt.snap.child_count != 0) {
        // Out of credits, unless the account pays for more by itself: then nothing on it can go on.
        const bool out = rt.snap.credits.out() &&
                         !account_has_fallback_credits(rt.snap.config.harness, rt.snap.config.account_has_fallback);
        if (!out) return Status::ok();
    }
    if (rt.proc) {
        const bool agents = rt.snap.child_count != 0;
        stop_for_wall_change(rt);
        if (agents) rt.snap.last_return_notice = "RETURNED: your driver was ended with its child agents: their account was out, "
                                                 "and the person switched to another.";
        release_runtime_seat_mcp(rt);
    }
    ++rt.driver_number;     // what is left of the old driver's output is not the next one's
    end_start_wait(rt);     // a start that waited did so for the old account's login, or the old harness's definition
    auto& snap = rt.snap;
    const SessionSnapshot::NextAccount next = std::move(*snap.next_account);
    snap.next_account.reset();
    if (snap.config.harness == next.harness && !snap.vendor_session_id.empty()) {
        if (!snap.summary_owed) owe_summary(snap);
        snap.vendor_session_id.clear();
        snap.meter.reset();
        if (snap.goal_next_ms == 0) snap.goal.clear();      // the harness held it, in the conversation that ends
        snap.goal_clear_owed = false;
        log_line("nexus drivers[" + snap.config.session_id + "]: the harness session belongs to a different account: it starts "
                 "afresh, given a summary with the next prompt");
    }
    if (snap.config.harness != next.harness) {
        // One switched again before its first turn has said nothing there: the summary owed is still the whole of it.
        if (!snap.summary_owed) owe_summary(snap);
        snap.vendor_session_id.clear();
        snap.config.model = next.model;
        snap.config.effort = next.effort;
        snap.meter.reset();
        // One the old harness held is gone; one nexus keeps goes on where the new harness has none of its own.
        if (snap.goal_next_ms == 0 || harness_holds_goals(next.harness)) {
            snap.goal.clear();
            snap.goal_next_ms = 0;
        }
        snap.goal_clear_owed = false;
        // A command that waited was for the old harness. A goal set goes on as one nexus keeps, due at once.
        if (!harness_holds_goals(next.harness)) {
            std::deque<SessionSnapshot::QueuedPrompt> kept;
            for (auto& p : snap.queue) {
                if (!p.command) {
                    kept.push_back(std::move(p));
                } else if (p.text == kGoalClear) {
                    snap.goal.clear();
                    snap.goal_next_ms = 0;
                } else {
                    snap.goal = p.text.substr(std::string_view("/goal ").size());
                    snap.goal_next_ms = std::max<std::uint64_t>(now_ms, 1);
                }
            }
            snap.queue = std::move(kept);
        }
    }
    account_is_now(snap, next);     // first: it asks whether the old account was out
    leave_account(rt);
    rt.start_owed = false;          // the caller drains the queue on the new account
    last_now_ms_ = std::max(last_now_ms_, now_ms);
    arrive_at_account(rt);
    rt.settings = {};
    rt.adapter = std::make_unique<HarnessAdapter>(snap.config.harness);
    configure_adapter_context(rt);
    if (!snap.config.binary.empty()) updater_.use(std::string(harness_name(snap.config.harness)), snap.config.binary);
    log_line("nexus drivers[" + snap.config.session_id + "]: account: " + snap.config.account);
    return persist_session(snap);
}

Status DriverSessionManager::compact_session(const std::string& session_id, std::uint64_t now_ms, Compacted& what) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    what = Compacted::AtWork;
    if (rt.snap.open_turn != 0 || !rt.snap.queue.empty() || !rt.snap.pending_steers.empty()) return Status::ok();
    what = Compacted::Starting;     // a /restart, whose fresh driver is still to be seen ready
    if (rt.restart || rt.start_owed || rt.codex_boot_reaping) return Status::ok();

    // Stored before the old driver is ended, as clear_session_context: a failed write leaves it all as it was.
    SessionSnapshot next = rt.snap;
    if (next.child_count != 0) {
        if (next.return_owed == 0) next.return_owed = 1;
        next.last_return_notice =
            "RETURNED: your driver was ended with its child agents: the person compacted this conversation.";
    }
    next.return_carried = false;
    next.owe_cut_instructions();
    next.child_count = 0;
    next.child_labels.clear();
    next.child_models.clear();
    next.child_efforts.clear();
    next.driver_alive = false;
    // As clear_session_context: what is owed of ended work goes with it, and so does the mark of the driver about to end.
    if (next.ended.turn != 0) next.ended.resend(2);
    next.durable_live = rt.proc != nullptr;
    next.last_driver_pid = 0;
    next.vendor_session_id.clear();
    if (next.goal_next_ms == 0) next.goal.clear();      // held by the harness's own conversation, which ends; nexus's own goes on
    next.goal_clear_owed = false;
    // Compacted again before a turn, the whole conversation is still here to tell.
    owe_summary(next, "[nexus: The person compacted this conversation at " + utc_of(now_ms) + ".]\n\n");
    if (Status ps = persist_session(next); !ps.is_ok()) return ps;
    const bool had_driver = rt.proc != nullptr;
    if (had_driver) {
        end_driver_now(rt, now_ms);
        rt.proc.reset();
        next.ended = std::move(rt.snap.ended);
    }
    next.durable_live = false;
    rt.started_key.clear();
    ++rt.driver_number;     // what is left of the old driver's output is not the next one's
    rt.settings = {};
    end_start_wait(rt);
    rt.snap = std::move(next);
    reset_dead_driver(rt);
    rt.recovery.settle();
    if (had_driver) {
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
    }
    what = Compacted::Done;
    log_line("nexus drivers[" + session_id + "]: compacted by the person's /compact");
    return Status::ok();
}

Status DriverSessionManager::take_chosen_account(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    return it == sessions_.end() ? Status::not_found("unknown session: " + session_id)
                                 : apply_next_account(it->second, last_now_ms_);
}

Status DriverSessionManager::take_back_session(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (!it->second.snap.closed) return Status::ok();
    it->second.snap.closed = false;
    return persist_session(it->second.snap);
}

Status DriverSessionManager::set_aside_session(const std::string& session_id, std::string_view unsent_heading,
                                               const std::string& carry_to) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& snap = rt.snap;
    const auto heir = carry_to == session_id ? sessions_.end() : sessions_.find(carry_to);
    if (rt.proc) {
        end_driver_now(rt, last_now_ms_);
        rt.proc.reset();
        release_runtime_seat_mcp(rt);
    }
    rt.started_key.clear();
    std::vector<std::string> unsent;
    std::size_t carried = 0;
    // Mail keeps the give it came by, so that the bus still finds it and gives it once.
    const auto leave = [&](SessionSnapshot::QueuedPrompt left) {
        if (!left.is_peer || heir == sessions_.end()) {
            unsent.push_back(std::move(left.text));
            return;
        }
        SessionSnapshot::QueuedPrompt mail;
        mail.text = std::move(left.text);
        mail.is_peer = true;
        mail.bus_shown = std::move(left.bus_shown);
        mail.give = left.give;
        mail.timer_only = left.timer_only;
        mail.replay_order = left.replay_order;
        heir->second.snap.queue.push_back(std::move(mail));
        ++carried;
    };
    const bool person_said = std::any_of(snap.transcript.begin(), snap.transcript.end(),
                                         [](const Item& i) { return i.kind == Item::Kind::UserPrompt; });
    // Another AI's message whose turn is open and was never written to the harness goes first, as it came.
    if (!rt.unsent_peer_text.empty()) {
        SessionSnapshot::QueuedPrompt mail{std::exchange(rt.unsent_peer_text, {}), true, false};
        mail.give = std::exchange(rt.unsent_peer_give, 0);
        mail.replay_order = std::exchange(rt.unsent_peer_replay_order, 0);
        leave(std::move(mail));
    }
    // So does the person's, or a timer's: taken here, or reset_dead_driver below puts it back into the closed session.
    if (auto person = std::exchange(rt.deferred_person_prompt, std::nullopt)) leave(std::move(*person));
    if (auto timer = std::exchange(rt.deferred_timer_prompt, std::nullopt); timer && !timer->is_wake) leave(std::move(*timer));
    for (auto& steer : snap.pending_steers) {
        SessionSnapshot::QueuedPrompt left{std::move(steer.text), !steer.person, false, false, std::move(steer.bus_shown)};
        left.give = steer.give;
        leave(std::move(left));
    }
    for (auto& prompt : snap.queue) {
        // nexus's own words are nobody's to send again: a goal's clear, and what a new session opens with, which has no
        // entry (an import's prompt that is shown already has one, and is the person's).
        const bool nexus_own = (prompt.command && prompt.text == kGoalClear) || (prompt.shown && !prompt.command && !prompt.is_peer && !person_said);
        if (!prompt.is_wake && !nexus_own) leave(std::move(prompt));
    }
    snap.pending_steers.clear();
    snap.queue.clear();
    reset_dead_driver(rt);
    rt.take = {};
    rt.settings = {};
    rt.restart.reset();
    rt.start_owed = false;
    rt.start_owed_since_ms.reset();
    rt.work_owed = false;
    end_start_wait(rt);
    rt.recovery.settle();
    snap.go_on_owed = false;
    rt.go_on_owed = false;      // a login that lands sends a closed session nothing, loaded again or not
    snap.closed = true;
    snap.await_person = false;
    snap.wake_pending = false;
    snap.return_owed = 0;
    snap.return_carried = false;
    snap.return_sent_count = 0;
    snap.last_return_notice.clear();
    snap.owe_cut_instructions();
    if (!snap.sign_in_held && !snap.credits.out()) snap.driver_down = false;
    if (!unsent.empty()) {
        std::string said(unsent_heading);
        for (const auto& text : unsent) said += "\n\u2022 " + text;
        snap.transcript.push_back(Item{Item::Kind::Notice, 0, std::move(said)});
    }
    // Done again after a crash, the mail may have been handed on already and not opened a turn yet. A session that cannot
    // start now keeps what it was given, and holds up nobody's close.
    const auto hand_on = [&] {
        if (heir == sessions_.end()) return Status::ok();
        const Status opened = drain_queue_internal(heir->second, last_now_ms_);
        if (opened.is_ok() || store_.failed()) return opened;
        log_line("nexus drivers[" + carry_to + "]: what session " + session_id + " handed on waits: " + opened.message());
        return Status::ok();
    };
    if (carried == 0) {
        const Status kept = persist_session(snap);
        return kept.is_ok() ? hand_on() : kept;
    }
    ++snap.revision;
    ++heir->second.snap.revision;
    const Status moved = records_.commit(std::vector<const SessionSnapshot*>{&snap, &heir->second.snap});
    if (!moved.is_ok()) return moved;       // the store is done for: the server ends, and the next has it as it was
    return hand_on();
}

} // namespace nexus::app::drivers
