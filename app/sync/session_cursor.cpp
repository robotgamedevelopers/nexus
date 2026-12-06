#include "sync.h"

#include <algorithm>

namespace nexus::app::sync {
namespace {

inline constexpr std::uint32_t kCursorHandoverMagic = 0x43535953u;  // "SYSC"

std::string primary_key(const std::string& ai) { return "meta/primary/" + ai; }
std::string session_key(std::uint64_t sid) { return "sess/" + std::to_string(sid); }
std::string wake_key(const std::string& id) { return "wake/" + id; }
std::string own_key(const std::string& id) { return "own/" + id; }
std::string ssh_key(const std::string& id) { return "ssh/" + id; }

store::Bytes encode_session_inputs(const SessionActivityInputs& in) {
    store::Writer w;
    w.u8(1);
    w.u64(in.session_id);
    w.str(in.ai);
    std::uint16_t flags = 0;
    if (in.open_turn) flags |= 1u << 0;
    if (in.driver_starting) flags |= 1u << 1;
    if (in.recovery_owed) flags |= 1u << 2;
    if (in.harness_busy) flags |= 1u << 3;
    if (in.queued_prompts) flags |= 1u << 4;
    if (in.queued_continuations) flags |= 1u << 5;
    if (in.queued_wakeable_bus) flags |= 1u << 6;
    if (in.held) flags |= 1u << 7;
    if (in.broken_config) flags |= 1u << 8;
    if (in.crashed) flags |= 1u << 9;
    if (in.turn_errored) flags |= 1u << 10;
    if (in.model_limit_pending) flags |= 1u << 11;
    if (in.credits_out) flags |= 1u << 12;
    w.u16(flags);
    w.u32(in.child_agents);
    w.str(in.goal);
    return w.take();
}

bool decode_session_inputs(store::ByteSpan data, SessionActivityInputs& out) {
    store::Reader r(data);
    if (r.u8() != 1) return false;
    out.session_id = r.u64();
    out.ai = r.str();
    std::uint16_t flags = r.u16();
    out.open_turn = (flags & (1u << 0)) != 0;
    out.driver_starting = (flags & (1u << 1)) != 0;
    out.recovery_owed = (flags & (1u << 2)) != 0;
    out.harness_busy = (flags & (1u << 3)) != 0;
    out.queued_prompts = (flags & (1u << 4)) != 0;
    out.queued_continuations = (flags & (1u << 5)) != 0;
    out.queued_wakeable_bus = (flags & (1u << 6)) != 0;
    out.held = (flags & (1u << 7)) != 0;
    out.broken_config = (flags & (1u << 8)) != 0;
    out.crashed = (flags & (1u << 9)) != 0;
    out.turn_errored = (flags & (1u << 10)) != 0;
    out.model_limit_pending = (flags & (1u << 11)) != 0;
    out.credits_out = (flags & (1u << 12)) != 0;
    out.child_agents = r.u32();
    out.goal = r.str();
    return r.ok() && r.done();
}

store::Bytes encode_wake(const WakeRecord& wk) {
    store::Writer w;
    w.u8(1);
    w.str(wk.id);
    w.str(wk.author);
    w.str(wk.to);
    w.u64(wk.session);
    w.u64(wk.every_ms);
    std::uint8_t flags = 0;
    if (wk.retry_pending) flags |= 1u << 0;
    if (wk.delivered) flags |= 1u << 1;
    w.u8(flags);
    return w.take();
}

bool decode_wake(store::ByteSpan data, WakeRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1) return false;
    out.id = r.str();
    out.author = r.str();
    out.to = r.str();
    out.session = r.u64();
    out.every_ms = r.u64();
    std::uint8_t flags = r.u8();
    out.retry_pending = (flags & (1u << 0)) != 0;
    out.delivered = (flags & (1u << 1)) != 0;
    return r.ok() && r.done();
}

store::Bytes encode_own(const OwnershipRecord& o) {
    store::Writer w;
    w.u8(1);
    w.str(o.id);
    w.str(o.ai);
    w.u64(o.session);
    w.str(o.what);
    w.u8(o.released ? 1u : 0u);
    return w.take();
}

bool decode_own(store::ByteSpan data, OwnershipRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1) return false;
    out.id = r.str();
    out.ai = r.str();
    out.session = r.u64();
    out.what = r.str();
    out.released = r.u8() != 0;
    return r.ok() && r.done();
}

