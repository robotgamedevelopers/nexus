#include "sync.h"

#include "common/stop_rule.h"

#include <algorithm>
#include <cmath>

namespace nexus::app::sync {
namespace {

inline constexpr std::uint32_t kCursorHandoverMagic = 0x43535953u;  // "SYSC"
inline constexpr std::uint32_t kCursorHandoverExtV2 = 0x56324558u;  // "V2EX"

std::string primary_key(const std::string& ai) { return "meta/primary/" + ai; }
std::string session_key(std::uint64_t sid) { return "sess/" + std::to_string(sid); }
std::string wake_key(const std::string& id) { return "wake/" + id; }
std::string own_key(const std::string& id) { return "own/" + id; }
std::string ssh_key(const std::string& id) { return "ssh/" + id; }
std::string credits_key(const std::string& account) { return "credits/" + account; }

store::Bytes encode_session_inputs(const SessionActivityInputs& in) {
    store::Writer w;
    w.u8(in.account.empty() ? 1u : 2u);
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
    if (in.stopped) flags |= 1u << 13;
    w.u16(flags);
    w.u32(std::min(in.child_agents, kMaxChildAgents));
    w.str(in.goal);
    if (!in.account.empty()) w.str(in.account);
    return w.take();
}

bool decode_session_inputs(store::ByteSpan data, SessionActivityInputs& out) {
    store::Reader r(data);
    const std::uint8_t ver = r.u8();
    if (ver != 1u && ver != 2u) return false;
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
    out.stopped = (flags & (1u << 13)) != 0;
    out.child_agents = std::min(r.u32(), kMaxChildAgents);
    out.goal = r.str();
    out.account = (ver >= 2u) ? r.str() : std::string{};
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

// A nexus_ssh job of this session still running: work that runs, shown at work even while the AI is stopped.
bool has_running_job(const SessionActivityInputs& in, const PendingWaitLedger& ledger) noexcept {
    for (const auto& job : ledger.ssh_jobs) {
        if (job.session == in.session_id && !job.finished) return true;
    }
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
    // Never a closed session: a primary that is not open (closed, or a stale record) wakes nothing.
    return open_sessions.count(primary_session) > 0 ? primary_session : 0;
}

bool has_active_trying(const SessionActivityInputs& in) noexcept {
    if (in.held) return false;
    if (in.open_turn || in.harness_busy || in.child_agents > 0) return true;
    if (in.broken_config || in.crashed || in.turn_errored || in.model_limit_pending) return false;
    // Stopped by the person: only what runs tries; what waits may not open a turn (stop_rule.h opensByItself).
    if (!stop_rule::opensByItself(in.stopped)) return in.driver_starting;
    return in.driver_starting || (in.recovery_owed && !in.credits_out) ||
           in.queued_prompts || in.queued_continuations || in.queued_wakeable_bus;
}

bool has_pending_wait(const SessionActivityInputs& in, const PendingWaitLedger& ledger) noexcept {
    if (in.open_turn || in.driver_starting || in.harness_busy || in.child_agents > 0) return true;
    if (!stop_rule::opensByItself(in.stopped)) return has_running_job(in, ledger);
    if (in.recovery_owed && !in.credits_out) return true;
    if (in.queued_prompts || in.queued_continuations || in.queued_wakeable_bus) return true;
    return has_external_wait(in, ledger);
}

Activity compute_activity(const SessionActivityInputs& in, const PendingWaitLedger& ledger) noexcept {
    if (in.held) return Activity::Down;
    if (in.open_turn || in.harness_busy) return Activity::Busy;
    if (in.child_agents > 0) return Activity::Working;
    if (in.broken_config || in.crashed || in.turn_errored || in.model_limit_pending) return Activity::Down;
    // Stopped by the person (stop_rule.h pendingShowsWork; v1 #1295, models/StopGrey.tla PendingShows): what runs
    // shows at work, a starting driver and a nexus_ssh job that runs (Glenn, 2026-12-10: "if an AI is waiting on a
    // process or some job actively, they should stay blue"); what only waits (queued prompts and mail, a recovery,
    // wakes, declarations, a goal, an uncollected job) does not: the pip is grey, waiting for the person's prompt.
    if (!stop_rule::opensByItself(in.stopped)) {
        if (in.driver_starting) return Activity::Busy;
        return has_running_job(in, ledger) ? Activity::Working : Activity::Idle;
    }
    if (in.driver_starting || (in.recovery_owed && !in.credits_out) ||
        in.queued_prompts || in.queued_continuations || in.queued_wakeable_bus) {
        return Activity::Busy;
    }
    // v1.0.44 (453d6804): passive session waits (self-wakes, wake retries, nexus_own, ssh jobs, /goal) show Working
    // only while credits are available, yielding to Idle + Out of credits bubble when out of credits.
    if (!in.credits_out && has_external_wait(in, ledger)) return Activity::Working;
    return Activity::Idle;
}

std::uint32_t compute_active_agents(const SessionActivityInputs& in, Activity act) noexcept {
    if (act != Activity::Busy && act != Activity::Working) return 0;
    const std::uint32_t clamped_children = std::min(in.child_agents, kMaxChildAgents);
    return std::max<std::uint32_t>(1u, clamped_children + (in.open_turn ? 1u : 0u));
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
        case CursorState::Idle: return CursorState::None;
        case CursorState::None:
        case CursorState::Busy:
        case CursorState::Working:
        case CursorState::Down:
        case CursorState::Lost:
            return state;
    }
    return state;
}

bool shows_out_of_credits(CursorState state, bool credits_out) noexcept {
    return credits_out && state != CursorState::Busy && state != CursorState::Working;
}

CursorLook cursor_look(CursorState state) noexcept {
    switch (state) {
        case CursorState::Busy:
        case CursorState::Working: return CursorLook::Pulse;
        case CursorState::Idle: return CursorLook::Grey;
        case CursorState::Down: return CursorLook::Red;
        case CursorState::Lost: return CursorLook::Outline;
        case CursorState::None: return CursorLook::None;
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
    w.u32(std::min(rec.active_agents, kMaxActiveAgents));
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
    out.active_agents = std::min(r.u32(), kMaxActiveAgents);
    out.credits_out = r.u8() != 0;
    return r.ok() && r.done();
}

store::Bytes encode_session_agents_record(const SessionAgentsRecord& rec) {
    store::Writer w;
    w.u8(1u);
    w.u64(rec.session_id);
    w.str(rec.harness);
    w.str(rec.parent_model);
    w.str(rec.parent_effort);
    w.u32(std::min(rec.total_agents, kMaxActiveAgents));
    w.u32(std::min(rec.child_count, kMaxChildAgents));
    const std::size_t n = std::min(rec.children.size(), kMaxChildLabels);
    w.u32(static_cast<std::uint32_t>(n));
    for (std::size_t i = 0; i < n; ++i) {
        w.str(rec.children[i].label);
        w.str(rec.children[i].model);
        w.str(rec.children[i].effort);
    }
    return w.take();
}

bool decode_session_agents_record(store::ByteSpan data, SessionAgentsRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    out.session_id = r.u64();
    out.harness = r.str();
    out.parent_model = r.str();
    out.parent_effort = r.str();
    out.total_agents = std::min(r.u32(), kMaxActiveAgents);
    out.child_count = std::min(r.u32(), kMaxChildAgents);
    const std::uint32_t n = r.u32();
    if (!r.ok() || n > kMaxChildLabels || n > r.remaining() / 12u) return false;
    out.children.clear();
    out.children.reserve(n);
    for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
        ChildAgentRun ch;
        ch.label = r.str();
        ch.model = r.str();
        ch.effort = r.str();
        out.children.push_back(std::move(ch));
    }
    return r.ok() && r.done();
}

store::Bytes encode_session_meter_record(const SessionMeter& meter) {
    store::Writer w;
    w.u8(2);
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
    w.u8(meter.has_cost ? 1u : 0u);
    w.u64(meter.has_cost ? meter.cost_ten_thousandths : 0u);
    return w.take();
}

bool decode_session_meter_record(store::ByteSpan data, SessionMeter& out) {
    store::Reader r(data);
    const std::uint8_t format = r.u8();
    if (format != 1 && format != 2) return false;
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
    if (format >= 2) {
        const std::uint8_t has_cost = r.u8();
        if (has_cost > 1u) return false;
        m.has_cost = has_cost == 1u;
        m.cost_ten_thousandths = r.u64();
        if (!m.has_cost && m.cost_ten_thousandths != 0) return false;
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

std::vector<SessionCursorRecord> read_replicated_live_sessions(const WindowSync& win, std::string_view ai) {
    std::vector<SessionCursorRecord> sessions;
    if (ai.empty()) return sessions;
    for (const auto& rec : win.list(kKindSessionCursor)) {
        SessionCursorRecord session;
        if (!decode_session_cursor_record(rec.value, session) || session.ai != ai ||
            session.session_id == 0 || rec.key != std::to_string(session.session_id)) {
            continue;
        }
        sessions.push_back(std::move(session));
    }
    // Store keys are strings. Compare the numeric creation IDs to order 10 ahead of 2.
    std::sort(sessions.begin(), sessions.end(), [](const auto& left, const auto& right) {
        return left.session_id > right.session_id;
    });
    return sessions;
}

std::optional<SessionAgentsRecord> read_replicated_session_agents(const WindowSync& win, std::uint64_t session_id) {
    auto rec = win.get(kKindSessionAgents, std::to_string(session_id));
    if (!rec.has_value()) return std::nullopt;
    SessionAgentsRecord out;
    if (!decode_session_agents_record(rec->value, out)) return std::nullopt;
    return out;
}

namespace {

std::string_view format_u64_stack(std::uint64_t v, char (&buf)[24]) noexcept {
    char* end = buf + sizeof(buf);
    char* p = end;
    do {
        *--p = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    } while (v != 0);
    return std::string_view(p, static_cast<std::size_t>(end - p));
}

struct FastCursorView {
    Activity activity = Activity::Idle;
    std::uint32_t active_agents = 0;
    bool credits_out = false;
};

bool decode_cursor_fast_cb(store::ByteSpan data, void* raw_ctx) {
    if (data.size() < 1u + 8u + 4u + 1u + 4u + 1u) return false;
    const std::uint8_t* p = data.data();
    if (p[0] != 1u) return false;
    const std::uint32_t ai_len = store::get_u32(p + 9);
    const std::size_t need = 13u + static_cast<std::size_t>(ai_len) + 6u;
    if (data.size() != need) return false;
    const std::uint8_t act_raw = p[13u + ai_len];
    if (act_raw > static_cast<std::uint8_t>(Activity::Down)) return false;
    auto* out = static_cast<FastCursorView*>(raw_ctx);
    out->activity = static_cast<Activity>(act_raw);
    out->active_agents = std::min(store::get_u32(p + 14u + ai_len), kMaxActiveAgents);
    out->credits_out = p[18u + ai_len] != 0;
    return true;
}

}  // namespace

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
    char sid_buf[24];
    const std::string_view sid_sv = format_u64_stack(session_id, sid_buf);
    FastCursorView view;
    if (!win.read_record_span(kKindSessionCursor, sid_sv, &decode_cursor_fast_cb, &view)) {
        if (out_active_agents) *out_active_agents = 0;
        return cursor_from(phase, heard_ms_ago, nullptr);
    }
    if (out_active_agents) *out_active_agents = view.active_agents;
    return with_credits(cursor_from(phase, heard_ms_ago, &view.activity), view.credits_out);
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

namespace {

// Insert or replace the record with the same id (the ledger's lists are keyed by id).
template <class Rec>
void upsert_by_id(std::vector<Rec>& list, const Rec& rec) {
    for (auto& existing : list) {
        if (existing.id == rec.id) {
            existing = rec;
            return;
        }
    }
    list.push_back(rec);
}

template <class Rec>
Rec* find_by_id(std::vector<Rec>& list, const std::string& id) {
    for (auto& existing : list) {
        if (existing.id == id) return &existing;
    }
    return nullptr;
}

}  // namespace

store::Status SessionCursorEngine::flush_session_unlocked(store::Transaction& tx, const SessionActivityInputs& in) {
    return flush_session_unlocked(tx, in, ledger_);
}

store::Status SessionCursorEngine::flush_session_unlocked(store::Transaction& tx, const SessionActivityInputs& in,
                                                          const PendingWaitLedger& ledger) const {
    const Activity act = compute_activity(in, ledger);
    SessionCursorRecord rec;
    rec.session_id = in.session_id;
    rec.ai = in.ai;
    rec.activity = act;
    rec.active_agents = compute_active_agents(in, act);
    rec.credits_out = in.credits_out;
    // Wait changes can affect any tab of this AI, but only changed cursors need
    // a new version. Compare the durable projection, including its schema.
    const auto key = std::to_string(in.session_id);
    auto value = encode_session_cursor_record(rec);
    const auto previous = tx.get(kKindSessionCursor, key);
    if (previous && previous->schema == store::SchemaVersion{} && previous->value == value) {
        return store::Status::ok();
    }
    return tx.put(kKindSessionCursor, key, std::move(value));
}

store::Status SessionCursorEngine::flush_ai_cursors_unlocked(store::Transaction& tx, const std::string& ai) {
    return flush_ai_cursors_unlocked(tx, ai, sessions_, ledger_);
}

store::Status SessionCursorEngine::flush_ai_cursors_unlocked(store::Transaction& tx, const std::string& ai,
                                                             const std::map<std::uint64_t, SessionActivityInputs>& sessions,
                                                             const PendingWaitLedger& ledger) const {
    for (const auto& [sid, sess] : sessions) {
        (void)sid;
        if (sess.ai == ai) {
            store::Status s = flush_session_unlocked(tx, sess, ledger);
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

Status SessionCursorEngine::commit_ledger_unlocked(
    PendingWaitLedger next, const std::function<store::Status(store::Transaction&, const PendingWaitLedger&)>& stage) {
    auto st = store_.transact([&](store::Transaction& tx) { return stage(tx, next); });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    ledger_ = std::move(next);
    return Status::ok();
}

void SessionCursorEngine::apply_credits_book_unlocked(SessionActivityInputs& sess) const {
    if (!sess.account.empty() && ledger_.credits_book.find(sess.account) != ledger_.credits_book.end()) {
        sess.credits_out = true;
    }
}

Status SessionCursorEngine::open(bool reset_ephemeral) {
    std::lock_guard<std::mutex> g(mu_);
    ledger_ = PendingWaitLedger{};
    sessions_.clear();
    meters_.clear();
    agents_.clear();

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
        } else if (r.key.rfind("credits/", 0) == 0) {
            store::Reader rd(r.value);
            const std::uint64_t reset_at = rd.u64();
            if (!rd.ok() || !rd.done()) return Status::make(Code::Failed, "corrupt credits book record");
            const std::string acct = r.key.substr(8);
            if (acct.empty()) return Status::make(Code::Failed, "empty account in credits book");
            ledger_.credits_book[acct] = reset_at;
        }
    }
    const auto meter_recs = store_.list(kKindSessionMeter);
    for (const auto& r : meter_recs) {
        SessionMeter m;
        if (!decode_session_meter_record(r.value, m)) return Status::make(Code::Failed, "corrupt session_meter record");
        meters_[m.session_id] = std::move(m);
    }
    const auto agent_recs = store_.list(kKindSessionAgents);
    for (const auto& ar : agent_recs) {
        SessionAgentsRecord rec;
        if (!decode_session_agents_record(ar.value, rec)) {
            return Status::make(Code::Failed, "corrupt session_agents record");
        }
        if (reset_ephemeral) {
            rec.total_agents = 0;
            rec.child_count = 0;
            rec.children.clear();
        }
        agents_[rec.session_id] = std::move(rec);
    }
    for (auto& [sid, sess] : sessions_) {
        (void)sid;
        apply_credits_book_unlocked(sess);
    }
    // A primary record naming a session with no record (closed before close_session re-picked) is re-picked,
    // and the repair is written so the store agrees with memory.
    std::vector<std::pair<std::string, std::uint64_t>> repaired;  // 0: the primary record is dropped
    const auto stored_primaries = ledger_.primary_sessions;      // put back if the repair's write fails
    for (auto pit = ledger_.primary_sessions.begin(); pit != ledger_.primary_sessions.end();) {
        if (ledger_.open_sessions.count(pit->second) > 0) {
            ++pit;
            continue;
        }
        const std::uint64_t repick = pick_primary_unlocked(pit->first);
        repaired.emplace_back(pit->first, repick);
        if (repick != 0) {
            pit->second = repick;
            ++pit;
        } else {
            pit = ledger_.primary_sessions.erase(pit);
        }
    }
    if (!repaired.empty()) {
        auto rs = store_.transact([&](store::Transaction& tx) {
            for (const auto& [ai, psid] : repaired) {
                if (psid != 0) {
                    store::Writer pw;
                    pw.u64(psid);
                    auto ps = tx.put(kKindSessionWaits, primary_key(ai), pw.take());
                    if (!ps.is_ok()) return ps;
                } else {
                    auto pe = tx.erase(kKindSessionWaits, primary_key(ai));
                    if (!pe.is_ok()) return pe;
                }
            }
            return store::Status::ok();
        });
        if (!rs.is_ok()) {
            ledger_.primary_sessions = stored_primaries;
            return Status::make(Code::Failed, rs.message());
        }
    }
    ledger_.eager_notes_loaded = true;

    if ((reset_ephemeral || !ledger_.credits_book.empty()) && !sessions_.empty()) {
        auto st = store_.transact([&](store::Transaction& tx) {
            for (const auto& [sid, sess] : sessions_) {
                auto ps = tx.put(kKindSessionWaits, session_key(sid), encode_session_inputs(sess));
                if (!ps.is_ok()) return ps;
                auto cs = flush_session_unlocked(tx, sess);
                if (!cs.is_ok()) return cs;
            }
            if (reset_ephemeral) {
                for (const auto& [sid, rec] : agents_) {
                    auto as = tx.put(kKindSessionAgents, std::to_string(sid), encode_session_agents_record(rec));
                    if (!as.is_ok()) return as;
                }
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
    // Commit first (row 3.8, SYNC-2): the registration is made on copies and becomes memory only when it commits. A
    // refused one leaves the session not open, so the engine's is_open gate registers it again, and the primary as stored.
    PendingWaitLedger next_ledger = ledger_;
    auto next_sessions = sessions_;
    next_ledger.open_sessions.insert(session_id);
    bool write_primary = is_primary;
    if (is_primary || next_ledger.primary_sessions.find(ai) == next_ledger.primary_sessions.end()) {
        next_ledger.primary_sessions[ai] = session_id;
        write_primary = true;
    }
    // A new session of an AI the person stopped is stopped too: the stop is the AI's (v1 Hub::stopped), not a tab's.
    bool ai_stopped = false;
    for (const auto& [sid, other] : sessions_) {
        if (sid != session_id && other.ai == ai && ledger_.open_sessions.count(sid) > 0 && other.stopped) ai_stopped = true;
    }
    SessionActivityInputs& sess = next_sessions[session_id];
    sess.session_id = session_id;
    sess.ai = ai;
    if (ai_stopped) sess.stopped = true;

    auto st = store_.transact([&](store::Transaction& tx) {
        if (write_primary) {
            store::Writer pw;
            pw.u64(next_ledger.primary_sessions.at(ai));
            auto ps = tx.put(kKindSessionWaits, primary_key(ai), pw.take());
            if (!ps.is_ok()) return ps;
        }
        auto ss = tx.put(kKindSessionWaits, session_key(session_id), encode_session_inputs(sess));
        if (!ss.is_ok()) return ss;
        return flush_ai_cursors_unlocked(tx, ai, next_sessions, next_ledger);
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    ledger_ = std::move(next_ledger);
    sessions_ = std::move(next_sessions);
    return Status::ok();
}

std::uint64_t SessionCursorEngine::primary_of(const std::string& ai) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = ledger_.primary_sessions.find(ai);
    return it == ledger_.primary_sessions.end() ? 0 : it->second;
}

bool SessionCursorEngine::is_open(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    return ledger_.open_sessions.count(session_id) > 0;
}

std::uint64_t SessionCursorEngine::pick_primary_unlocked(const std::string& ai) const {
    for (const auto& [sid, sess] : sessions_) {
        if (sess.ai == ai && ledger_.open_sessions.count(sid) > 0) return sid; // sessions_ is ordered by id
    }
    return 0;
}

Status SessionCursorEngine::close_session(std::uint64_t session_id) {
    std::lock_guard<std::mutex> g(mu_);
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::make(Code::NotFound, "unknown session");
    const std::string ai = it->second.ai;
    // Memory changes only with a commit: kept here and put back if the transaction fails, so memory and
    // the store never disagree about whether the session is open.
    const SessionActivityInputs saved_session = it->second;
    const auto agents_it = agents_.find(session_id);
    const std::optional<SessionAgentsRecord> saved_agents =
        agents_it == agents_.end() ? std::nullopt : std::optional<SessionAgentsRecord>(agents_it->second);
    const auto meter_it = meters_.find(session_id);
    const std::optional<SessionMeter> saved_meter =
        meter_it == meters_.end() ? std::nullopt : std::optional<SessionMeter>(meter_it->second);
    const auto saved_primaries = ledger_.primary_sessions;
    sessions_.erase(it);
    agents_.erase(session_id);
    meters_.erase(session_id);  // v1 Hub drops a closed session's usage (src/sync/hub.cpp:719)
    ledger_.open_sessions.erase(session_id);
    // The primary never names a closed session: re-pick the AI's lowest open session, or none.
    bool primary_moved = false;
    std::uint64_t new_primary = 0;
    if (auto pit = ledger_.primary_sessions.find(ai); pit != ledger_.primary_sessions.end() && pit->second == session_id) {
        primary_moved = true;
        new_primary = pick_primary_unlocked(ai);
        if (new_primary != 0) {
            pit->second = new_primary;
        } else {
            ledger_.primary_sessions.erase(pit);
        }
    }

    auto st = store_.transact([&](store::Transaction& tx) {
        if (primary_moved) {
            if (new_primary != 0) {
                store::Writer pw;
                pw.u64(new_primary);
                auto ps = tx.put(kKindSessionWaits, primary_key(ai), pw.take());
                if (!ps.is_ok()) return ps;
            } else {
                auto pe = tx.erase(kKindSessionWaits, primary_key(ai));
                if (!pe.is_ok()) return pe;
            }
        }
        auto ds = tx.erase(kKindSessionWaits, session_key(session_id));
        if (!ds.is_ok()) return ds;
        auto dc = tx.erase(kKindSessionCursor, std::to_string(session_id));
        if (!dc.is_ok()) return dc;
        auto da = tx.erase(kKindSessionAgents, std::to_string(session_id));
        if (!da.is_ok()) return da;
        auto dm = tx.erase(kKindSessionMeter, std::to_string(session_id));
        if (!dm.is_ok()) return dm;
        return flush_ai_cursors_unlocked(tx, ai);
    });
    if (!st.is_ok()) {
        sessions_[session_id] = saved_session;
        if (saved_agents) agents_[session_id] = *saved_agents;
        if (saved_meter) meters_[session_id] = *saved_meter;
        ledger_.open_sessions.insert(session_id);
        ledger_.primary_sessions = saved_primaries;
        return Status::make(Code::Failed, st.message());
    }
    return Status::ok();
}

Status SessionCursorEngine::set_session_state(const SessionActivityInputs& in) {
    if (in.session_id == 0 || in.ai.empty()) return Status::make(Code::Refused, "invalid session");
    std::lock_guard<std::mutex> g(mu_);
    // Only register_session opens a session: a state update for one that is not open (closed, or never
    // registered) is refused, never a reopen.
    if (ledger_.open_sessions.count(in.session_id) == 0 || sessions_.count(in.session_id) == 0) {
        return Status::make(Code::NotFound, "session not open; register_session opens it");
    }
    auto ascii_lower_str = [](std::string_view sv) {
        std::string out(sv);
        for (char& ch : out) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        return out;
    };
    const auto& bound_ai = sessions_.at(in.session_id).ai;
    if (ascii_lower_str(bound_ai) != ascii_lower_str(in.ai)) {
        return Status::make(Code::Refused, "session belongs to another AI");
    }
    SessionActivityInputs clamped = in;
    clamped.ai = bound_ai;
    clamped.child_agents = std::min(in.child_agents, kMaxChildAgents);
    // The stop has one writer here (blank_slate, prompted_by_person): a state update never sets or clears it.
    clamped.stopped = sessions_.at(in.session_id).stopped;
    apply_credits_book_unlocked(clamped);

    // Commit first (row 3.8, SYNC-3): the new state becomes memory only when it commits, so a refused one is never
    // published by a later commit for a sibling tab, read by inputs_for or carried in a handover.
    auto st = store_.transact([&](store::Transaction& tx) {
        auto ss = tx.put(kKindSessionWaits, session_key(clamped.session_id), encode_session_inputs(clamped));
        if (!ss.is_ok()) return ss;
        return flush_session_unlocked(tx, clamped);
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    sessions_[clamped.session_id] = std::move(clamped);
    return Status::ok();
}

Status SessionCursorEngine::blank_slate(const std::string& ai) {
    if (ai.empty()) return Status::make(Code::Refused, "empty ai");
    std::lock_guard<std::mutex> g(mu_);
    // The cursor's half of the person's stop (v1 Hub::blankSlate): every open session of the AI stopped, every wake it
    // set for itself gone, every declaration of its released; a running nexus_ssh job is left (nexus_ssh has no verb
    // that stops one) and shows at work while it runs. Commit first (row 3.8, SYNC-7): made on copies, memory only
    // when it commits.
    PendingWaitLedger next_ledger = ledger_;
    auto next_sessions = sessions_;
    std::vector<WakeRecord> wakes_put;
    for (auto& wk : next_ledger.wakes) {
        if (!wk.delivered && wk.author == ai && wk.to == ai) {
            wk.delivered = true;
            wk.retry_pending = false;
            wakes_put.push_back(wk);
        }
    }
    std::vector<OwnershipRecord> owns_put;
    for (auto& o : next_ledger.ownerships) {
        if (!o.released && o.ai == ai) {
            o.released = true;
            owns_put.push_back(o);
        }
    }
    std::vector<std::uint64_t> dirty;
    for (auto& [sid, sess] : next_sessions) {
        if (sess.ai == ai && next_ledger.open_sessions.count(sid) > 0) {
            sess.stopped = true;
            dirty.push_back(sid);
        }
    }
    auto st = store_.transact([&](store::Transaction& tx) {
        for (const auto& wk : wakes_put) {
            auto ps = tx.put(kKindSessionWaits, wake_key(wk.id), encode_wake(wk));
            if (!ps.is_ok()) return ps;
        }
        for (const auto& o : owns_put) {
            auto ps = tx.put(kKindSessionWaits, own_key(o.id), encode_own(o));
            if (!ps.is_ok()) return ps;
        }
        for (std::uint64_t sid : dirty) {
            auto ss = tx.put(kKindSessionWaits, session_key(sid), encode_session_inputs(next_sessions.at(sid)));
            if (!ss.is_ok()) return ss;
        }
        return flush_ai_cursors_unlocked(tx, ai, next_sessions, next_ledger);
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    ledger_ = std::move(next_ledger);
    sessions_ = std::move(next_sessions);
    return Status::ok();
}

Status SessionCursorEngine::prompted_by_person(const std::string& ai) {
    if (ai.empty()) return Status::make(Code::Refused, "empty ai");
    std::lock_guard<std::mutex> g(mu_);
    // Commit first (row 3.8, SYNC-7): the stop ends in memory only when its end commits.
    auto next_sessions = sessions_;
    std::vector<std::uint64_t> dirty;
    for (auto& [sid, sess] : next_sessions) {
        if (sess.ai == ai && sess.stopped) {
            sess.stopped = false;
            dirty.push_back(sid);
        }
    }
    if (dirty.empty()) return Status::ok();
    auto st = store_.transact([&](store::Transaction& tx) {
        for (std::uint64_t sid : dirty) {
            auto ss = tx.put(kKindSessionWaits, session_key(sid), encode_session_inputs(next_sessions.at(sid)));
            if (!ss.is_ok()) return ss;
        }
        return flush_ai_cursors_unlocked(tx, ai, next_sessions, ledger_);
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    sessions_ = std::move(next_sessions);
    return Status::ok();
}

bool SessionCursorEngine::stopped(const std::string& ai) const {
    std::lock_guard<std::mutex> g(mu_);
    for (const auto& [sid, sess] : sessions_) {
        if (sess.ai == ai && sess.stopped && ledger_.open_sessions.count(sid) > 0) return true;
    }
    return false;
}

Status SessionCursorEngine::set_account_credits_out(const std::string& account, std::uint64_t reset_at) {
    if (account.empty()) return Status::make(Code::Refused, "empty account");
    std::lock_guard<std::mutex> g(mu_);
    // Commit first (row 3.8, SYNC-8): the book and the sessions change in memory only when the commit succeeds.
    PendingWaitLedger next_ledger = ledger_;
    auto next_sessions = sessions_;
    next_ledger.credits_book[account] = reset_at;
    std::vector<std::uint64_t> dirty;
    for (auto& [sid, sess] : next_sessions) {
        if (sess.account == account && !sess.credits_out) {
            sess.credits_out = true;
            dirty.push_back(sid);
        }
    }
    auto st = store_.transact([&](store::Transaction& tx) {
        store::Writer cw;
        cw.u64(reset_at);
        auto cs = tx.put(kKindSessionWaits, credits_key(account), cw.take());
        if (!cs.is_ok()) return cs;
        for (std::uint64_t sid : dirty) {
            const SessionActivityInputs& sess = next_sessions.at(sid);
            auto ss = tx.put(kKindSessionWaits, session_key(sid), encode_session_inputs(sess));
            if (!ss.is_ok()) return ss;
            auto fs = flush_session_unlocked(tx, sess, next_ledger);
            if (!fs.is_ok()) return fs;
        }
        return store::Status::ok();
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    ledger_ = std::move(next_ledger);
    sessions_ = std::move(next_sessions);
    return Status::ok();
}

std::optional<std::uint64_t> SessionCursorEngine::account_credits_until(const std::string& account) const {
    if (account.empty()) return std::nullopt;
    std::lock_guard<std::mutex> g(mu_);
    auto it = ledger_.credits_book.find(account);
    if (it == ledger_.credits_book.end()) return std::nullopt;
    return it->second;
}

Status SessionCursorEngine::clear_account_credits_out(const std::string& account) {
    if (account.empty()) return Status::ok();
    std::lock_guard<std::mutex> g(mu_);
    // Commit first (row 3.8, SYNC-8), as set_account_credits_out.
    PendingWaitLedger next_ledger = ledger_;
    auto next_sessions = sessions_;
    const bool in_book = next_ledger.credits_book.erase(account) != 0;
    std::vector<std::uint64_t> dirty;
    for (auto& [sid, sess] : next_sessions) {
        if (sess.account == account && sess.credits_out) {
            sess.credits_out = false;
            dirty.push_back(sid);
        }
    }
    if (!in_book && dirty.empty()) return Status::ok();
    auto st = store_.transact([&](store::Transaction& tx) {
        if (in_book) {
            auto ds = tx.erase(kKindSessionWaits, credits_key(account));
            if (!ds.is_ok()) return ds;
        }
        for (std::uint64_t sid : dirty) {
            const SessionActivityInputs& sess = next_sessions.at(sid);
            auto ss = tx.put(kKindSessionWaits, session_key(sid), encode_session_inputs(sess));
            if (!ss.is_ok()) return ss;
            auto fs = flush_session_unlocked(tx, sess, next_ledger);
            if (!fs.is_ok()) return fs;
        }
        return store::Status::ok();
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    ledger_ = std::move(next_ledger);
    sessions_ = std::move(next_sessions);
    return Status::ok();
}

Status SessionCursorEngine::set_session_meter(const SessionMeter& meter) {
    if (meter.session_id == 0) return Status::make(Code::Refused, "invalid session_id for meter");
    std::lock_guard<std::mutex> g(mu_);
    auto st = store_.transact([&](store::Transaction& tx) {
        return tx.put(kKindSessionMeter, std::to_string(meter.session_id), encode_session_meter_record(meter));
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    meters_[meter.session_id] = meter;  // commit first (row 3.8, SYNC-8)
    return Status::ok();
}

std::optional<SessionMeter> SessionCursorEngine::meter_for(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = meters_.find(session_id);
    if (it == meters_.end()) return std::nullopt;
    return it->second;
}

Status SessionCursorEngine::set_session_agents(const SessionAgentsRecord& rec) {
    if (rec.session_id == 0) return Status::make(Code::Refused, "invalid session_id");
    std::lock_guard<std::mutex> g(mu_);
    SessionAgentsRecord norm = rec;
    norm.total_agents = std::min(norm.total_agents, kMaxActiveAgents);
    norm.child_count = std::min(norm.child_count, kMaxChildAgents);
    if (norm.children.size() > kMaxChildLabels) {
        norm.children.resize(kMaxChildLabels);
    }
    auto st = store_.transact([&](store::Transaction& tx) {
        return tx.put(kKindSessionAgents, std::to_string(norm.session_id), encode_session_agents_record(norm));
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    agents_[norm.session_id] = std::move(norm);  // commit first (row 3.8, SYNC-8)
    return Status::ok();
}

Status SessionCursorEngine::clear_session_meter(std::uint64_t session_id) {
    if (session_id == 0) return Status::make(Code::Refused, "invalid session_id for meter");
    std::lock_guard<std::mutex> g(mu_);
    auto st = store_.transact([&](store::Transaction& tx) {
        if (!tx.get(kKindSessionMeter, std::to_string(session_id))) return store::Status::ok();
        return tx.erase(kKindSessionMeter, std::to_string(session_id));
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    meters_.erase(session_id);
    return Status::ok();
}

Status SessionCursorEngine::clear_session_agents(std::uint64_t session_id) {
    if (session_id == 0) return Status::make(Code::Refused, "invalid session_id");
    std::lock_guard<std::mutex> g(mu_);
    auto st = store_.transact([&](store::Transaction& tx) {
        if (!tx.get(kKindSessionAgents, std::to_string(session_id))) return store::Status::ok();
        return tx.erase(kKindSessionAgents, std::to_string(session_id));
    });
    if (!st.is_ok()) return Status::make(Code::Failed, st.message());
    agents_.erase(session_id);
    return Status::ok();
}

std::optional<SessionAgentsRecord> SessionCursorEngine::agents_for(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = agents_.find(session_id);
    if (it == agents_.end()) return std::nullopt;
    return it->second;
}

bool SessionCursorEngine::friend_raw_credits_out(const std::string& ai) const {
    std::lock_guard<std::mutex> g(mu_);
    const std::uint64_t psid = primary_for(ai, 0, ledger_);
    if (psid != 0) {
        auto it = sessions_.find(psid);
        if (it != sessions_.end()) return it->second.credits_out;
    }
    for (const auto& [_, sess] : sessions_) {
        if (sess.ai == ai) return sess.credits_out;
    }
    return false;
}

Status SessionCursorEngine::schedule_wake(const WakeRecord& wake) {
    if (wake.id.empty() || wake.to.empty()) return Status::make(Code::Refused, "invalid wake");
    std::lock_guard<std::mutex> g(mu_);
    // Commit first (row 3.8, SYNC-8): the wait setters stage the cursor from a copy of the ledger with the edit, and
    // the copy becomes memory only when the commit succeeds.
    PendingWaitLedger next = ledger_;
    upsert_by_id(next.wakes, wake);
    return commit_ledger_unlocked(std::move(next), [&](store::Transaction& tx, const PendingWaitLedger& l) {
        auto ps = tx.put(kKindSessionWaits, wake_key(wake.id), encode_wake(wake));
        if (!ps.is_ok()) return ps;
        return flush_ai_cursors_unlocked(tx, wake.to, sessions_, l);
    });
}

Status SessionCursorEngine::set_wake_retry(const std::string& wake_id, bool retry_pending) {
    std::lock_guard<std::mutex> g(mu_);
    PendingWaitLedger next = ledger_;
    WakeRecord* wk = find_by_id(next.wakes, wake_id);
    if (wk == nullptr) return Status::make(Code::NotFound, "unknown wake_id");
    wk->retry_pending = retry_pending;
    const WakeRecord rec = *wk;
    return commit_ledger_unlocked(std::move(next), [&](store::Transaction& tx, const PendingWaitLedger& l) {
        auto ps = tx.put(kKindSessionWaits, wake_key(rec.id), encode_wake(rec));
        if (!ps.is_ok()) return ps;
        return flush_ai_cursors_unlocked(tx, rec.to, sessions_, l);
    });
}

Status SessionCursorEngine::mark_wake_delivered(const std::string& wake_id) {
    std::lock_guard<std::mutex> g(mu_);
    PendingWaitLedger next = ledger_;
    WakeRecord* wk = find_by_id(next.wakes, wake_id);
    if (wk == nullptr) return Status::make(Code::NotFound, "unknown wake_id");
    wk->delivered = true;
    wk->retry_pending = false;
    const WakeRecord rec = *wk;
    return commit_ledger_unlocked(std::move(next), [&](store::Transaction& tx, const PendingWaitLedger& l) {
        auto ps = tx.put(kKindSessionWaits, wake_key(rec.id), encode_wake(rec));
        if (!ps.is_ok()) return ps;
        return flush_ai_cursors_unlocked(tx, rec.to, sessions_, l);
    });
}

Status SessionCursorEngine::declare_ownership(const OwnershipRecord& own) {
    if (own.id.empty() || own.ai.empty()) return Status::make(Code::Refused, "invalid ownership");
    std::lock_guard<std::mutex> g(mu_);
    PendingWaitLedger next = ledger_;
    upsert_by_id(next.ownerships, own);
    return commit_ledger_unlocked(std::move(next), [&](store::Transaction& tx, const PendingWaitLedger& l) {
        auto ps = tx.put(kKindSessionWaits, own_key(own.id), encode_own(own));
        if (!ps.is_ok()) return ps;
        return flush_ai_cursors_unlocked(tx, own.ai, sessions_, l);
    });
}

Status SessionCursorEngine::release_ownership(const std::string& own_id) {
    std::lock_guard<std::mutex> g(mu_);
    PendingWaitLedger next = ledger_;
    OwnershipRecord* o = find_by_id(next.ownerships, own_id);
    if (o == nullptr) return Status::make(Code::NotFound, "unknown own_id");
    o->released = true;
    const OwnershipRecord rec = *o;
    return commit_ledger_unlocked(std::move(next), [&](store::Transaction& tx, const PendingWaitLedger& l) {
        auto ps = tx.put(kKindSessionWaits, own_key(rec.id), encode_own(rec));
        if (!ps.is_ok()) return ps;
        return flush_ai_cursors_unlocked(tx, rec.ai, sessions_, l);
    });
}

Status SessionCursorEngine::start_ssh_job(const SshJobRecord& job) {
    if (job.id.empty() || job.session == 0) return Status::make(Code::Refused, "invalid ssh job");
    std::lock_guard<std::mutex> g(mu_);
    PendingWaitLedger next = ledger_;
    upsert_by_id(next.ssh_jobs, job);
    const SshJobRecord& rec = job;
    return commit_ledger_unlocked(std::move(next), [&](store::Transaction& tx, const PendingWaitLedger& l) {
        auto ps = tx.put(kKindSessionWaits, ssh_key(rec.id), encode_ssh(rec));
        if (!ps.is_ok()) return ps;
        auto it = sessions_.find(rec.session);
        if (it != sessions_.end()) return flush_session_unlocked(tx, it->second, l);
        return store::Status::ok();
    });
}

Status SessionCursorEngine::finish_ssh_job(const std::string& job_id) {
    std::lock_guard<std::mutex> g(mu_);
    PendingWaitLedger next = ledger_;
    SshJobRecord* j = find_by_id(next.ssh_jobs, job_id);
    if (j == nullptr) return Status::make(Code::NotFound, "unknown job_id");
    j->finished = true;
    const SshJobRecord rec = *j;
    return commit_ledger_unlocked(std::move(next), [&](store::Transaction& tx, const PendingWaitLedger& l) {
        auto ps = tx.put(kKindSessionWaits, ssh_key(rec.id), encode_ssh(rec));
        if (!ps.is_ok()) return ps;
        auto it = sessions_.find(rec.session);
        if (it != sessions_.end()) return flush_session_unlocked(tx, it->second, l);
        return store::Status::ok();
    });
}

Status SessionCursorEngine::collect_ssh_job(const std::string& job_id) {
    std::lock_guard<std::mutex> g(mu_);
    PendingWaitLedger next = ledger_;
    SshJobRecord* j = find_by_id(next.ssh_jobs, job_id);
    if (j == nullptr) return Status::make(Code::NotFound, "unknown job_id");
    j->finished = true;
    j->collected = true;
    const SshJobRecord rec = *j;
    return commit_ledger_unlocked(std::move(next), [&](store::Transaction& tx, const PendingWaitLedger& l) {
        auto ps = tx.put(kKindSessionWaits, ssh_key(rec.id), encode_ssh(rec));
        if (!ps.is_ok()) return ps;
        auto it = sessions_.find(rec.session);
        if (it != sessions_.end()) return flush_session_unlocked(tx, it->second, l);
        return store::Status::ok();
    });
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

std::optional<SessionActivityInputs> SessionCursorEngine::inputs_for(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    if (ledger_.open_sessions.count(session_id) == 0) return std::nullopt;
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return std::nullopt;
    return it->second;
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
    if (!ledger_.credits_book.empty() || !agents_.empty()) {
        w.u32(kCursorHandoverExtV2);
        w.u32(static_cast<std::uint32_t>(ledger_.credits_book.size()));
        for (const auto& [acct, until] : ledger_.credits_book) {
            w.str(acct);
            w.u64(until);
        }
        w.u32(static_cast<std::uint32_t>(agents_.size()));
        for (const auto& [sid, rec] : agents_) {
            (void)sid;
            w.bytes(encode_session_agents_record(rec));
        }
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
    if (!r.ok() || sessc > 4096u) return Status::make(Code::Failed, "corrupt cursor handover session count");
    for (std::uint32_t i = 0; i < sessc && r.ok(); ++i) {
        SessionActivityInputs in;
        auto bs = r.span_bytes();
        if (!decode_session_inputs(bs, in)) return Status::make(Code::Failed, "corrupt session in handover");
        next_sessions[in.session_id] = std::move(in);
    }
    std::map<std::uint64_t, SessionAgentsRecord> next_agents;
    if (r.ok() && !r.done()) {
        if (r.u32() != kCursorHandoverExtV2) return Status::make(Code::Failed, "corrupt cursor handover extension");
        const std::uint32_t cb_cnt = r.u32();
        if (!r.ok() || cb_cnt > 4096u) return Status::make(Code::Failed, "corrupt credits book count in handover");
        for (std::uint32_t i = 0; i < cb_cnt && r.ok(); ++i) {
            std::string acct = r.str();
            const std::uint64_t until = r.u64();
            if (acct.empty()) return Status::make(Code::Failed, "empty account in credits book handover");
            next_ledger.credits_book[std::move(acct)] = until;
        }
        const std::uint32_t ag_cnt = r.u32();
        if (!r.ok() || ag_cnt > 4096u) return Status::make(Code::Failed, "corrupt agents count in handover");
        for (std::uint32_t i = 0; i < ag_cnt && r.ok(); ++i) {
            SessionAgentsRecord rec;
            auto bs = r.span_bytes();
            if (!decode_session_agents_record(bs, rec)) return Status::make(Code::Failed, "corrupt agents in handover");
            next_agents[rec.session_id] = std::move(rec);
        }
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "corrupt cursor handover");

    // The store is what the new engine serves (row 3.8, SYNC-4). The handover is the old process's memory: it is
    // checked above (a short, corrupt or foreign one is still refused), but the state is read from the store, as
    // open() reads it, so an edit the store refused, or memory older than the store, never comes back through a swap.
    // Every edit commits before it reaches memory, so in a healthy swap the two are the same; an engine whose store
    // failed stops rather than hand over.
    return open(false);
}


KnightRiderCapMetadata compute_knight_rider_cap(std::uint32_t active_agents,
                                                float row_width_pt,
                                                float cell_width_pt,
                                                float gap_pt) noexcept {
    active_agents = std::min(active_agents, kMaxActiveAgents);
    KnightRiderCapMetadata out;
    out.requested_agents = active_agents;
    const float safe_row = (std::isfinite(row_width_pt) && row_width_pt > 0.0f) ? row_width_pt : 0.0f;
    const float safe_cell = (std::isfinite(cell_width_pt) && cell_width_pt > 0.1f) ? cell_width_pt : 17.3f;
    const float safe_gap = (std::isfinite(gap_pt) && gap_pt >= 0.0f) ? gap_pt : 4.0f;
    out.max_bar_width_pt = 0.5f * safe_row;
    if (active_agents == 0) {
        return out;
    }
    std::uint32_t max_lamps = 1;
    if (out.max_bar_width_pt >= safe_cell) {
        const float extra = (out.max_bar_width_pt - safe_cell) / (safe_cell + safe_gap);
        const auto add = extra > 0.0f ? static_cast<std::uint32_t>(std::floor(extra)) : 0u;
        max_lamps = 1u + std::min<std::uint32_t>(add, 4096u);
    }
    out.rendered_lamps = std::min<std::uint32_t>(active_agents, max_lamps);
    out.overflow_agents = active_agents - out.rendered_lamps;
    out.clipped = out.overflow_agents > 0;
    out.bar_width_pt = static_cast<float>(out.rendered_lamps) * safe_cell +
                       static_cast<float>(out.rendered_lamps - 1u) * safe_gap;
    if (out.max_bar_width_pt >= safe_cell && out.bar_width_pt > out.max_bar_width_pt) {
        out.bar_width_pt = out.max_bar_width_pt;
    }
    return out;
}

KnightRiderCapMetadata replicated_knight_rider_cap(const WindowSync& win,
                                                   std::uint64_t session_id,
                                                   LinkPhase phase,
                                                   std::uint64_t heard_ms_ago,
                                                   float row_width_pt,
                                                   CursorState* out_state) noexcept {
    std::uint32_t active = 0;
    const CursorState st = replicated_cursor_of(win, session_id, phase, heard_ms_ago, &active);
    if (out_state) *out_state = st;
    if (cursor_look(st) != CursorLook::Pulse) {
        return compute_knight_rider_cap(0, row_width_pt);
    }
    return compute_knight_rider_cap(std::max<std::uint32_t>(1u, active), row_width_pt);
}

store::Bytes encode_synced_transcript(std::uint64_t session_id,
                                      std::uint64_t open_turn_id,
                                      const std::vector<SyncedTranscriptEntry>& entries) {
    store::Writer w;
    w.u8(1u);
    w.u64(session_id);
    w.u64(open_turn_id);
    w.u32(static_cast<std::uint32_t>(entries.size()));
    for (const SyncedTranscriptEntry& e : entries) {
        w.u64(e.entry_seq);
        w.u64(e.turn_id);
        w.u8(static_cast<std::uint8_t>(e.kind));
        std::uint8_t flags = 0;
        if (e.sealed) flags |= 1u << 0;
        if (e.continues) flags |= 1u << 1;
        if (e.peer) flags |= 1u << 2;
        w.u8(flags);
        w.str(e.text);
    }
    return w.take();
}

bool decode_synced_transcript(store::ByteSpan data,
                              std::uint64_t& out_session_id,
                              std::uint64_t& out_open_turn_id,
                              std::vector<SyncedTranscriptEntry>& out_entries) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    out_session_id = r.u64();
    out_open_turn_id = r.u64();
    const std::uint32_t count = r.u32();
    if (!r.ok() || count > r.remaining() / 22u) return false;
    out_entries.clear();
    out_entries.reserve(count);
    for (std::uint32_t i = 0; i < count && r.ok(); ++i) {
        SyncedTranscriptEntry e;
        e.entry_seq = r.u64();
        e.turn_id = r.u64();
        const std::uint8_t kr = r.u8();
        if (kr > static_cast<std::uint8_t>(SyncedTranscriptKind::CommandNotice)) return false;
        e.kind = static_cast<SyncedTranscriptKind>(kr);
        const std::uint8_t flags = r.u8();
        e.sealed = (flags & 1u) != 0;
        e.continues = (flags & 2u) != 0;
        e.peer = (flags & 4u) != 0;
        e.text = r.str();
        out_entries.push_back(std::move(e));
    }
    return r.ok() && r.done();
}

namespace {

struct R243ScanCtx {
    std::uint32_t count = 0;
    bool valid = false;
};

bool verify_r243_fast_cb(store::ByteSpan data, void* raw_ctx) {
    auto* ctx = static_cast<R243ScanCtx*>(raw_ctx);
    if (data.size() < 21u) return false;
    const std::uint8_t* p = data.data();
    std::size_t rem = data.size();
    if (p[0] != 1u) return false;
    p += 17u;  // ver(1) + session_id(8) + open_turn_id(8)
    rem -= 17u;
    const std::uint32_t count = store::get_u32(p);
    p += 4u;
    rem -= 4u;
    if (count > rem / 22u) return false;

    std::uint64_t prev_seq = 0;
    std::uint64_t sealed_before_cmd_turn = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (rem < 22u) return false;
        const std::uint64_t seq = static_cast<std::uint64_t>(store::get_u32(p)) |
                                  (static_cast<std::uint64_t>(store::get_u32(p + 4)) << 32);
        const std::uint64_t turn_id = static_cast<std::uint64_t>(store::get_u32(p + 8)) |
                                      (static_cast<std::uint64_t>(store::get_u32(p + 12)) << 32);
        const std::uint8_t kr = p[16];
        const std::uint8_t flags = p[17];
        const std::uint32_t tlen = store::get_u32(p + 18);
        p += 22u;
        rem -= 22u;
        if (rem < tlen || kr > static_cast<std::uint8_t>(SyncedTranscriptKind::CommandNotice)) return false;
        p += tlen;
        rem -= tlen;

        if (seq <= prev_seq) return false;
        prev_seq = seq;

        const bool sealed = (flags & 1u) != 0;
        const bool continues = (flags & 2u) != 0;
        const auto kind = static_cast<SyncedTranscriptKind>(kr);

        // R243 invariant 1: Only the final entry in the timeline may be unsealed; no unsealed AI chunk
        // can ever sit before a CommandNotice or later entry!
        if (!sealed && (i + 1u < count || kind != SyncedTranscriptKind::Ai)) return false;

        if (kind == SyncedTranscriptKind::CommandNotice) {
            if (!sealed) return false;
            if (i > 0) sealed_before_cmd_turn = turn_id;
        } else if (kind == SyncedTranscriptKind::Ai && sealed_before_cmd_turn != 0 &&
                   turn_id == sealed_before_cmd_turn) {
            // R243 invariant 2: Streaming resumed in the same turn after a CommandNotice must mark continues=true.
            if (!continues) return false;
            sealed_before_cmd_turn = 0;
        }
    }
    if (rem != 0) return false;
    ctx->count = count;
    ctx->valid = true;
    return true;
}

}  // namespace

bool verify_replicated_r243_sealed(const WindowSync& win,
                                   std::uint64_t session_id,
                                   std::uint32_t* out_entry_count) noexcept {
    char sid_buf[24];
    const std::string_view sid_sv = format_u64_stack(session_id, sid_buf);
    R243ScanCtx ctx;
    if (!win.read_record_span(kKindSessionTranscript, sid_sv, &verify_r243_fast_cb, &ctx)) {
        if (out_entry_count) *out_entry_count = 0;
        return true;
    }
    if (out_entry_count) *out_entry_count = ctx.count;
    return ctx.valid;
}

SessionTranscriptSequencer::SessionTranscriptSequencer(store::Store& store) : store_(store) {}

store::Status SessionTranscriptSequencer::persist_unlocked(store::Transaction& tx,
                                                           std::uint64_t session_id,
                                                           const SessionState& st) {
    return tx.put(kKindSessionTranscript, std::to_string(session_id),
                  encode_synced_transcript(session_id, st.open_turn_id, st.entries));
}

Status SessionTranscriptSequencer::append_streaming_ai(std::uint64_t session_id,
                                                       std::uint64_t turn_id,
                                                       std::string_view delta) {
    if (session_id == 0 || turn_id == 0) return Status::make(Code::Refused, "invalid session or turn");
    std::lock_guard<std::mutex> g(mu_);
    SessionState& st = states_[session_id];
    if (st.open_turn_id != turn_id) {
        if (!st.entries.empty() && !st.entries.back().sealed) {
            st.entries.back().sealed = true;
        }
        st.open_turn_id = turn_id;
        st.next_chunk_continues = false;
    }
    if (!delta.empty()) {
        if (!st.entries.empty() && !st.entries.back().sealed &&
            st.entries.back().kind == SyncedTranscriptKind::Ai && st.entries.back().turn_id == turn_id) {
            st.entries.back().text.append(delta.data(), delta.size());
        } else {
            SyncedTranscriptEntry e;
            e.entry_seq = st.next_seq++;
            e.turn_id = turn_id;
            e.kind = SyncedTranscriptKind::Ai;
            e.sealed = false;
            e.continues = st.next_chunk_continues;
            e.text.assign(delta.data(), delta.size());
            st.entries.push_back(std::move(e));
            st.next_chunk_continues = false;
        }
    }
    auto res = store_.transact([&](store::Transaction& tx) { return persist_unlocked(tx, session_id, st); });
    return res.is_ok() ? Status::ok() : Status::make(Code::Failed, res.message());
}

Status SessionTranscriptSequencer::seal_growing_text_before_command(std::uint64_t session_id,
                                                                    std::string_view command_notice) {
    if (session_id == 0) return Status::make(Code::Refused, "invalid session_id");
    std::lock_guard<std::mutex> g(mu_);
    SessionState& st = states_[session_id];
    std::uint64_t interrupted_turn = 0;
    if (!st.entries.empty() && !st.entries.back().sealed) {
        st.entries.back().sealed = true;
        interrupted_turn = st.entries.back().turn_id;
        st.next_chunk_continues = true;
    }
    SyncedTranscriptEntry cmd;
    cmd.entry_seq = st.next_seq++;
    cmd.turn_id = interrupted_turn != 0 ? interrupted_turn : st.open_turn_id;
    cmd.kind = SyncedTranscriptKind::CommandNotice;
    cmd.sealed = true;
    cmd.continues = false;
    cmd.text.assign(command_notice.data(), command_notice.size());
    st.entries.push_back(std::move(cmd));

    auto res = store_.transact([&](store::Transaction& tx) { return persist_unlocked(tx, session_id, st); });
    return res.is_ok() ? Status::ok() : Status::make(Code::Failed, res.message());
}

Status SessionTranscriptSequencer::finish_turn(std::uint64_t session_id, std::uint64_t turn_id) {
    if (session_id == 0) return Status::make(Code::Refused, "invalid session_id");
    std::lock_guard<std::mutex> g(mu_);
    SessionState& st = states_[session_id];
    if (turn_id == 0 || st.open_turn_id == turn_id) {
        if (!st.entries.empty() && !st.entries.back().sealed) {
            st.entries.back().sealed = true;
        }
        st.open_turn_id = 0;
        st.next_chunk_continues = false;
    }
    auto res = store_.transact([&](store::Transaction& tx) { return persist_unlocked(tx, session_id, st); });
    return res.is_ok() ? Status::ok() : Status::make(Code::Failed, res.message());
}

std::vector<SyncedTranscriptEntry> SessionTranscriptSequencer::entries_for(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = states_.find(session_id);
    return it == states_.end() ? std::vector<SyncedTranscriptEntry>{} : it->second.entries;
}

}  // namespace nexus::app::sync
