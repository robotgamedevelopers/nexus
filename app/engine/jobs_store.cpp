#include "app/engine/jobs_store.h"

#include "app/starlark/json_lite.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;
using core::platform::Code;
using core::platform::Status;

constexpr const char* kKindEnded = "jobs_ended";
constexpr const char* kKindRecord = "jobs_record";
constexpr const char* kKindTimer = "jobs_timer";
constexpr const char* kKindOwned = "jobs_owned";
constexpr const char* kKindReserve = "jobs_reserve";
constexpr const char* kKindSshEnded = "jobs_ssh_ended";

Status from_store_status(const store::Status& st) {
    if (st.is_ok()) return Status{};
    return Status{Code::os, 0, "A2 store error: " + st.message()};
}

store::Bytes to_bytes(const std::string& s) {
    return store::Bytes(s.begin(), s.end());
}

Status store_put(store::Store& store, const std::string& kind, const std::string& key, const std::string& json) {
    return from_store_status(store.transact([&](store::Transaction& tx) {
        return tx.put(kind, key, to_bytes(json));
    }));
}

Status store_erase(store::Store& store, const std::string& kind, const std::string& key) {
    const store::Status st = store.transact([&](store::Transaction& tx) {
        return tx.erase(kind, key);
    });
    if (!st.is_ok() && st.code() != store::Status::Code::NotFound) return from_store_status(st);
    return Status{};
}

bool parse_record_obj(const store::Record& rec, jl::JsonObject& out) {
    const std::string raw(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
    jl::JsonValue v;
    std::string err;
    if (!jl::parse_json(raw, v, err) || !v.as_object()) return false;
    out = *v.as_object();
    return true;
}

std::string get_str(const jl::JsonObject& o, const char* k, const std::string& def = {}) {
    const auto it = o.find(k);
    if (it == o.end()) return def;
    if (const auto* s = it->second.as_string()) return *s;
    return def;
}

bool get_bool(const jl::JsonObject& o, const char* k, bool def = false) {
    const auto it = o.find(k);
    if (it == o.end()) return def;
    if (const auto* b = std::get_if<bool>(&it->second.data)) return *b;
    return def;
}

std::int64_t get_i64(const jl::JsonObject& o, const char* k, std::int64_t def = 0) {
    const auto it = o.find(k);
    if (it == o.end()) return def;
    if (const auto* i = std::get_if<std::int64_t>(&it->second.data)) return *i;
    if (std::holds_alternative<std::uint64_t>(it->second.data)) return INT64_MAX;  // above INT64_MAX: not the default
    if (const auto* d = std::get_if<double>(&it->second.data)) return static_cast<std::int64_t>(*d);
    return def;
}

std::uint64_t get_u64(const jl::JsonObject& o, const char* k, std::uint64_t def = 0) {
    const std::int64_t v = get_i64(o, k, static_cast<std::int64_t>(def));
    return v >= 0 ? static_cast<std::uint64_t>(v) : def;
}

jl::JsonArray encode_str_vec(const std::vector<std::string>& xs) {
    jl::JsonArray a;
    a.reserve(xs.size());
    for (const auto& x : xs) a.emplace_back(x);
    return a;
}

std::vector<std::string> decode_str_vec(const jl::JsonObject& o, const char* k) {
    std::vector<std::string> out;
    const auto it = o.find(k);
    if (it == o.end() || !it->second.as_array()) return out;
    for (const auto& item : *it->second.as_array()) {
        if (const auto* s = item.as_string()) out.push_back(*s);
    }
    return out;
}

jl::JsonValue encode_ended_line(const jobs::EndedWorkLine& l) {
    jl::JsonObject o;
    o["label"] = jl::JsonValue(l.label);
    o["pid"] = jl::JsonValue(l.pid);
    o["outcome"] = jl::JsonValue(static_cast<std::int64_t>(l.outcome));
    o["at_unix"] = jl::JsonValue(l.at_unix);
    o["verified_at_unix"] = jl::JsonValue(l.verified_at_unix);
    o["is_update"] = jl::JsonValue(l.is_update);
    o["detail"] = jl::JsonValue(l.detail);
    return jl::JsonValue(std::move(o));
}

bool decode_ended_line(const jl::JsonValue& v, jobs::EndedWorkLine& out) {
    const auto* o = v.as_object();
    if (!o) return false;
    out.label = get_str(*o, "label");
    out.pid = get_i64(*o, "pid");
    const std::int64_t oc = get_i64(*o, "outcome", static_cast<std::int64_t>(jobs::EndedOutcome::ended));
    if (oc >= 1 && oc <= 5) out.outcome = static_cast<jobs::EndedOutcome>(oc);
    out.at_unix = get_i64(*o, "at_unix");
    out.verified_at_unix = get_i64(*o, "verified_at_unix");
    out.is_update = get_bool(*o, "is_update");
    out.detail = get_str(*o, "detail");
    return true;
}

jl::JsonArray encode_ended_lines(const std::vector<jobs::EndedWorkLine>& xs) {
    jl::JsonArray a;
    a.reserve(xs.size());
    for (const auto& x : xs) a.push_back(encode_ended_line(x));
    return a;
}

std::vector<jobs::EndedWorkLine> decode_ended_lines(const jl::JsonObject& o, const char* k) {
    std::vector<jobs::EndedWorkLine> out;
    const auto it = o.find(k);
    if (it == o.end() || !it->second.as_array()) return out;
    for (const auto& item : *it->second.as_array()) {
        jobs::EndedWorkLine l;
        if (decode_ended_line(item, l)) out.push_back(std::move(l));
    }
    return out;
}

Status put_meta_next_id(store::Store& store, const char* kind, std::uint64_t next_id) {
    jl::JsonObject o;
    o["next_id"] = jl::JsonValue(static_cast<std::int64_t>(next_id));
    return store_put(store, kind, "__meta__", jl::json_dump(jl::JsonValue(std::move(o))));
}

std::uint64_t load_meta_next_id(const store::Store& store, const char* kind) {
    const auto rec = store.get(kind, "__meta__");
    if (!rec.has_value()) return 1;
    jl::JsonObject o;
    if (!parse_record_obj(*rec, o)) return 1;
    const std::uint64_t n = get_u64(o, "next_id", 1);
    return n > 0 ? n : 1;
}

}  // namespace