store::Bytes encode_ssh(const SshJobRecord& j) {
    store::Writer w;
    w.u8(1);
    w.str(j.id);
    w.u64(j.session);
    std::uint8_t flags = 0;
    if (j.finished) flags |= 1u << 0;
    if (j.collected) flags |= 1u << 1;
    w.u8(flags);
    return w.take();
}

bool decode_ssh(store::ByteSpan data, SshJobRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1) return false;
    out.id = r.str();
    out.session = r.u64();
    std::uint8_t flags = r.u8();
    out.finished = (flags & (1u << 0)) != 0;
    out.collected = (flags & (1u << 1)) != 0;
    return r.ok() && r.done();
}

std::uint64_t primary_for(const std::string& ai, std::uint64_t fallback_sid, const PendingWaitLedger& ledger) noexcept {
    auto it = ledger.primary_sessions.find(ai);
    return (it != ledger.primary_sessions.end() && it->second != 0) ? it->second : fallback_sid;
}

bool has_external_wait(const SessionActivityInputs& in, const PendingWaitLedger& ledger) noexcept {
    const std::uint64_t primary = primary_for(in.ai, in.session_id, ledger);
    // 3. Scheduled self-wake (author == to == ai, every == 0) or active wakeRetry targeting this session.
    for (const auto& w : ledger.wakes) {
        if (w.delivered || w.to != in.ai) continue;
        const bool self_wake = (w.author == in.ai && w.every_ms == 0);
        if (!self_wake && !w.retry_pending) continue;
        const std::uint64_t target = (w.author == in.ai) ? w.session : 0;
        if (wake_session(primary, target, ledger.open_sessions) == in.session_id) return true;
    }
    // 4. Unreleased nexus_own declaration targeting this session.
    for (const auto& own : ledger.ownerships) {
        if (own.released || own.ai != in.ai) continue;
        if (wake_session(primary, own.session, ledger.open_sessions) == in.session_id) return true;
    }
    // 5. Running/uncollected nexus_ssh job started by this session or active /goal loop.
    for (const auto& job : ledger.ssh_jobs) {
        if (job.session == in.session_id && (!job.finished || !job.collected)) return true;
    }
    if (!in.goal.empty()) return true;
    return false;
}

}  // namespace

const char* activity_name(Activity a) noexcept {
    switch (a) {
        case Activity::Idle: return "idle";
        case Activity::Busy: return "busy";
        case Activity::Working: return "working";
        case Activity::Down: return "down";
    }
    return "idle";
}

const char* cursor_state_name(CursorState s) noexcept {
    switch (s) {
        case CursorState::None: return "none";
        case CursorState::Busy: return "busy";
        case CursorState::Working: return "working";
        case CursorState::Idle: return "idle";
        case CursorState::Down: return "down";
        case CursorState::Lost: return "lost";
        case CursorState::CreditsCheck: return "credits_check";
    }
    return "none";
}

const char* cursor_look_name(CursorLook l) noexcept {
    switch (l) {
        case CursorLook::None: return "none";
        case CursorLook::Grey: return "grey";
        case CursorLook::Pulse: return "pulse";
        case CursorLook::Red: return "red";
        case CursorLook::Outline: return "outline";
    }
    return "none";
}

std::uint64_t wake_session(std::uint64_t primary_session,
                           std::uint64_t target_session,
                           const std::set<std::uint64_t>& open_sessions) noexcept {
    if (target_session != 0 && open_sessions.count(target_session) > 0) return target_session;
    return primary_session;
}

bool has_pending_wait(const SessionActivityInputs& in, const PendingWaitLedger& ledger) noexcept {
    if (in.open_turn || in.driver_starting || (in.recovery_owed && !in.credits_out) ||
        in.harness_busy || in.child_agents > 0) {
        return true;
    }
    if (in.queued_prompts || in.queued_continuations || in.queued_wakeable_bus) return true;
    return has_external_wait(in, ledger);
}

