#include "app/engine/jobs_store.h"

#include "app/starlark/json_lite.h"

#include <cstdint>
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
    if (!l.text.empty()) o["text"] = jl::JsonValue(l.text);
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
    out.text = get_str(*o, "text");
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
        st.repeated_by_driver_end = get_bool(o, "repeated_by_driver_end");
        st.pending_lines = decode_ended_lines(o, "pending_lines");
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
    o["repeated_by_driver_end"] = jl::JsonValue(st.repeated_by_driver_end);
    o["pending_lines"] = jl::JsonValue(encode_ended_lines(st.pending_lines));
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
        e.released = get_bool(o, "released");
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
    o["released"] = jl::JsonValue(e.released);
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

// ---- A6OwnedWorkHost ----

namespace {

broker::OwnedWorkItem item_of(const jobs::OwnedEntry& e) {
    broker::OwnedWorkItem it;
    it.id = e.id;
    it.ai_name = e.owner;
    it.what = e.what;
    it.how_to_stop = e.how_to_stop;
    it.declared_unix = e.declared_unix;
    it.until_unix = e.until_unix;
    it.past_until = e.past_until;
    return it;
}

}  // namespace

bool A6OwnedWorkHost::declare(const std::string& ai_name, const std::string& what, const std::string& until,
                              const std::string& how_to_stop, broker::OwnedWorkItem& out, std::string& why) {
    std::lock_guard<std::mutex> g(*mu_);
    jobs::OwnedEntry e;
    const Status st = ledger_.declare(ai_name, what, until, how_to_stop, e);
    if (st.ok()) {
        out = item_of(e);
        return true;
    }
    // In v1's words (Hub::ledgerAsk).
    if (st.code == Code::busy) {
        why = "You hold " + std::to_string(ledger_.list(ai_name).size()) +
              " declarations, the most there may be; release one first (nexus_own list shows them).";
    } else if (st.what.rfind("until", 0) == 0) {
        why = "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.";
    } else if (st.what.find("how_to_stop") != std::string::npos) {
        why = "Give how_to_stop as one line of at most " + std::to_string(jobs::kMaxOwnedHowToStopBytes) + " bytes.";
    } else if (st.what.find("what") != std::string::npos) {
        why = "Say what you own in what: one line of at most " + std::to_string(jobs::kMaxOwnedWhatBytes) + " bytes.";
    } else {
        why = "It was not kept: " + st.what;
    }
    return false;
}

bool A6OwnedWorkHost::release(const std::string& ai_name, const std::string& id, broker::OwnedWorkItem& released,
                              std::string& why) {
    std::lock_guard<std::mutex> g(*mu_);
    broker::OwnedWorkItem held;
    for (const auto& e : ledger_.list(ai_name)) {
        if (e.id == id) held = item_of(e);
    }
    const Status st = ledger_.release(ai_name, id);
    if (st.ok()) {
        released = held;
        return true;
    }
    if (st.code == Code::exists) {     // v1: an answer, not an error
        released.id = id;
        released.was_released = true;
        return true;
    }
    if (st.code == Code::not_found) {
        why = "No declaration " + id + " of yours. nexus_own list shows what you hold.";
    } else {
        why = "It was not released: " + st.what;
    }
    return false;
}

std::string A6OwnedWorkHost::presence_line(const std::string& ai_name) {
    if (presence_) {
        std::string line = presence_(ai_name);
        if (!line.empty()) return line;
    }
    return "on duty";
}

std::vector<broker::OwnedWorkItem> A6OwnedWorkHost::list(const std::string& ai_name) {
    std::lock_guard<std::mutex> g(*mu_);
    std::vector<broker::OwnedWorkItem> out;
    for (const auto& e : ledger_.list(ai_name)) out.push_back(item_of(e));
    return out;
}

std::vector<broker::EndedWorkNotice> A6OwnedWorkHost::ended_work(const std::string& ai_name) {
    std::vector<broker::EndedWorkNotice> out;
    if (ended_ == nullptr || !belongs_) return out;
    std::lock_guard<std::mutex> g(*mu_);
    for (const auto& st : ended_->all()) {
        if (!belongs_(st.session_id, ai_name)) continue;
        broker::EndedWorkNotice n;
        bool has = false;
        if (!ended_->pending_notice(st.session_id, n.id, n.lines, has).ok() || !has) continue;
        n.conversation = st.session_id;
        out.push_back(std::move(n));
    }
    return out;
}

std::vector<broker::EndedWorkNotice> A6OwnedWorkHost::release_ended_work(const std::string& ai_name,
                                                                        std::uint64_t notice_id, std::string& why) {
    std::vector<broker::EndedWorkNotice> out;
    if (ended_ == nullptr || !belongs_ || notice_id == 0) return out;
    std::lock_guard<std::mutex> g(*mu_);
    for (const auto& st : ended_->all()) {
        if (!belongs_(st.session_id, ai_name)) continue;
        broker::EndedWorkNotice n;
        const Status rs = ended_->release_notice(st.session_id, notice_id, n.lines);
        if (!rs.ok()) {
            if (out.empty()) why = "It was not released: " + rs.what;
            break;
        }
        if (n.lines.empty()) continue;
        n.id = notice_id;
        n.conversation = st.session_id;
        out.push_back(std::move(n));
    }
    return out;
}

}  // namespace nexus::app::engine
