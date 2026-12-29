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
#include "fresh_summary.h"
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
    bool has_bus = false;
    for (auto it = snap.transcript.rbegin(); it != snap.transcript.rend(); ++it) {
        // By its kind first: a tool's line, or another AI's message taken into the person's turn, is not the person's word.
        const std::string who = it->kind == Item::Kind::AiText   ? "You: "
                                : it->kind == Item::Kind::Notice ? "nexus: "
                                : it->kind == Item::Kind::Tool   ? "Tool activity: "
                                : it->kind == Item::Kind::Bus    ? "Message bus: "
                                : it->peer                       ? "Message bus: "
                                                                 : "The person: ";
        if (left <= who.size() + 1) break;
        has_bus = has_bus || who == "Message bus: ";
        parts.push_back(who + tail_of(summary_lines(it->text), left - who.size() - 1) + "\n");
        left -= parts.back().size();
    }
    std::string text = summary_heading(snap.config.ai_name, has_bus);
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) text += *it;
    return text + "[nexus: the prompt follows.]\n\n";
}

// The one place that says a summary is owed, before the harness's next prompt.
void owe_summary(SessionSnapshot& snap, const std::string& heading = {}) {
    snap.summary_text = summary_of(snap);
    snap.summary_owed = !snap.summary_text.empty();
    if (snap.summary_owed) snap.summary_text = heading + snap.summary_text;
}

void put_account(SessionConfig& config, const SessionSnapshot::NextAccount& next) {
    config.account = next.account;
    config.account_has_fallback = false;
    config.harness = next.harness;
    config.binary = next.binary;
    config.account_home = next.account_home;
    config.limited = next.limited;
    config.api_billed = next.api_billed;
}

// The one place that puts a session on another account: what held it on the old one, a sign-in, a limit, a driver that was
// down or would not start, was that account's and goes with it.
void account_is_now(SessionSnapshot& snap, const SessionSnapshot::NextAccount& next) {
    const bool was_out = snap.credits.out();
    put_account(snap.config, next);
    snap.credits.account_changed();
    snap.sign_in_held = false;
    snap.sign_in_go_on_owed = false;
    snap.driver_down = false;
    snap.limit.waits = SessionSnapshot::Limit::Waits::No;       // the request goes on here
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

void DriverSessionManager::owe_whole_summary(SessionSnapshot& snap) { owe_summary(snap); }

SessionConfig SessionSnapshot::shown_config() const {
    SessionConfig shown = config;
    if (!next_account) return shown;
    put_account(shown, *next_account);
    shown.model = shown_model();
    shown.effort = shown_effort();
    return shown;
}

Status DriverSessionManager::set_account(const std::string& session_id, AccountChange change, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (change.next.account.empty()) return Status::refused("a session's account needs a name");
    const auto& cfg = rt.snap.config;
    if (rt.snap.shown_account() == change.next.account) return change.pinned ? pin_account(session_id, *change.pinned) : Status::ok();
    // A choice carried out and cut short before that was recorded comes again: "the next account" is not one further.
    if (!change.request.empty() && change.request == rt.snap.account_request) return Status::ok();

    const auto was = rt.snap.next_account;
    const auto was_request = std::exchange(rt.snap.account_request, change.request);
    const auto entries = rt.snap.transcript.size();
    const auto was_limit = rt.snap.limit;
    const bool was_pinned = rt.snap.account_pinned;
    if (!change.after_limit) rt.snap.limit.tried.clear();
    pin(rt.snap, change.pinned.value_or(was_pinned));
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
        rt.snap.limit = was_limit;
        rt.snap.account_pinned = was_pinned;
        rt.snap.transcript.resize(entries);
        return ps;
    }
    // Idle, with nothing waiting: the person's switch asks the AI to go on (Glenn, 2026-12-04). A session that never
    // had a turn has nothing to go on with, and a stopped or restarted AI waits for the person's prompt.
    const bool go_on = rt.snap.open_turn == 0 && rt.snap.next_turn > 1 && rt.snap.queue.empty() &&
                       !rt.snap.stopped_by_person && !rt.snap.await_person && !change.go_on.empty();
    const std::string before = cfg.account;
    if (Status as = apply_next_account(rt, now_ms); !as.is_ok()) return as;
    if (change.at_open && cfg.account != before) {
        if (Status ps = wait_if_out(rt, now_ms); !ps.is_ok()) return ps;
    }
    if (go_on && cfg.account != before && !rt.snap.driver_down) {
        rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt::go_on(std::move(change.go_on)));
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
            rt.snap.queue.pop_back();
            return ps;
        }
    }
    return change.at_open ? Status::ok() : drain_queue_internal(rt, now_ms);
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
    // The old conversation knew what a wake that was kept is of; the next one is told, behind the request.
    if (rt.snap.limit.request && !rt.snap.held_wake.empty()) {
        rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::exchange(rt.snap.held_wake, {}), false, true});
        rt.snap.wake_pending = false;
    }
    if (rt.proc) {
        const bool agents = rt.snap.child_count != 0;
        // Its input is closed and it has its seconds: it may be storing a login it renewed. Nothing starts on that account
        // before it has gone (account_driver_ends); the next account's driver need not wait.
        end_for_account_change(rt);
        if (agents && rt.snap.limit.tried.empty())      // else the server moved it: what end_for_account_change says
            rt.snap.last_return_notice = "RETURNED: your driver was ended with its child agents: their account was out, "
                                                 "and the person switched to another.";
        release_runtime_seat_mcp(rt);
    }
    ++rt.driver_number;     // what is left of the old driver's output is not the next one's
    rt.start_refused = rt.start_failed = false;     // the start that was refused was the old account's
    end_start_wait(rt);     // a start that waited did so for the old account's login, or the old harness's definition
    // What the network says of the old login, the go on its refusal owed, and the model it refused are nothing to the new one.
    rt.reach = {};
    rt.go_on_owed = false;
    rt.muse_refused_model.clear();
    rt.snap.instructions_carried = false;   // the next conversation is given them as a new one is
    auto& snap = rt.snap;
    const SessionSnapshot::NextAccount next = std::move(*snap.next_account);
    snap.next_account.reset();
    // A request that a limit cut goes along, refused perhaps before the harness had named its conversation.
    if (snap.config.harness == next.harness && (!snap.vendor_session_id.empty() || snap.limit.request)) {
        if (!snap.summary_owed) owe_summary(snap);
        snap.vendor_session_id.clear();
        snap.vendor_session_dir.clear();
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
        snap.vendor_session_dir.clear();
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
    account_is_now(snap, next);
    (void)apply_credits_book_if_idle(snap, now_ms);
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
    // A request that a limit cut waits for something to change, and is no work.
    const bool only_the_request = rt.snap.limit.waits == SessionSnapshot::Limit::Waits::Left && rt.snap.queue.size() == 1;
    if (rt.snap.open_turn != 0 || (!rt.snap.queue.empty() && !only_the_request) || !rt.snap.pending_steers.empty()) return Status::ok();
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
    next.sign_in_go_on_owed = false;
    next.go_on_owed = false;    // as /clear: a server that ends now tells the AI nothing to go on
    next.owe_cut_instructions();
    next.child_count = 0;
    next.child_labels.clear();
    next.child_models.clear();
    next.child_efforts.clear();
    next.child_programs.clear();
    next.stopped_children = false;
    next.driver_alive = false;
    // As clear_session_context: what is owed of ended work goes with it, and so does the mark of the driver about to end.
    if (next.ended.turn != 0) next.ended.resend(2);
    next.durable_live = rt.proc != nullptr;
    next.last_driver_pid = 0;
    next.vendor_session_id.clear();
    next.vendor_session_dir.clear();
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
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (Status taken = apply_next_account(it->second, last_now_ms_); !taken.is_ok()) return taken;
    return wait_if_out(it->second, last_now_ms_);
}