Activity compute_activity(const SessionActivityInputs& in, const PendingWaitLedger& ledger) noexcept {
    if (in.held) return Activity::Down;
    if (in.open_turn || in.harness_busy) return Activity::Busy;
    if (in.child_agents > 0) return Activity::Working;
    if (in.broken_config || in.crashed || in.turn_errored || in.model_limit_pending) return Activity::Down;
    if (in.driver_starting || (in.recovery_owed && !in.credits_out) ||
        in.queued_prompts || in.queued_continuations || in.queued_wakeable_bus) {
        return Activity::Busy;
    }
    if (has_external_wait(in, ledger)) return Activity::Working;
    return Activity::Idle;
}

std::uint32_t compute_active_agents(const SessionActivityInputs& in, Activity act) noexcept {
    if (act != Activity::Busy && act != Activity::Working) return 0;
    return std::max<std::uint32_t>(1u, in.child_agents + (in.open_turn ? 1u : 0u));
}

bool link_lost(LinkPhase phase, std::uint64_t heard_ms_ago) noexcept {
    return phase != LinkPhase::Connected || heard_ms_ago >= kQuietMs;
}

CursorState cursor_from(LinkPhase phase, std::uint64_t heard_ms_ago, const Activity* activity) noexcept {
    if (link_lost(phase, heard_ms_ago) || activity == nullptr) return CursorState::Lost;
    switch (*activity) {
        case Activity::Busy: return CursorState::Busy;
        case Activity::Working: return CursorState::Working;
        case Activity::Down: return CursorState::Down;
        case Activity::Idle: return CursorState::Idle;
    }
    return CursorState::Idle;
}

CursorState with_credits(CursorState state, bool credits_out) noexcept {
    if (!credits_out) return state;
    switch (state) {
        case CursorState::Busy:
        case CursorState::Working: return CursorState::CreditsCheck;
        case CursorState::Idle: return CursorState::None;
        default: return state;
    }
}

CursorLook cursor_look(CursorState state) noexcept {
    switch (state) {
        case CursorState::Busy:
        case CursorState::Working: return CursorLook::Pulse;
        case CursorState::Idle: return CursorLook::Grey;
        case CursorState::Down: return CursorLook::Red;
        case CursorState::Lost: return CursorLook::Outline;
        case CursorState::None:
        case CursorState::CreditsCheck: return CursorLook::None;
    }
    return CursorLook::None;
}

CursorState compute_cursor_state(LinkPhase phase,
                                 std::uint64_t heard_ms_ago,
                                 const SessionActivityInputs& in,
                                 const PendingWaitLedger& ledger,
                                 bool has_session_state) noexcept {
    if (!has_session_state) return cursor_from(phase, heard_ms_ago, nullptr);
    const Activity act = compute_activity(in, ledger);
    return with_credits(cursor_from(phase, heard_ms_ago, &act), in.credits_out);
}

store::Bytes encode_session_cursor_record(const SessionCursorRecord& rec) {
    store::Writer w;
    w.u8(1);
    w.u64(rec.session_id);
    w.str(rec.ai);
    w.u8(static_cast<std::uint8_t>(rec.activity));
    w.u32(rec.active_agents);
    w.u8(rec.credits_out ? 1u : 0u);
    return w.take();
}

bool decode_session_cursor_record(store::ByteSpan data, SessionCursorRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1) return false;
    out.session_id = r.u64();
    out.ai = r.str();
    std::uint8_t act_raw = r.u8();
    if (act_raw > static_cast<std::uint8_t>(Activity::Down)) return false;
    out.activity = static_cast<Activity>(act_raw);
    out.active_agents = r.u32();
    out.credits_out = r.u8() != 0;
    return r.ok() && r.done();
}

store::Bytes encode_session_meter_record(const SessionMeter& meter) {
    store::Writer w;
    w.u8(1);
    w.u64(meter.session_id);
    w.str(meter.harness);
    w.str(meter.account);
    w.str(meter.model);
    w.u64(meter.context_used);
    w.u64(meter.context_size);
    w.u64(meter.input_tokens);
    w.u64(meter.output_tokens);
    w.u64(meter.cached_read_tokens);
    w.u64(meter.cached_write_tokens);
    w.u32(static_cast<std::uint32_t>(meter.quota_windows.size()));
    for (const QuotaWindow& qw : meter.quota_windows) {
        w.str(qw.label);
        w.u32(static_cast<std::uint32_t>(static_cast<std::int32_t>(qw.remaining_percent)));
        w.u64(qw.resets_in_sec);
    }
    return w.take();
}