// ---- A2EndedWorkStore ----

Status A2EndedWorkStore::load_all(std::vector<jobs::EndedSessionState>& out) {
    out.clear();
    for (const auto& rec : store_.list(kKindEnded)) {
        jl::JsonObject o;
        if (!parse_record_obj(rec, o)) continue;
        jobs::EndedSessionState st;
        st.session_id = get_str(o, "session_id", rec.key);
        st.live = get_bool(o, "live");
        st.next_notice_seq = get_u64(o, "next_notice_seq", 1);
        st.active_notice_id = get_u64(o, "active_notice_id", 0);
        st.carried_notice_id = get_u64(o, "carried_notice_id", 0);
        st.arrived = get_bool(o, "arrived");
        st.repeated = get_bool(o, "repeated");
        st.pending_lines = decode_ended_lines(o, "pending_lines");
        st.job_receipts = decode_str_vec(o, "job_receipts");
        st.updates = decode_ended_lines(o, "updates");
        st.later_updates = decode_ended_lines(o, "later_updates");
        st.overflow_count = static_cast<std::size_t>(get_u64(o, "overflow_count", 0));
        out.push_back(std::move(st));
    }
    return Status{};
}

Status A2EndedWorkStore::upsert(const jobs::EndedSessionState& st) {
    jl::JsonObject o;
    o["session_id"] = jl::JsonValue(st.session_id);
    o["live"] = jl::JsonValue(st.live);
    o["next_notice_seq"] = jl::JsonValue(static_cast<std::int64_t>(st.next_notice_seq));
    o["active_notice_id"] = jl::JsonValue(static_cast<std::int64_t>(st.active_notice_id));
    o["carried_notice_id"] = jl::JsonValue(static_cast<std::int64_t>(st.carried_notice_id));
    o["arrived"] = jl::JsonValue(st.arrived);
    o["repeated"] = jl::JsonValue(st.repeated);
    o["pending_lines"] = jl::JsonValue(encode_ended_lines(st.pending_lines));
    o["job_receipts"] = jl::JsonValue(encode_str_vec(st.job_receipts));
    o["updates"] = jl::JsonValue(encode_ended_lines(st.updates));
    o["later_updates"] = jl::JsonValue(encode_ended_lines(st.later_updates));
    o["overflow_count"] = jl::JsonValue(static_cast<std::int64_t>(st.overflow_count));
    return store_put(store_, kKindEnded, st.session_id, jl::json_dump(jl::JsonValue(std::move(o))));
}

