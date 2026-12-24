#include "session_info.h"

#include "sync.h"

namespace nexus::app::sync {

store::Bytes encode_session_info_record(const SessionInfoRecord& rec) {
    store::Writer w;
    w.u8(1u);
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
    if (r.u8() != 1u) return false;
    SessionInfoRecord rec;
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
    store::Writer w;
    w.u8(1u);
    w.u64(rec.session_id);
    w.u8(rec.out ? 1u : 0u);
    w.u64(rec.reset_at);
    w.str(rec.account);
    return w.take();
}

bool decode_session_credits_record(store::ByteSpan data, SessionCreditsRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    SessionCreditsRecord rec;
    rec.session_id = r.u64();
    const std::uint8_t is_out = r.u8();
    rec.reset_at = r.u64();
    rec.account = r.str();
    if (!r.ok() || !r.done() || rec.session_id == 0 || is_out > 1u) return false;
    rec.out = is_out == 1u;
    // Not out: no reset time and no account (v1 zeroes them, src/sync/tables_codec.cpp).
    if (!rec.out && (rec.reset_at != 0 || !rec.account.empty())) return false;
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

store::Bytes encode_session_limit_record(const SessionLimitRecord& rec) {
    store::Writer w;
    w.u8(1u);
    w.u64(rec.session_id);
    w.u64(rec.request);
    w.str(rec.owner);
    w.str(rec.account);
    w.str(rec.model);
    return w.take();
}

bool decode_session_limit_record(store::ByteSpan data, SessionLimitRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    SessionLimitRecord rec;
    rec.session_id = r.u64();
    rec.request = r.u64();
    rec.owner = r.str();
    rec.account = r.str();
    rec.model = r.str();
    if (!r.ok() || !r.done() || rec.session_id == 0 || rec.request == 0) return false;
    out = std::move(rec);
    return true;
}

std::optional<SessionLimitRecord> read_replicated_session_limit(const WindowSync& win, std::uint64_t session_id) {
    auto rec = win.get(kKindSessionLimit, std::to_string(session_id));
    if (!rec.has_value()) return std::nullopt;
    SessionLimitRecord out;
    if (!decode_session_limit_record(rec->value, out) || out.session_id != session_id) return std::nullopt;
    return out;
}

}  // namespace nexus::app::sync