bool decode_session_meter_record(store::ByteSpan data, SessionMeter& out) {
    store::Reader r(data);
    if (r.u8() != 1) return false;
    SessionMeter m;
    m.session_id = r.u64();
    m.harness = r.str();
    m.account = r.str();
    m.model = r.str();
    m.context_used = r.u64();
    m.context_size = r.u64();
    m.input_tokens = r.u64();
    m.output_tokens = r.u64();
    m.cached_read_tokens = r.u64();
    m.cached_write_tokens = r.u64();
    const std::uint32_t qw_cnt = r.u32();
    if (!r.ok() || qw_cnt > 128) return false;
    m.quota_windows.reserve(qw_cnt);
    for (std::uint32_t i = 0; i < qw_cnt; ++i) {
        QuotaWindow qw;
        qw.label = r.str();
        const std::int32_t pct = static_cast<std::int32_t>(r.u32());
        if (pct < -1 || pct > 100) return false;
        qw.remaining_percent = static_cast<int>(pct);
        qw.resets_in_sec = r.u64();
        m.quota_windows.push_back(std::move(qw));
    }
    if (!r.ok() || !r.done()) return false;
    out = std::move(m);
    return true;
}

std::optional<SessionCursorRecord> read_replicated_session_cursor(const WindowSync& win, std::uint64_t session_id) {
    auto rec = win.get(kKindSessionCursor, std::to_string(session_id));
    if (!rec.has_value()) return std::nullopt;
    SessionCursorRecord out;
    if (!decode_session_cursor_record(rec->value, out)) return std::nullopt;
    return out;
}

std::optional<SessionMeter> read_replicated_session_meter(const WindowSync& win, std::uint64_t session_id) {
    auto rec = win.get(kKindSessionMeter, std::to_string(session_id));
    if (!rec.has_value()) return std::nullopt;
    SessionMeter out;
    if (!decode_session_meter_record(rec->value, out)) return std::nullopt;
    return out;
}

CursorState replicated_cursor_of(const WindowSync& win,
                                 std::uint64_t session_id,
                                 LinkPhase phase,
                                 std::uint64_t heard_ms_ago,
                                 std::uint32_t* out_active_agents) {
    auto rec = read_replicated_session_cursor(win, session_id);
    if (!rec.has_value()) {
        if (out_active_agents) *out_active_agents = 0;
        return cursor_from(phase, heard_ms_ago, nullptr);
    }
    if (out_active_agents) *out_active_agents = rec->active_agents;
    return with_credits(cursor_from(phase, heard_ms_ago, &rec->activity), rec->credits_out);
}

SessionCursorEngine::SessionCursorEngine(store::Store& store) : store_(store) {}

bool SessionCursorEngine::eager_notes_loaded() const {
    std::lock_guard<std::mutex> g(mu_);
    return ledger_.eager_notes_loaded;
}

void SessionCursorEngine::upsert_wake_unlocked(const WakeRecord& w) {
    for (auto& existing : ledger_.wakes) {
        if (existing.id == w.id) {
            existing = w;
            return;
        }
    }
    ledger_.wakes.push_back(w);
}

void SessionCursorEngine::upsert_own_unlocked(const OwnershipRecord& o) {
    for (auto& existing : ledger_.ownerships) {
        if (existing.id == o.id) {
            existing = o;
            return;
        }
    }
    ledger_.ownerships.push_back(o);
}

void SessionCursorEngine::upsert_ssh_unlocked(const SshJobRecord& j) {
    for (auto& existing : ledger_.ssh_jobs) {
        if (existing.id == j.id) {
            existing = j;
            return;
        }
    }
    ledger_.ssh_jobs.push_back(j);
}

store::Status SessionCursorEngine::flush_session_unlocked(store::Transaction& tx, const SessionActivityInputs& in) {
    const Activity act = compute_activity(in, ledger_);
    SessionCursorRecord rec;
    rec.session_id = in.session_id;
    rec.ai = in.ai;
    rec.activity = act;
    rec.active_agents = compute_active_agents(in, act);
    rec.credits_out = in.credits_out;
    return tx.put(kKindSessionCursor, std::to_string(in.session_id), encode_session_cursor_record(rec));
}