// ---- A2JobStore ----

Status A2JobStore::load(std::uint64_t& next_id, std::vector<jobs::JobRecord>& records) {
    records.clear();
    next_id = load_meta_next_id(store_, kKindRecord);
    for (const auto& rec : store_.list(kKindRecord, "j/")) {
        jl::JsonObject o;
        if (!parse_record_obj(rec, o)) continue;
        jobs::JobRecord jr;
        jr.id = get_u64(o, "id", 0);
        jr.held_id = get_u64(o, "held_id", 0);
        jr.held_token = get_str(o, "held_token");
        jr.pid = get_i64(o, "pid", 0);
        jr.proc_start_time = get_u64(o, "proc_start_time", 0);
        jr.pgid = get_i64(o, "pgid", 0);
        jr.started_unix = get_i64(o, "started_unix", 0);
        jr.ended_unix = get_i64(o, "ended_unix", 0);
        jr.principal = get_str(o, "principal");
        jr.name = get_str(o, "name");
        jr.session_id = get_str(o, "session_id");
        jr.wall.admin_unwalled = get_bool(o, "wall_admin_unwalled");
        jr.wall.profile_id = get_str(o, "wall_profile_id");
        jr.wall.rw_paths = decode_str_vec(o, "wall_rw_paths");
        jr.wall.ro_paths = decode_str_vec(o, "wall_ro_paths");
        jr.wall.allow_network = get_bool(o, "wall_allow_network");
        const std::int64_t js = get_i64(o, "state", static_cast<std::int64_t>(jobs::JobState::running));
        if (js >= 1 && js <= 5) jr.state = static_cast<jobs::JobState>(js);
        jr.report_pending = get_bool(o, "report_pending");
        jr.has_exit_status = get_bool(o, "has_exit_status");
        jr.exit_status.signaled = get_bool(o, "exit_signaled");
        jr.exit_status.code = static_cast<int>(get_i64(o, "exit_code", 0));
        jr.log_file_path = get_str(o, "log_file_path");
        if (jr.id >= next_id) next_id = jr.id + 1;
        records.push_back(std::move(jr));
    }
    return Status{};
}

Status A2JobStore::save_next_id(std::uint64_t next_id) {
    return put_meta_next_id(store_, kKindRecord, next_id);
}