// As the server opens the account may be out until a time ahead: what waits goes at that reset, or behind the person's next
// prompt (v1 supervisor.cpp:205-220).
Status DriverSessionManager::wait_if_out(Runtime& rt, std::uint64_t now_ms) {
    if (rt.proc || rt.snap.driver_down || !rt.snap.credits.held_out(now_ms)) return Status::ok();
    rt.snap.driver_down = true;
    return persist_session(rt.snap);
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
    const bool person_said = std::any_of(snap.transcript.begin(), snap.transcript.end(),
                                         [](const Item& i) { return i.kind == Item::Kind::UserPrompt; });
    // Mail keeps the give it came by, so that the bus still finds it and gives it once.
    const auto leave = [&](SessionSnapshot::QueuedPrompt left) {
        // nexus's own words are nobody's to send again: a goal's clear, and what a new session opens with, which has no
        // entry (an import's prompt that is shown already has one, and is the person's).
        if (left.is_wake || (left.command && left.text == kGoalClear) ||
            (left.shown && !left.command && !left.is_peer && !person_said)) return;
        if (!left.is_peer || heir == sessions_.end()) {
            unsent.push_back(std::move(left.text));
            return;
        }
        SessionSnapshot::QueuedPrompt mail;
        mail.text = std::move(left.text);
        mail.is_peer = true;
        mail.bus_shown = std::move(left.bus_shown);
        mail.bus_ids = std::move(left.bus_ids);
        mail.give = left.give;
        mail.timer_only = left.timer_only;
        mail.replay_order = left.replay_order;
        heir->second.snap.queue.push_back(std::move(mail));
        ++carried;
    };
    // What opened the turn and was never written to the harness goes first, as it came: another AI's message, the person's
    // prompt, or a timer's note. Taken here, or reset_dead_driver below puts it back into the closed session.
    if (!rt.unsent_peer_text.empty()) {
        SessionSnapshot::QueuedPrompt mail{std::exchange(rt.unsent_peer_text, {}), true, false};
        mail.give = std::exchange(rt.unsent_peer_give, 0);
        mail.replay_order = std::exchange(rt.unsent_peer_replay_order, 0);
        leave(std::move(mail));
    }
    if (auto person = std::exchange(snap.deferred_person_prompt, std::nullopt)) leave(std::move(*person));
    if (auto bus = std::exchange(snap.deferred_bus_prompt, std::nullopt)) leave(std::move(*bus));
    for (auto& steer : snap.pending_steers) {
        SessionSnapshot::QueuedPrompt left{std::move(steer.text), !steer.person, false, false, std::move(steer.bus_shown)};
        left.give = steer.give;
        left.bus_ids = std::move(steer.bus_ids);
        leave(std::move(left));
    }
    for (auto& prompt : snap.queue) leave(std::move(prompt));
    snap.pending_steers.clear();
    snap.queue.clear();
    snap.limit = {};        // its request went with the queue
    reset_dead_driver(rt);
    rt.take = {};
    rt.settings = {};
    rt.restart.reset();
    rt.start_owed = false;
    rt.start_owed_since_ms.reset();
    rt.work_owed = false;
    end_start_wait(rt);
    rt.recovery.settle();
    snap.go_on_owed = snap.sign_in_go_on_owed = false;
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