store::Status SessionCursorEngine::flush_ai_cursors_unlocked(store::Transaction& tx, const std::string& ai) {
    for (const auto& [sid, sess] : sessions_) {
        (void)sid;
        if (sess.ai == ai) {
            store::Status s = flush_session_unlocked(tx, sess);
            if (!s.is_ok()) return s;
        }
    }
    return store::Status::ok();
}

Status SessionCursorEngine::flush_all_cursors_unlocked() {
    auto st = store_.transact([&](store::Transaction& tx) {
        for (const auto& [sid, sess] : sessions_) {
            (void)sid;
            auto put_s = flush_session_unlocked(tx, sess);
            if (!put_s.is_ok()) return put_s;
        }
        return store::Status::ok();
    });
    return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
}

Status SessionCursorEngine::open(bool reset_ephemeral) {
    std::lock_guard<std::mutex> g(mu_);
    ledger_ = PendingWaitLedger{};
    sessions_.clear();
    meters_.clear();

    const auto recs = store_.list(kKindSessionWaits);
    for (const auto& r : recs) {
        if (r.key.rfind("meta/primary/", 0) == 0) {
            store::Reader rd(r.value);
            std::uint64_t psid = rd.u64();
            if (!rd.ok() || !rd.done()) return Status::make(Code::Failed, "corrupt primary_session record");
            ledger_.primary_sessions[r.key.substr(13)] = psid;
        } else if (r.key.rfind("sess/", 0) == 0) {
            SessionActivityInputs in;
            if (!decode_session_inputs(r.value, in)) return Status::make(Code::Failed, "corrupt session record");
            if (reset_ephemeral) {
                in.open_turn = false;
                in.driver_starting = false;
                in.harness_busy = false;
                in.child_agents = 0;
                in.turn_errored = false;
                in.crashed = false;
            }
            ledger_.open_sessions.insert(in.session_id);
            sessions_[in.session_id] = std::move(in);
        } else if (r.key.rfind("wake/", 0) == 0) {
            WakeRecord wk;
            if (!decode_wake(r.value, wk)) return Status::make(Code::Failed, "corrupt wake record");
            upsert_wake_unlocked(wk);
        } else if (r.key.rfind("own/", 0) == 0) {
            OwnershipRecord o;
            if (!decode_own(r.value, o)) return Status::make(Code::Failed, "corrupt ownership record");
            upsert_own_unlocked(o);
        } else if (r.key.rfind("ssh/", 0) == 0) {
            SshJobRecord j;
            if (!decode_ssh(r.value, j)) return Status::make(Code::Failed, "corrupt ssh job record");
            upsert_ssh_unlocked(j);
        }
    }
    const auto meter_recs = store_.list(kKindSessionMeter);
    for (const auto& r : meter_recs) {
        SessionMeter m;
        if (!decode_session_meter_record(r.value, m)) return Status::make(Code::Failed, "corrupt session_meter record");
        meters_[m.session_id] = std::move(m);
    }
    ledger_.eager_notes_loaded = true;

    if (reset_ephemeral && !sessions_.empty()) {
        auto st = store_.transact([&](store::Transaction& tx) {
            for (const auto& [sid, sess] : sessions_) {
                auto ps = tx.put(kKindSessionWaits, session_key(sid), encode_session_inputs(sess));
                if (!ps.is_ok()) return ps;
                auto cs = flush_session_unlocked(tx, sess);
                if (!cs.is_ok()) return cs;
            }
            return store::Status::ok();
        });
        return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
    }
    return flush_all_cursors_unlocked();
}

Status SessionCursorEngine::register_session(const std::string& ai, std::uint64_t session_id, bool is_primary) {
    if (ai.empty() || session_id == 0) return Status::make(Code::Refused, "invalid ai or session_id");
    std::lock_guard<std::mutex> g(mu_);
    ledger_.open_sessions.insert(session_id);
    bool write_primary = is_primary;
    if (is_primary || ledger_.primary_sessions.find(ai) == ledger_.primary_sessions.end()) {
        ledger_.primary_sessions[ai] = session_id;
        write_primary = true;
    }
    SessionActivityInputs& sess = sessions_[session_id];
    sess.session_id = session_id;
    sess.ai = ai;

    auto st = store_.transact([&](store::Transaction& tx) {
        if (write_primary) {
            store::Writer pw;
            pw.u64(ledger_.primary_sessions[ai]);
            auto ps = tx.put(kKindSessionWaits, primary_key(ai), pw.take());
            if (!ps.is_ok()) return ps;
        }
        auto ss = tx.put(kKindSessionWaits, session_key(session_id), encode_session_inputs(sess));
        if (!ss.is_ok()) return ss;
        return flush_ai_cursors_unlocked(tx, ai);
    });
    return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
}