Status A2JobStore::upsert(const jobs::JobRecord& jr) {
    jl::JsonObject o;
    o["id"] = jl::JsonValue(static_cast<std::int64_t>(jr.id));
    o["held_id"] = jl::JsonValue(static_cast<std::int64_t>(jr.held_id));
    o["held_token"] = jl::JsonValue(jr.held_token);
    o["pid"] = jl::JsonValue(jr.pid);
    o["proc_start_time"] = jl::JsonValue(static_cast<std::int64_t>(jr.proc_start_time));
    o["pgid"] = jl::JsonValue(jr.pgid);
    o["started_unix"] = jl::JsonValue(jr.started_unix);
    o["ended_unix"] = jl::JsonValue(jr.ended_unix);
    o["principal"] = jl::JsonValue(jr.principal);
    o["name"] = jl::JsonValue(jr.name);
    o["session_id"] = jl::JsonValue(jr.session_id);
    o["wall_admin_unwalled"] = jl::JsonValue(jr.wall.admin_unwalled);
    o["wall_profile_id"] = jl::JsonValue(jr.wall.profile_id);
    o["wall_rw_paths"] = jl::JsonValue(encode_str_vec(jr.wall.rw_paths));
    o["wall_ro_paths"] = jl::JsonValue(encode_str_vec(jr.wall.ro_paths));
    o["wall_allow_network"] = jl::JsonValue(jr.wall.allow_network);
    o["state"] = jl::JsonValue(static_cast<std::int64_t>(jr.state));
    o["report_pending"] = jl::JsonValue(jr.report_pending);
    o["has_exit_status"] = jl::JsonValue(jr.has_exit_status);
    o["exit_signaled"] = jl::JsonValue(jr.exit_status.signaled);
    o["exit_code"] = jl::JsonValue(static_cast<std::int64_t>(jr.exit_status.code));
    o["log_file_path"] = jl::JsonValue(jr.log_file_path);
    return store_put(store_, kKindRecord, "j/" + std::to_string(jr.id), jl::json_dump(jl::JsonValue(std::move(o))));
}

// ---- A2TimerStore ----

Status A2TimerStore::load(std::uint64_t& next_id, std::vector<jobs::TimerEntry>& timers,
                          std::vector<jobs::TimerReceipt>& receipts) {
    timers.clear();
    receipts.clear();
    next_id = load_meta_next_id(store_, kKindTimer);
    for (const auto& rec : store_.list(kKindTimer, "t/")) {
        jl::JsonObject o;
        if (!parse_record_obj(rec, o)) continue;
        jobs::TimerEntry t;
        t.id = get_u64(o, "id", 0);
        t.owner = get_str(o, "owner");
        t.key = get_str(o, "key");
        t.target = get_str(o, "target");
        t.message = get_str(o, "message");
        t.start_unix = get_i64(o, "start_unix", 0);
        t.period_seconds = get_i64(o, "period_seconds", 0);
        t.next_due_unix = get_i64(o, "next_due_unix", 0);
        t.cancelled = get_bool(o, "cancelled");
        t.replaced = get_bool(o, "replaced");
        if (t.id >= next_id) next_id = t.id + 1;
        timers.push_back(std::move(t));
    }
    for (const auto& rec : store_.list(kKindTimer, "r/")) {
        jl::JsonObject o;
        if (!parse_record_obj(rec, o)) continue;
        jobs::TimerReceipt r;
        r.timer_id = get_u64(o, "timer_id", 0);
        r.due_unix = get_i64(o, "due_unix", 0);
        receipts.push_back(r);
    }
    return Status{};
}

Status A2TimerStore::save_meta(std::uint64_t next_id) {
    return put_meta_next_id(store_, kKindTimer, next_id);
}

Status A2TimerStore::upsert_timer(const jobs::TimerEntry& t) {
    jl::JsonObject o;
    o["id"] = jl::JsonValue(static_cast<std::int64_t>(t.id));
    o["owner"] = jl::JsonValue(t.owner);
    o["key"] = jl::JsonValue(t.key);
    o["target"] = jl::JsonValue(t.target);
    o["message"] = jl::JsonValue(t.message);
    o["start_unix"] = jl::JsonValue(t.start_unix);
    o["period_seconds"] = jl::JsonValue(t.period_seconds);
    o["next_due_unix"] = jl::JsonValue(t.next_due_unix);
    o["cancelled"] = jl::JsonValue(t.cancelled);
    o["replaced"] = jl::JsonValue(t.replaced);
    return store_put(store_, kKindTimer, "t/" + std::to_string(t.id), jl::json_dump(jl::JsonValue(std::move(o))));
}

