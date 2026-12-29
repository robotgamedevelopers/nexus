#include "session_info.h"

#include "sync.h"

namespace nexus::app::sync {

store::Bytes encode_session_info_record(const SessionInfoRecord& rec) {
    // Format 2 is a session on an account the person named; its fields are format 1's.
    store::Writer w;
    w.u8(rec.pinned ? 2u : 1u);
    w.u64(rec.session_id);
    w.str(rec.ai);
    w.str(rec.harness);
    w.str(rec.account);
    w.str(rec.model);
    w.str(rec.effort);
    return w.take();
}

bool decode_session_info_record(store::ByteSpan data, SessionInfoRecord& out) {
    store::Reader r(data);
    const std::uint8_t format = r.u8();
    if (format != 1u && format != 2u) return false;
    SessionInfoRecord rec;
    rec.pinned = format == 2u;
    rec.session_id = r.u64();
    rec.ai = r.str();
    rec.harness = r.str();
    rec.account = r.str();
    rec.model = r.str();
    rec.effort = r.str();
    if (!r.ok() || !r.done() || rec.session_id == 0) return false;
    out = std::move(rec);
    return true;
}

std::optional<SessionInfoRecord> read_replicated_session_info(const WindowSync& win, std::uint64_t session_id) {
    auto rec = win.get(kKindSessionInfo, std::to_string(session_id));
    if (!rec.has_value()) return std::nullopt;
    SessionInfoRecord out;
    if (!decode_session_info_record(rec->value, out) || out.session_id != session_id) return std::nullopt;
    return out;
}

store::Bytes encode_session_credits_record(const SessionCreditsRecord& rec) {
    // Format 2 has the account's email and label; one with neither is format 1, as every reader knows it.
    const bool named = !rec.account_email.empty() || !rec.account_label.empty();
    store::Writer w;
    w.u8(named ? 2u : 1u);
    w.u64(rec.session_id);
    w.u8(rec.out ? 1u : 0u);
    w.u64(rec.reset_at);
    w.str(rec.account);
    if (named) {
        w.str(rec.account_email);
        w.str(rec.account_label);
    }
    return w.take();
}

bool decode_session_credits_record(store::ByteSpan data, SessionCreditsRecord& out) {
    store::Reader r(data);
    const std::uint8_t format = r.u8();
    if (format != 1u && format != 2u) return false;
    SessionCreditsRecord rec;
    rec.session_id = r.u64();
    const std::uint8_t is_out = r.u8();
    rec.reset_at = r.u64();
    rec.account = r.str();
    if (format == 2u) {
        rec.account_email = r.str();
        rec.account_label = r.str();
        if (rec.account_email.empty() && rec.account_label.empty()) return false;   // that is format 1
    }
    if (!r.ok() || !r.done() || rec.session_id == 0 || is_out > 1u) return false;
    rec.out = is_out == 1u;
    // Not out: no reset time and no account (v1 zeroes them, src/sync/tables_codec.cpp).
    if (!rec.out && (rec.reset_at != 0 || !rec.account.empty() || format != 1u)) return false;
    out = std::move(rec);
    return true;
}

std::optional<SessionCreditsRecord> read_replicated_session_credits(const WindowSync& win,
                                                                    std::uint64_t session_id) {
    auto rec = win.get(kKindSessionCredits, std::to_string(session_id));
    if (!rec.has_value()) return std::nullopt;
    SessionCreditsRecord out;
    if (!decode_session_credits_record(rec->value, out) || out.session_id != session_id) return std::nullopt;
    return out;
}

store::Bytes encode_session_compacting_record(std::uint64_t session_id) {
    store::Writer w;
    w.u8(1u);
    w.u64(session_id);
    return w.take();
}

bool decode_session_compacting_record(store::ByteSpan data, std::uint64_t& session_id) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    const std::uint64_t sid = r.u64();
    if (!r.ok() || !r.done() || sid == 0) return false;
    session_id = sid;
    return true;
}

bool read_replicated_session_compacting(const WindowSync& win, std::uint64_t session_id) {
    const auto rec = win.get(kKindSessionCompacting, std::to_string(session_id));
    std::uint64_t sid = 0;
    return rec.has_value() && decode_session_compacting_record(rec->value, sid) && sid == session_id;
}

store::Bytes encode_session_goal_record(const SessionGoalRecord& rec) {
    store::Writer w;
    w.u8(1u);
    w.u64(rec.session_id);
    w.str(rec.goal);
    return w.take();
}

bool decode_session_goal_record(store::ByteSpan data, SessionGoalRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    SessionGoalRecord rec;
    rec.session_id = r.u64();
    rec.goal = r.str();
    if (!r.ok() || !r.done() || rec.session_id == 0 || rec.goal.empty()) return false;
    out = std::move(rec);
    return true;
}

std::optional<SessionGoalRecord> read_replicated_session_goal(const WindowSync& win, std::uint64_t session_id) {
    auto rec = win.get(kKindSessionGoal, std::to_string(session_id));
    if (!rec.has_value()) return std::nullopt;
    SessionGoalRecord out;
    if (!decode_session_goal_record(rec->value, out) || out.session_id != session_id) return std::nullopt;
    return out;
}

}  // namespace nexus::app::sync