Status SessionCursorEngine::close_session(std::uint64_t session_id) {
    std::lock_guard<std::mutex> g(mu_);
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::make(Code::NotFound, "unknown session");
    const std::string ai = it->second.ai;
    sessions_.erase(it);
    ledger_.open_sessions.erase(session_id);

    auto st = store_.transact([&](store::Transaction& tx) {
        auto ds = tx.erase(kKindSessionWaits, session_key(session_id));
        if (!ds.is_ok()) return ds;
        auto dc = tx.erase(kKindSessionCursor, std::to_string(session_id));
        if (!dc.is_ok()) return dc;
        return flush_ai_cursors_unlocked(tx, ai);
    });
    return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
}

Status SessionCursorEngine::set_session_state(const SessionActivityInputs& in) {
    if (in.session_id == 0 || in.ai.empty()) return Status::make(Code::Refused, "invalid session");
    std::lock_guard<std::mutex> g(mu_);
    ledger_.open_sessions.insert(in.session_id);
    if (ledger_.primary_sessions.find(in.ai) == ledger_.primary_sessions.end()) {
        ledger_.primary_sessions[in.ai] = in.session_id;
    }
    sessions_[in.session_id] = in;

    auto st = store_.transact([&](store::Transaction& tx) {
        auto ss = tx.put(kKindSessionWaits, session_key(in.session_id), encode_session_inputs(in));
        if (!ss.is_ok()) return ss;
        return flush_session_unlocked(tx, in);
    });
    return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
}

Status SessionCursorEngine::set_session_meter(const SessionMeter& meter) {
    if (meter.session_id == 0) return Status::make(Code::Refused, "invalid session_id for meter");
    std::lock_guard<std::mutex> g(mu_);
    meters_[meter.session_id] = meter;
    auto st = store_.transact([&](store::Transaction& tx) {
        return tx.put(kKindSessionMeter, std::to_string(meter.session_id), encode_session_meter_record(meter));
    });
    return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
}

std::optional<SessionMeter> SessionCursorEngine::meter_for(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = meters_.find(session_id);
    if (it == meters_.end()) return std::nullopt;
    return it->second;
}

Status SessionCursorEngine::schedule_wake(const WakeRecord& wake) {
    if (wake.id.empty() || wake.to.empty()) return Status::make(Code::Refused, "invalid wake");
    std::lock_guard<std::mutex> g(mu_);
    upsert_wake_unlocked(wake);
    auto st = store_.transact([&](store::Transaction& tx) {
        auto ps = tx.put(kKindSessionWaits, wake_key(wake.id), encode_wake(wake));
        if (!ps.is_ok()) return ps;
        return flush_ai_cursors_unlocked(tx, wake.to);
    });
    return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
}

Status SessionCursorEngine::set_wake_retry(const std::string& wake_id, bool retry_pending) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto& wk : ledger_.wakes) {
        if (wk.id == wake_id) {
            wk.retry_pending = retry_pending;
            auto st = store_.transact([&](store::Transaction& tx) {
                auto ps = tx.put(kKindSessionWaits, wake_key(wk.id), encode_wake(wk));
                if (!ps.is_ok()) return ps;
                return flush_ai_cursors_unlocked(tx, wk.to);
            });
            return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
        }
    }
    return Status::make(Code::NotFound, "unknown wake_id");
}

Status SessionCursorEngine::mark_wake_delivered(const std::string& wake_id) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto& wk : ledger_.wakes) {
        if (wk.id == wake_id) {
            wk.delivered = true;
            wk.retry_pending = false;
            auto st = store_.transact([&](store::Transaction& tx) {
                auto ps = tx.put(kKindSessionWaits, wake_key(wk.id), encode_wake(wk));
                if (!ps.is_ok()) return ps;
                return flush_ai_cursors_unlocked(tx, wk.to);
            });
            return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
        }
    }
    return Status::make(Code::NotFound, "unknown wake_id");
}