Status A2TimerStore::record_receipt(const jobs::TimerReceipt& r) {
    jl::JsonObject o;
    o["timer_id"] = jl::JsonValue(static_cast<std::int64_t>(r.timer_id));
    o["due_unix"] = jl::JsonValue(r.due_unix);
    const std::string key = "r/" + std::to_string(r.timer_id) + ":" + std::to_string(r.due_unix);
    return store_put(store_, kKindTimer, key, jl::json_dump(jl::JsonValue(std::move(o))));
}

// ---- A2OwnedStore ----

Status A2OwnedStore::load(std::uint64_t& next_id, std::vector<jobs::OwnedEntry>& entries) {
    entries.clear();
    next_id = load_meta_next_id(store_, kKindOwned);
    for (const auto& rec : store_.list(kKindOwned, "e/")) {
        jl::JsonObject o;
        if (!parse_record_obj(rec, o)) continue;
        jobs::OwnedEntry e;
        e.id = get_str(o, "id");
        e.owner = get_str(o, "owner");
        e.what = get_str(o, "what");
        e.declared_unix = get_i64(o, "declared_unix", 0);
        e.until_unix = get_i64(o, "until_unix", 0);
        e.how_to_stop = get_str(o, "how_to_stop");
        e.ssh_host = get_str(o, "ssh_host");
        e.ssh_job = get_str(o, "ssh_job");
        e.past_until = get_bool(o, "past_until");
        e.origin = get_str(o, "origin");
        e.session = static_cast<std::uint64_t>(get_i64(o, "session", 0));
        entries.push_back(std::move(e));
    }
    return Status{};
}

Status A2OwnedStore::save_meta(std::uint64_t next_id) {
    return put_meta_next_id(store_, kKindOwned, next_id);
}

Status A2OwnedStore::upsert(const jobs::OwnedEntry& e) {
    jl::JsonObject o;
    o["id"] = jl::JsonValue(e.id);
    o["owner"] = jl::JsonValue(e.owner);
    o["what"] = jl::JsonValue(e.what);
    o["declared_unix"] = jl::JsonValue(e.declared_unix);
    o["until_unix"] = jl::JsonValue(e.until_unix);
    o["how_to_stop"] = jl::JsonValue(e.how_to_stop);
    o["ssh_host"] = jl::JsonValue(e.ssh_host);
    o["ssh_job"] = jl::JsonValue(e.ssh_job);
    o["past_until"] = jl::JsonValue(e.past_until);
    // Written only when set, so the AI's own entries keep the record they always had.
    if (!e.origin.empty()) o["origin"] = jl::JsonValue(e.origin);
    if (e.session != 0) o["session"] = jl::JsonValue(static_cast<std::int64_t>(e.session));
    return store_put(store_, kKindOwned, "e/" + e.owner + "/" + e.id, jl::json_dump(jl::JsonValue(std::move(o))));
}

Status A2OwnedStore::remove(const std::string& owner, const std::string& id) {
    return store_erase(store_, kKindOwned, "e/" + owner + "/" + id);
}

// ---- A2ReserveStore ----

Status A2ReserveStore::load(int& capacity, std::vector<jobs::ReserveLease>& leases) {
    capacity = 1;
    leases.clear();
    const auto rec = store_.get(kKindReserve, "state");
    if (!rec.has_value()) return Status{};
    jl::JsonObject o;
    if (!parse_record_obj(*rec, o)) return Status{};
    capacity = static_cast<int>(get_i64(o, "capacity", 1));
    if (capacity < 1) capacity = 1;
    const auto it = o.find("leases");
    if (it != o.end() && it->second.as_array()) {
        for (const auto& item : *it->second.as_array()) {
            const auto* lo = item.as_object();
            if (!lo) continue;
            jobs::ReserveLease l;
            l.owner = get_str(*lo, "owner");
            l.token = get_str(*lo, "token");
            l.expires_unix = get_i64(*lo, "expires_unix", 0);
            l.slots = static_cast<int>(get_i64(*lo, "slots", 1));
            l.exclusive = get_bool(*lo, "exclusive");
            l.job = get_bool(*lo, "job");
            leases.push_back(std::move(l));
        }
    }
    return Status{};
}

