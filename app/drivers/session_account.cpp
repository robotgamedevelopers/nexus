// A session on another account (v1.0.80 src/sync/hub.cpp Hub::set, src/server/supervisor.cpp setAccount, retire and
// accountSwitched, src/server/drivers.cpp summaryOf), and a session set aside when it is closed or loaded (Hub::loadSession).
// The model of the account is models/AppSessionAccount.tla, bound by tests/session_account_walk.cpp.
//
//   - A running turn is never cut for a change of account, and what it says of its account's credits is said of the
//     account it runs on: the choice waits (SessionSnapshot::next_account, stored) until no turn is open and no child
//     agent runs, then the driver is ended and the next starts on the chosen account.
//   - Limits, a sign-in hold and the red they left were the old account's, and go with it.
//   - An account of the same harness goes on in the same harness session: one home holds an AI's sessions whatever
//     account it uses. Another harness has none of them: it starts afresh, on its own default model and effort, and its
//     first prompt is preceded by the conversation's newest entries.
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
        const std::string who = it->kind == Item::Kind::AiText   ? "You: "
                                : it->kind == Item::Kind::Notice ? "nexus: "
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

} // namespace

Status DriverSessionManager::set_account(const std::string& session_id, AccountChange change, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (change.next.account.empty()) return Status::refused("a session's account needs a name");
    const auto& cfg = rt.snap.config;
    const auto& showing = rt.snap.next_account ? rt.snap.next_account->account : cfg.account;
    if (showing == change.next.account) return Status::ok();

    const auto was = rt.snap.next_account;
    const auto entries = rt.snap.transcript.size();
    // Back to the account the driver runs on before the change was made: nothing changes for it.
    if (change.next.account == cfg.account) {
        rt.snap.next_account.reset();
    } else {
        rt.snap.next_account = std::move(change.next);
    }
    if (!change.notice.empty()) {
        rt.snap.transcript.push_back(Item{Item::Kind::Notice, rt.snap.open_turn, scrub_text(change.notice)});
    }
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
        rt.snap.next_account = was;
        rt.snap.transcript.resize(entries);
        return ps;
    }
    // Idle, with nothing waiting: the person's switch asks the AI to go on (Glenn, 2026-12-04). A session that never
    // had a turn has nothing to go on with, and a stopped AI waits for the person's prompt.
    const bool go_on = rt.snap.open_turn == 0 && rt.snap.next_turn > 1 && rt.snap.queue.empty() &&
                       !rt.snap.stopped_by_person && !change.go_on.empty();
    const std::string before = cfg.account;
    if (Status as = apply_next_account(rt, now_ms); !as.is_ok()) return as;
    if (go_on && cfg.account != before && !rt.snap.driver_down) {
        rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::move(change.go_on), false, true});
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
            rt.snap.queue.pop_back();
            return ps;
        }
    }
    return drain_queue_internal(rt, now_ms);
}

Status DriverSessionManager::apply_next_account(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.snap.next_account || rt.snap.open_turn != 0 || rt.closing_since_ms || rt.restart_pending ||
        rt.codex_boot_reaping) {
        return Status::ok();
    }
    if (rt.proc && rt.snap.driver_alive && rt.snap.child_count != 0) return Status::ok();
    // Idle: nothing is cut, and nothing is owed a notice.
    if (rt.proc) {
        stop_for_wall_change(rt);
        release_runtime_seat_mcp(rt);
    }
    ++rt.driver_number;     // what is left of the old driver's output is not the next one's
    auto& snap = rt.snap;
    const SessionSnapshot::NextAccount next = std::move(*snap.next_account);
    snap.next_account.reset();
    const bool was_out = snap.credits.out();
    if (snap.config.harness != next.harness) {
        // One switched again before its first turn has said nothing there: the summary owed is still the whole of it.
        if (snap.summary_owed.empty()) snap.summary_owed = summary_of(snap);
        snap.vendor_session_id.clear();
        snap.config.model.clear();
        snap.config.effort.clear();
        snap.meter.reset();
    }
    snap.config.account = next.account;
    snap.config.account_has_fallback = false;
    snap.config.harness = next.harness;
    snap.config.binary = next.binary;
    snap.config.account_home = next.account_home;
    snap.credits.account_changed();
    snap.sign_in_held = false;
    snap.driver_down = false;
    if (was_out) {
        snap.turn_errored = false;
        snap.last_turn_errored = false;
        snap.last_error_code.clear();
        snap.last_error_message.clear();
        snap.wake_pending = false;
    }
    (void)apply_credits_book_if_idle(snap, now_ms);
    rt.settings = {};
    rt.adapter = std::make_unique<HarnessAdapter>(snap.config.harness);
    configure_adapter_context(rt);
    if (!snap.config.binary.empty()) updater_.use(std::string(harness_name(snap.config.harness)), snap.config.binary);
    log_line("nexus drivers[" + snap.config.session_id + "]: account: " + snap.config.account);
    return persist_session(snap);
}

Status DriverSessionManager::set_aside_session(const std::string& session_id, std::string_view unsent_heading) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& snap = rt.snap;
    if (rt.proc) {
        (void)rt.proc->terminate(true);
        rt.proc.reset();
        release_runtime_seat_mcp(rt);
    }
    rt.started_key.clear();
    std::vector<std::string> unsent;
    for (auto& steer : snap.pending_steers) unsent.push_back(std::move(steer.text));
    for (auto& prompt : snap.queue) {
        if (!prompt.is_wake) unsent.push_back(std::move(prompt.text));
    }
    snap.pending_steers.clear();
    snap.queue.clear();
    reset_dead_driver(rt);
    rt.take = {};
    rt.settings = {};
    rt.restart_pending = false;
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
    return persist_session(snap);
}

} // namespace nexus::app::drivers