Status SessionCursorEngine::declare_ownership(const OwnershipRecord& own) {
    if (own.id.empty() || own.ai.empty()) return Status::make(Code::Refused, "invalid ownership");
    std::lock_guard<std::mutex> g(mu_);
    upsert_own_unlocked(own);
    auto st = store_.transact([&](store::Transaction& tx) {
        auto ps = tx.put(kKindSessionWaits, own_key(own.id), encode_own(own));
        if (!ps.is_ok()) return ps;
        return flush_ai_cursors_unlocked(tx, own.ai);
    });
    return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
}

Status SessionCursorEngine::release_ownership(const std::string& own_id) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto& o : ledger_.ownerships) {
        if (o.id == own_id) {
            o.released = true;
            auto st = store_.transact([&](store::Transaction& tx) {
                auto ps = tx.put(kKindSessionWaits, own_key(o.id), encode_own(o));
                if (!ps.is_ok()) return ps;
                return flush_ai_cursors_unlocked(tx, o.ai);
            });
            return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
        }
    }
    return Status::make(Code::NotFound, "unknown own_id");
}

Status SessionCursorEngine::start_ssh_job(const SshJobRecord& job) {
    if (job.id.empty() || job.session == 0) return Status::make(Code::Refused, "invalid ssh job");
    std::lock_guard<std::mutex> g(mu_);
    upsert_ssh_unlocked(job);
    auto st = store_.transact([&](store::Transaction& tx) {
        auto ps = tx.put(kKindSessionWaits, ssh_key(job.id), encode_ssh(job));
        if (!ps.is_ok()) return ps;
        auto it = sessions_.find(job.session);
        if (it != sessions_.end()) return flush_session_unlocked(tx, it->second);
        return store::Status::ok();
    });
    return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
}

Status SessionCursorEngine::finish_ssh_job(const std::string& job_id) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto& j : ledger_.ssh_jobs) {
        if (j.id == job_id) {
            j.finished = true;
            auto st = store_.transact([&](store::Transaction& tx) {
                auto ps = tx.put(kKindSessionWaits, ssh_key(j.id), encode_ssh(j));
                if (!ps.is_ok()) return ps;
                auto it = sessions_.find(j.session);
                if (it != sessions_.end()) return flush_session_unlocked(tx, it->second);
                return store::Status::ok();
            });
            return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
        }
    }
    return Status::make(Code::NotFound, "unknown job_id");
}

Status SessionCursorEngine::collect_ssh_job(const std::string& job_id) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto& j : ledger_.ssh_jobs) {
        if (j.id == job_id) {
            j.finished = true;
            j.collected = true;
            auto st = store_.transact([&](store::Transaction& tx) {
                auto ps = tx.put(kKindSessionWaits, ssh_key(j.id), encode_ssh(j));
                if (!ps.is_ok()) return ps;
                auto it = sessions_.find(j.session);
                if (it != sessions_.end()) return flush_session_unlocked(tx, it->second);
                return store::Status::ok();
            });
            return st.is_ok() ? Status::ok() : Status::make(Code::Failed, st.message());
        }
    }
    return Status::make(Code::NotFound, "unknown job_id");
}

Activity SessionCursorEngine::activity_for(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Activity::Idle;
    return compute_activity(it->second, ledger_);
}

CursorState SessionCursorEngine::cursor_for(std::uint64_t session_id,
                                            LinkPhase phase,
                                            std::uint64_t heard_ms_ago) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return cursor_from(phase, heard_ms_ago, nullptr);
    return compute_cursor_state(phase, heard_ms_ago, it->second, ledger_, true);
}

std::optional<SessionCursorRecord> SessionCursorEngine::record_for(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return std::nullopt;
    const Activity act = compute_activity(it->second, ledger_);
    return SessionCursorRecord{it->second.session_id, it->second.ai, act,
                               compute_active_agents(it->second, act), it->second.credits_out};
}