Status A2ReserveStore::save(int capacity, const std::vector<jobs::ReserveLease>& leases) {
    jl::JsonObject o;
    o["capacity"] = jl::JsonValue(static_cast<std::int64_t>(capacity));
    jl::JsonArray arr;
    arr.reserve(leases.size());
    for (const auto& l : leases) {
        jl::JsonObject lo;
        lo["owner"] = jl::JsonValue(l.owner);
        lo["token"] = jl::JsonValue(l.token);
        lo["expires_unix"] = jl::JsonValue(l.expires_unix);
        lo["slots"] = jl::JsonValue(static_cast<std::int64_t>(l.slots));
        lo["exclusive"] = jl::JsonValue(l.exclusive);
        lo["job"] = jl::JsonValue(l.job);
        arr.emplace_back(std::move(lo));
    }
    o["leases"] = jl::JsonValue(std::move(arr));
    return store_put(store_, kKindReserve, "state", jl::json_dump(jl::JsonValue(std::move(o))));
}

std::map<std::string, std::vector<std::string>> load_ended_ssh_jobs(store::Store& store) {
    std::map<std::string, std::vector<std::string>> out;
    for (const auto& rec : store.list(kKindSshEnded)) {
        jl::JsonObject o;
        if (!parse_record_obj(rec, o)) continue;
        const auto it = o.find("lines");
        if (it == o.end() || !it->second.as_array()) continue;
        std::vector<std::string>& lines = out[rec.key];
        for (const auto& item : *it->second.as_array()) {
            if (const auto* line = item.as_string()) lines.push_back(*line);
        }
    }
    return out;
}

Status save_ended_ssh_jobs(store::Store& store, const std::string& ai, const std::vector<std::string>& lines) {
    if (lines.empty()) return store_erase(store, kKindSshEnded, ai);
    jl::JsonArray arr;
    for (const std::string& line : lines) arr.emplace_back(line);
    jl::JsonObject o;
    o["lines"] = jl::JsonValue(std::move(arr));
    return store_put(store, kKindSshEnded, ai, jl::json_dump(jl::JsonValue(std::move(o))));
}

// ---- StoredOwnedWork ----

namespace {

std::string utc_of(std::int64_t unix_seconds) {
    // Days to a date in the proleptic Gregorian calendar (the inverse of jobs/ledger.cpp's days_from_civil).
    const std::int64_t days = unix_seconds / 86400, rest = unix_seconds % 86400;  // never negative: until is after now
    const std::int64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const std::int64_t month = mp < 10 ? mp + 3 : mp - 9, year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    char text[96];
    std::snprintf(text, sizeof text, "%04lld-%02lld-%02lldT%02lld:%02lld:%02lldZ", static_cast<long long>(year),
                  static_cast<long long>(month), static_cast<long long>(doy - (153 * mp + 2) / 5 + 1),
                  static_cast<long long>(rest / 3600), static_cast<long long>(rest / 60 % 60), static_cast<long long>(rest % 60));
    return text;
}

}  // namespace

bool StoredOwnedWork::declare(const std::string& ai_name, const std::string& what, const std::string& until,
                              const std::string& how_to_stop, std::string& out_id, std::string& why,
                              std::uint64_t session) {
    if (stopped_ && stopped_(ai_name)) {
        why = "Declare from a live nexus session, after its last turn and not while it is being stopped.";
        return false;
    }
    const std::int64_t now = clock_.now_seconds();
    constexpr std::int64_t kMostAhead = 7 * 24 * 3600;  // for a time from now, as v1 src/sync/ledger.cpp:157-165
    std::int64_t until_unix = 0;
    if (!until.empty() && (!jobs::parse_until_spec(until, now, until_unix).ok() || until_unix <= now ||
                           (until.front() == '+' && until_unix - now > kMostAhead))) {
        why = "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.";
        return false;
    }
    jobs::OwnedEntry made;
    // `made` is filled once the store has it: what fails after that is the audit's line, not the declaration.
    if (const Status st = ledger_.declare(ai_name, what, until, how_to_stop, made, {}, session); !st.ok() && made.id.empty()) {
        why = "It was not kept: " + st.what;
        return false;
    }
    out_id = made.id;
    return true;
}

