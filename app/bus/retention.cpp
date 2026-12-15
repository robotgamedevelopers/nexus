#include "retention.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::bus {

bool message_finished(const BusMessage& m) {
    switch (m.stage) {
        case MessageStage::Delivered:
        case MessageStage::Returned:
        case MessageStage::Refused:
            return true;
        case MessageStage::Unknown:
            return m.unknown_told_to_ai;
        case MessageStage::Queued:
        case MessageStage::Held:
        case MessageStage::TakenPending:
        case MessageStage::WakeFailed:
            return false;
    }
    return false;
}

// A receipt keeps what delivery_status, the sender check and retention read: seq, id, sent and
// delivered times, from_ai and from_session, to_address, to_ai and to_session, turn, stage, hold_reason (a return's
// reason) and the flags. The rest is read only while a message is in flight (dispatch, confirm_vendor_turn,
// reconcile: attempt, origin_session, vendor_turn, given_at; moves: moved_to, moved_at) or is its content.
bool is_receipt(const BusMessage& m) {
    return m.subject.empty() && m.body.empty() && m.prompt.empty() && m.reply_to.empty() && m.wake_error.empty() &&
           m.from_server.empty() && m.from_address.empty() && m.vendor_turn.empty() && m.given_at_ms == 0 &&
           m.moved_at_ms == 0 && m.origin_session == 0 && m.moved_to == 0 && m.attempt == 0 && m.upstream_id.empty();
}

namespace {

std::size_t cut_to_receipts(BusState& st) {
    std::size_t n = 0;
    for (auto& m : st.messages) {
        if (!message_finished(m) || is_receipt(m)) continue;
        std::string().swap(m.subject);
        std::string().swap(m.body);
        std::string().swap(m.prompt);
        std::string().swap(m.reply_to);
        std::string().swap(m.wake_error);
        std::string().swap(m.from_server);
        std::string().swap(m.from_address);
        std::string().swap(m.vendor_turn);
        std::string().swap(m.upstream_id);  // dedup is seen_upstream_ids' (stamped), not the message's
        // Folded into the times kept, so retention's age (last touched) is unchanged by the cut.
        m.delivered_at_ms = std::max({m.delivered_at_ms, m.given_at_ms, m.moved_at_ms});
        m.given_at_ms = m.moved_at_ms = 0;
        m.origin_session = m.moved_to = m.attempt = 0;
        ++n;
    }
    return n;
}

std::uint64_t last_touched_ms(const BusMessage& m) {
    return std::max({m.sent_at_ms, m.given_at_ms, m.delivered_at_ms, m.moved_at_ms});
}

std::size_t retire_messages(BusState& st, std::uint64_t now_ms, const RetentionLimits& lim) {
    // Newest first per recipient: the finished messages each recipient keeps, by count, after the age cut.
    std::map<std::string, std::size_t> kept_per_recipient;
    std::vector<bool> retire(st.messages.size(), false);
    for (std::size_t i = st.messages.size(); i-- > 0;) {
        const BusMessage& m = st.messages[i];
        if (!message_finished(m)) continue;
        const std::uint64_t touched = last_touched_ms(m);
        if (now_ms > touched && now_ms - touched > lim.terminal_kept_ms) {
            retire[i] = true;
            continue;
        }
        std::size_t& kept = kept_per_recipient[ascii_lower(m.to_ai)];
        if (kept >= lim.terminal_per_recipient) {
            retire[i] = true;
        } else {
            ++kept;
        }
    }
    std::size_t n = 0;
    std::size_t w = 0;
    for (std::size_t i = 0; i < st.messages.size(); ++i) {
        if (retire[i]) {
            ++n;
            continue;
        }
        if (w != i) st.messages[w] = std::move(st.messages[i]);
        ++w;
    }
    st.messages.resize(w);
    return n;
}

std::size_t retire_upstream_ids(BusState& st, std::uint64_t now_ms, const RetentionLimits& lim) {
    // Stamp what is new (an id inserted by send or receive_bridge, or read from a store from before stamps), and
    // drop stamps whose id is gone.
    for (const auto& id : st.seen_upstream_ids) st.seen_upstream_at.emplace(id, now_ms);
    for (auto it = st.seen_upstream_at.begin(); it != st.seen_upstream_at.end();) {
        it = st.seen_upstream_ids.count(it->first) ? std::next(it) : st.seen_upstream_at.erase(it);
    }
    std::set<std::string> carried;
    for (const auto& m : st.messages) {
        if (!m.upstream_id.empty() && !message_finished(m)) carried.insert(m.upstream_id);
    }
    std::size_t n = 0;
    for (auto it = st.seen_upstream_at.begin(); it != st.seen_upstream_at.end();) {
        const bool old = now_ms > it->second && now_ms - it->second > lim.terminal_kept_ms;
        if (old && !carried.count(it->first)) {
            st.seen_upstream_ids.erase(it->first);
            it = st.seen_upstream_at.erase(it);
            ++n;
        } else {
            ++it;
        }
    }
    return n;
}

std::size_t retire_occurrences(BusState& st) {
    // "<wake_id>@<due_ms>": tick() moves a repeating wake's due past the occurrence, or removes a one-shot wake, in
    // the same commit that records it; so an occurrence can fire again only while its wake's due is still its own.
    std::map<std::string, std::uint64_t> due_by_wake;
    for (const auto& w : st.wakes) due_by_wake[w.id] = w.due_at_ms;
    std::size_t n = 0;
    for (auto it = st.fired_occurrences.begin(); it != st.fired_occurrences.end();) {
        bool keep = false;
        const auto at = it->rfind('@');
        if (at == std::string::npos) {
            keep = false;
        } else if (const auto wit = due_by_wake.find(it->substr(0, at)); wit != due_by_wake.end()) {
            const std::string due_text = it->substr(at + 1);
            const bool digits = !due_text.empty() && due_text.size() <= 19 &&
                                std::all_of(due_text.begin(), due_text.end(), [](char c) { return c >= '0' && c <= '9'; });
            // Unparseable: kept (it is the wake's own record, and dropping it could let it fire twice).
            keep = !digits || std::stoull(due_text) >= wit->second;
        }
        if (keep) {
            ++it;
        } else {
            it = st.fired_occurrences.erase(it);
            ++n;
        }
    }
    return n;
}

std::size_t retire_notices(BusState& st, const RetentionLimits& lim) {
    if (st.session_notices.size() <= lim.session_notices) return 0;
    const std::size_t n = st.session_notices.size() - lim.session_notices;
    st.session_notices.erase(st.session_notices.begin(),
                             st.session_notices.begin() + static_cast<std::ptrdiff_t>(n));
    return n;
}

} // namespace

RetentionReport apply_retention(BusState& state, std::uint64_t now_ms, const RetentionLimits& limits) {
    RetentionReport r;
    if (state.read_only || state.retired) return r;
    r.receipts_cut = cut_to_receipts(state);
    r.messages = retire_messages(state, now_ms, limits);
    r.upstream_ids = retire_upstream_ids(state, now_ms, limits);
    r.occurrences = retire_occurrences(state);
    r.notices = retire_notices(state, limits);
    return r;
}

} // namespace nexus::app::bus