Status SessionCursorEngine::save_handover(store::Bytes& out) const {
    std::lock_guard<std::mutex> g(mu_);
    store::Writer w;
    w.u32(kCursorHandoverMagic);
    w.u8(ledger_.eager_notes_loaded ? 1u : 0u);
    w.u32(static_cast<std::uint32_t>(ledger_.primary_sessions.size()));
    for (const auto& [ai, psid] : ledger_.primary_sessions) {
        w.str(ai);
        w.u64(psid);
    }
    w.u32(static_cast<std::uint32_t>(ledger_.open_sessions.size()));
    for (std::uint64_t sid : ledger_.open_sessions) w.u64(sid);
    w.u32(static_cast<std::uint32_t>(ledger_.wakes.size()));
    for (const auto& wk : ledger_.wakes) w.bytes(encode_wake(wk));
    w.u32(static_cast<std::uint32_t>(ledger_.ownerships.size()));
    for (const auto& o : ledger_.ownerships) w.bytes(encode_own(o));
    w.u32(static_cast<std::uint32_t>(ledger_.ssh_jobs.size()));
    for (const auto& j : ledger_.ssh_jobs) w.bytes(encode_ssh(j));
    w.u32(static_cast<std::uint32_t>(sessions_.size()));
    for (const auto& [sid, s] : sessions_) {
        (void)sid;
        w.bytes(encode_session_inputs(s));
    }
    w.u32(store::crc32c(w.out()));
    out = w.take();
    return Status::ok();
}

Status SessionCursorEngine::restore_handover(store::ByteSpan data) {
    if (data.size() < 8) return Status::make(Code::Refused, "cursor handover too short");
    std::size_t body_len = data.size() - 4;
    if (store::crc32c(data.subspan(0, body_len)) != store::get_u32(data.data() + body_len)) {
        return Status::make(Code::Failed, "cursor handover CRC mismatch");
    }
    store::Reader r(data.subspan(0, body_len));
    if (r.u32() != kCursorHandoverMagic) return Status::make(Code::Refused, "bad cursor handover magic");
    PendingWaitLedger next_ledger;
    next_ledger.eager_notes_loaded = r.u8() != 0;
    std::uint32_t pc = r.u32();
    for (std::uint32_t i = 0; i < pc && r.ok(); ++i) {
        std::string ai = r.str();
        std::uint64_t psid = r.u64();
        next_ledger.primary_sessions[std::move(ai)] = psid;
    }
    std::uint32_t oc = r.u32();
    for (std::uint32_t i = 0; i < oc && r.ok(); ++i) next_ledger.open_sessions.insert(r.u64());
    std::uint32_t wc = r.u32();
    for (std::uint32_t i = 0; i < wc && r.ok(); ++i) {
        WakeRecord wk;
        auto bs = r.span_bytes();
        if (!decode_wake(bs, wk)) return Status::make(Code::Failed, "corrupt wake in handover");
        next_ledger.wakes.push_back(std::move(wk));
    }
    std::uint32_t owc = r.u32();
    for (std::uint32_t i = 0; i < owc && r.ok(); ++i) {
        OwnershipRecord o;
        auto bs = r.span_bytes();
        if (!decode_own(bs, o)) return Status::make(Code::Failed, "corrupt ownership in handover");
        next_ledger.ownerships.push_back(std::move(o));
    }
    std::uint32_t sc = r.u32();
    for (std::uint32_t i = 0; i < sc && r.ok(); ++i) {
        SshJobRecord j;
        auto bs = r.span_bytes();
        if (!decode_ssh(bs, j)) return Status::make(Code::Failed, "corrupt ssh job in handover");
        next_ledger.ssh_jobs.push_back(std::move(j));
    }
    std::map<std::uint64_t, SessionActivityInputs> next_sessions;
    std::uint32_t sessc = r.u32();
    for (std::uint32_t i = 0; i < sessc && r.ok(); ++i) {
        SessionActivityInputs in;
        auto bs = r.span_bytes();
        if (!decode_session_inputs(bs, in)) return Status::make(Code::Failed, "corrupt session in handover");
        next_sessions[in.session_id] = std::move(in);
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "corrupt cursor handover");

    std::lock_guard<std::mutex> g(mu_);
    ledger_ = std::move(next_ledger);
    sessions_ = std::move(next_sessions);
    return flush_all_cursors_unlocked();
}

}  // namespace nexus::app::sync