bool StoredOwnedWork::declare_ssh_job(const std::string& ai_name, const std::string& what, const std::string& how_to_stop,
                                      const std::string& host, const std::string& job, std::string& out_id, std::string& why,
                                      std::uint64_t session) {
    (void)how_to_stop;  // the ledger's own words for a job are the same
    if (stopped_ && stopped_(ai_name)) {
        why = "Declare from a live nexus session, after its last turn and not while it is being stopped.";
        return false;
    }
    const std::string bare = "nexus_ssh job " + job + " on " + host + ": ";
    jobs::OwnedEntry made;
    const Status st = ledger_.note_ssh_job_started(
        ai_name, host, job, what.size() > bare.size() ? what.substr(bare.size()) : std::string(), made, session);
    if (!st.ok() && made.id.empty()) {
        why = "It was not kept: " + st.what;
        return false;
    }
    out_id = made.id;
    return true;
}

bool StoredOwnedWork::release(const std::string& ai_name, const std::string& id, std::string& why) {
    for (const jobs::OwnedEntry& e : ledger_.list(ai_name)) {
        if (e.id != id) continue;
        if (!e.origin.empty()) {
            why = id + " is a claim nexus made for you; it goes when that work ends.";
            return false;
        }
        const Status st = ledger_.release(ai_name, id);
        const auto left = ledger_.list(ai_name);
        const bool gone = std::none_of(left.begin(), left.end(), [&id](const jobs::OwnedEntry& o) { return o.id == id; });
        if (!gone) why = "It was not released: " + st.what;
        return gone;
    }
    why = "No declaration " + id + " of yours. nexus_own list shows what you hold.";
    return false;
}

namespace {

std::string due_line(const jobs::OwnedEntry& e) {
    return e.id + " (" + e.what + ") is past its until time, " + utc_of(e.until_unix) +
           ": release it with nexus_own release, or declare it again with a later until.";
}

}  // namespace

std::vector<std::string> StoredOwnedWork::due(const std::string& ai_name) const {
    std::vector<std::string> out;
    for (const jobs::OwnedEntry& e : ledger_.list(ai_name)) {
        if (!e.past_until) continue;
        std::string line = due_line(e);
        if (asked_.count(ai_name + ":" + line) == 0) out.push_back(std::move(line));
    }
    return out;
}

void StoredOwnedWork::asked(const std::string& ai_name, const std::vector<std::string>& lines) {
    for (const std::string& line : due(ai_name)) {
        if (std::find(lines.begin(), lines.end(), line) != lines.end()) asked_.insert(ai_name + ":" + line);
    }
}

std::vector<broker::OwnedWorkItem> StoredOwnedWork::list(const std::string& ai_name) {
    std::vector<broker::OwnedWorkItem> out;
    std::vector<jobs::OwnedEntry> entries = ledger_.list(ai_name);
    // Oldest first, as v1: the store gives its rows by the text of their keys, own-10 before own-2.
    std::stable_sort(entries.begin(), entries.end(), [](const jobs::OwnedEntry& a, const jobs::OwnedEntry& b) {
        return a.id.size() != b.id.size() ? a.id.size() < b.id.size() : a.id < b.id;
    });
    for (const jobs::OwnedEntry& e : entries) {
        const auto at = [](std::int64_t unix_seconds) { return unix_seconds > 0 ? utc_of(unix_seconds) : std::string(); };
        out.push_back(broker::OwnedWorkItem{e.id, e.owner, e.what, at(e.until_unix), e.how_to_stop, at(e.declared_unix),
                                            e.past_until});
    }
    return out;
}

}  // namespace nexus::app::engine
