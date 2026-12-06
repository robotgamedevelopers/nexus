// nexus core, layer 3: core record and core config implementation.
#include "record/record.h"
#include <charconv>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string_view>
#include <thread>
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4305)
#endif
#include "CoreRecordTable.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#include "platform/internal.h"

namespace nexus::core::record {

using platform::Code;
using platform::Lock;
namespace wire = nexuscorerecord;

namespace {

constexpr std::size_t kHdr = 16;
Status refuse(Code c, const std::string& w) { return {c, 0, w}; }
bool bad_str(std::initializer_list<std::string_view> ss, bool req = false) {
    for (auto s : ss) if ((req && s.empty()) || s.find('\0') != std::string_view::npos) return true;
    return false;
}
bool put_s(wire::TableWorker& w, wire::TableRef& slot, const std::string& s) { return s.empty() || wire::TableStringEmplace(w, slot, s.data(), static_cast<std::int64_t>(s.size())) != nullptr; }
std::string get_s(const wire::TableRef& ref) { const auto v = wire::TableStringAt(ref); return (v.data && v.length > 0) ? std::string(v.data, static_cast<std::size_t>(v.length)) : std::string{}; }
bool put_b(wire::TableWorker& w, wire::TableRef& slot, const std::vector<std::uint8_t>& b) {
    if (b.empty()) return true;
    auto* p = wire::TableBytesEmplace(w, slot, static_cast<std::int64_t>(b.size()));
    if (p) std::memcpy(p, b.data(), b.size());
    return p != nullptr;
}
std::vector<std::uint8_t> get_b(const wire::TableRef& ref) { const auto v = wire::TableBytesAt(ref); return (v.data && v.length > 0) ? std::vector<std::uint8_t>(v.data, v.data + static_cast<std::size_t>(v.length)) : std::vector<std::uint8_t>{}; }
bool put_build(wire::TableWorker& w, wire::BuildInfo& d, const BuildInfo& s) { d.iface_major = s.iface_major; d.iface_minor = s.iface_minor; d.store_version = s.store_version; d.min_store_version = s.min_store_version; return put_s(w, d.id, s.id) && put_s(w, d.path, s.path); }
BuildInfo get_build(const wire::BuildInfo& s) { return {get_s(s.id), get_s(s.path), s.iface_major, s.iface_minor, s.store_version, s.min_store_version}; }
Status commit(CoreRecord& dst, CoreRecord&& next) { Status s = validate(next); if (s.ok()) dst = std::move(next); return s; }
void add_shun(CoreRecord& rec, const std::string& id, const std::string& reason, std::int64_t at_ms) {
    for (auto& s : rec.shun) if (s.id == id) { s.reason = reason; s.at_ms = at_ms; if (s.count < 0xffffffffu) ++s.count; return; }
    rec.shun.push_back({id, reason, at_ms, 1});
}
template <typename Vec> Status erase_id(Vec& v, const std::string& id, const char* what) {
    if (bad_str({id}, true)) return refuse(Code::invalid, std::string(what) + ": invalid id");
    for (auto it = v.begin(); it != v.end(); ++it) if (it->id == id) { v.erase(it); return {}; }
    return refuse(Code::not_found, std::string(what) + ": '" + id + "' not found");
}
template <typename Vec> bool has_dup_id(const Vec& v) {
    for (std::size_t i = 0; i < v.size(); ++i) for (std::size_t j = i + 1; j < v.size(); ++j) if (v[j].id == v[i].id) return true;
    return false;
}
std::string_view trim_ws(std::string_view s) {
    const auto a = s.find_first_not_of(" \t"); return a == std::string_view::npos ? std::string_view{} : s.substr(a, s.find_last_not_of(" \t") - a + 1);
}
Status acquire_lock_brief(const std::string& path, Lock& lock) {
    Status s; for (int i = 0; i < 40 && (s = Lock::try_acquire(path, lock)).code == Code::busy; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)); return s;
}
Status persist(const std::string& root, const std::function<Status(CoreRecord&)>& fn, const CoreRecord* direct, const WriteOptions& opts) {
    if (bad_str({root}, true) || opts.stop_after_step < 0 || opts.stop_after_step > platform::internal::sync_dir) return refuse(Code::invalid, "record: invalid root or stop_after_step");
    Status s = direct ? validate(*direct) : Status{}; if (!s.ok()) return s;
    Lock lock; if (!(s = platform::durable_make_directory(root)).ok() || !(s = Lock::try_acquire(root + "/record.lock", lock)).ok()) return s;
    CoreRecord rec; std::string bytes; LoadInfo li;
    if (!(direct && opts.allow_corrupt_overwrite && opts.allow_minor_downgrade)) {
        s = platform::read_file(root + "/record", max_record_bytes, bytes);
        if (s.ok()) s = decode(bytes, rec, &li); else if (s.code == Code::not_found) s = {};
        if ((!s.ok() && !(direct && opts.allow_corrupt_overwrite)) || (s.ok() && (li.newer_minor || li.unknown_fields > 0) && !opts.allow_minor_downgrade))
            return s.ok() ? refuse(Code::invalid, "record: newer minor fields present; allow_minor_downgrade required") : s;
    }
    if (direct) rec = *direct; else if (!(s = fn(rec)).ok()) return s;
    return (s = encode(rec, bytes)).ok() ? platform::internal::durable_replace_until(root + "/record", bytes.data(), bytes.size(), opts.stop_after_step, opts.step_seen, opts.step_context) : s;
}

}  // namespace

bool is_shunned(const CoreRecord& rec, const std::string& id) { for (const auto& s : rec.shun) if (!id.empty() && s.id == id) return true; return false; }

Status validate(const CoreRecord& rec) {
    if (rec.handover.size() > max_handover_bytes) return refuse(Code::too_long, "record: handover exceeds 4 MiB limit");
    if (bad_str({rec.last_good.id, rec.last_good.path, rec.probation.previous_last_good, rec.probation.candidate.id, rec.probation.candidate.path})) return refuse(Code::invalid, "record: NUL byte");
    if (has_dup_id(rec.shun) || has_dup_id(rec.held_processes)) return refuse(Code::invalid, "record: duplicate id");
    for (const auto& s : rec.shun) if (bad_str({s.id}, true) || bad_str({s.reason}) || s.id == rec.last_good.id) return refuse(Code::invalid, "record: invalid or forbidden shun entry");
    for (const auto& h : rec.held_processes) if (bad_str({h.id}, true) || bad_str({h.kind, h.tag}) || h.metadata.size() > max_handover_bytes) return refuse(h.metadata.size() > max_handover_bytes ? Code::too_long : Code::invalid, "record: invalid held_process");
    const auto& p = rec.probation;
    if (p.active && (p.candidate.id.empty() || p.candidate.id == rec.last_good.id || is_shunned(rec, p.candidate.id) || p.started_at_ms < 0 || p.deadline_ms < p.started_at_ms || p.previous_last_good != rec.last_good.id)) return refuse(Code::invalid, "record: invalid probation state");
    if (!p.active && (!p.candidate.id.empty() || !p.previous_last_good.empty())) return refuse(Code::invalid, "record: inactive probation has leftover fields");
    return {};
}

Status set_last_good(CoreRecord& rec, const BuildInfo& b) { if (b.id.empty() || rec.probation.active) return refuse(Code::invalid, "set_last_good: empty id or active probation"); CoreRecord n = rec; n.last_good = b; return commit(rec, std::move(n)); }
Status begin_probation(CoreRecord& rec, const BuildInfo& c, std::int64_t s_ms, std::int64_t d_ms) { if (rec.probation.active) return refuse(Code::invalid, "begin_probation: probation already active"); CoreRecord n = rec; n.probation = {true, c, s_ms, d_ms, rec.last_good.id}; return commit(rec, std::move(n)); }
Status begin_probation_for(CoreRecord& rec, const BuildInfo& c, std::int64_t s_ms, std::int64_t dur_ms) { return (s_ms < 0 || dur_ms < 0 || dur_ms > std::numeric_limits<std::int64_t>::max() - s_ms) ? refuse(Code::invalid, "begin_probation_for: duration out of range") : begin_probation(rec, c, s_ms, s_ms + dur_ms); }
Status commit_probation(CoreRecord& rec) { if (!rec.probation.active) return refuse(Code::invalid, "commit_probation: no active probation"); CoreRecord n = rec; n.last_good = n.probation.candidate; n.probation = {}; return commit(rec, std::move(n)); }
Status rollback_probation(CoreRecord& rec, const std::string& reason, std::int64_t at_ms) { if (!rec.probation.active) return refuse(Code::invalid, "rollback_probation: no active probation"); CoreRecord n = rec; add_shun(n, n.probation.candidate.id, reason, at_ms); n.probation = {}; return commit(rec, std::move(n)); }
Status shun_build(CoreRecord& rec, const std::string& id, const std::string& reason, std::int64_t at_ms) { if (rec.probation.active && id == rec.probation.candidate.id) return refuse(Code::invalid, "shun_build: roll back active candidate instead"); CoreRecord n = rec; add_shun(n, id, reason, at_ms); return commit(rec, std::move(n)); }
Status unshun_build(CoreRecord& rec, const std::string& id) { return erase_id(rec.shun, id, "unshun_build"); }
Status upsert_held(CoreRecord& rec, const HeldProcess& proc) {
    CoreRecord n = rec; bool found = false;
    for (auto& h : n.held_processes) if (h.id == proc.id) { h = proc; found = true; break; }
    if (!found) n.held_processes.push_back(proc);
    return commit(rec, std::move(n));
}
Status remove_held(CoreRecord& rec, const std::string& id) { return erase_id(rec.held_processes, id, "remove_held"); }
Status set_handover(CoreRecord& rec, const std::vector<std::uint8_t>& bytes) { if (bytes.size() > max_handover_bytes) return refuse(Code::too_long, "set_handover: exceeds 4 MiB limit"); rec.has_handover = true; rec.handover = bytes; return {}; }
bool take_handover(CoreRecord& rec, std::vector<std::uint8_t>& out) { if (!rec.has_handover) { out.clear(); return false; } out = std::move(rec.handover); rec.handover.clear(); rec.has_handover = false; return true; }

Status internal::encode_with(const CoreRecord& rec, void* (*alloc)(void*, std::int64_t), void (*free_fn)(void*, void*), void* ctx, std::string& out) {
    Status s = validate(rec); if (!s.ok()) return s;
    wire::CoreRecordBuilder b(alloc ? wire::TableAllocator{alloc, free_fn, ctx} : wire::TableDefaultAllocator());
    auto* r = b.GetRoot(); if (!r || !put_build(b.main, r->last_good, rec.last_good)) return refuse(Code::too_long, "encode_record: alloc failed");
    for (const auto& sh : rec.shun) {
        auto* w = wire::CoreRecordShunAdd(b.main, r->shun); if (!w || !put_s(b.main, w->id, sh.id) || !put_s(b.main, w->reason, sh.reason)) return refuse(Code::too_long, "encode_record: alloc failed");
        w->at_ms = sh.at_ms; w->count = sh.count;
    }
    r->probation.active = rec.probation.active; r->probation.started_at_ms = rec.probation.started_at_ms; r->probation.deadline_ms = rec.probation.deadline_ms;
    if (!put_build(b.main, r->probation.candidate, rec.probation.candidate) || !put_s(b.main, r->probation.previous_last_good, rec.probation.previous_last_good)) return refuse(Code::too_long, "encode_record: alloc failed");
    for (const auto& hp : rec.held_processes) {
        auto* w = wire::CoreRecordHeldProcessesAdd(b.main, r->held_processes); if (!w || !put_s(b.main, w->id, hp.id) || !put_s(b.main, w->kind, hp.kind) || !put_s(b.main, w->tag, hp.tag) || !put_b(b.main, w->metadata, hp.metadata)) return refuse(Code::too_long, "encode_record: alloc failed");
        w->pid = hp.pid; w->start_token = hp.start_token; w->generation = hp.generation;
    }
    r->has_handover = rec.has_handover; if (rec.has_handover && !put_b(b.main, r->handover, rec.handover)) return refuse(Code::too_long, "encode_record: alloc failed");
    if (!b.Lock()) return refuse(Code::invalid, "encode_record: builder Lock failed");
    const std::int64_t n = wire::CoreRecordMeasure(b);
    if (n <= 0 || static_cast<std::size_t>(n) > max_record_bytes - kHdr) return refuse(Code::too_long, "encode_record: exceeds size limit");
    std::string buf(kHdr + static_cast<std::size_t>(n), '\0'); auto* p = reinterpret_cast<std::uint8_t*>(buf.data());
    std::memcpy(p, "NXCR", 4); p[4] = static_cast<std::uint8_t>(format_major & 0xffu); p[5] = static_cast<std::uint8_t>(format_major >> 8); p[6] = static_cast<std::uint8_t>(format_minor & 0xffu); p[7] = static_cast<std::uint8_t>(format_minor >> 8);
    wire::TableFixedPut32(p + 8, static_cast<std::uint32_t>(n)); wire::TableFixedPut32(p + 12, wire::schema_crc32c(p, 12));
    if (wire::CoreRecordSave(b, p + kHdr, n) != n) return refuse(Code::too_long, "encode_record: save failed");
    out = std::move(buf); return {};
}
Status encode(const CoreRecord& rec, std::string& out) { return internal::encode_with(rec, nullptr, nullptr, nullptr, out); }

Status decode(const std::string& bytes, CoreRecord& out, LoadInfo* info) {
    if (bytes.size() > max_record_bytes) return refuse(Code::too_long, "decode_record: exceeds 16 MiB limit; prune record");
    if (bytes.size() < kHdr) return refuse(Code::invalid, "decode_record: truncated header; restore backup or remove corrupt record");
    const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data());
    if (std::memcmp(p, "NXCR", 4) != 0) return refuse(Code::invalid, "decode_record: bad magic (expected NXCR); inspect or restore backup");
    if (wire::TableFixedGet32(p + 12) != wire::schema_crc32c(p, 12)) return refuse(Code::invalid, "decode_record: header checksum mismatch; restore backup");
    const std::uint16_t major = static_cast<std::uint16_t>(p[4] | (std::uint16_t(p[5]) << 8)), minor = static_cast<std::uint16_t>(p[6] | (std::uint16_t(p[7]) << 8));
    if (major != format_major) return refuse(Code::invalid, "decode_record: incompatible major version " + std::to_string(major) + " (supports " + std::to_string(format_major) + "); upgrade core or migrate");
    const std::uint32_t plen = wire::TableFixedGet32(p + 8);
    if (plen == 0 || plen != bytes.size() - kHdr) return refuse(Code::invalid, "decode_record: truncated or trailing payload bytes; restore backup");
    wire::TableRefuseReason why = wire::ok; const std::int64_t plen64 = static_cast<std::int64_t>(plen);
    const std::int64_t need = wire::CoreRecordLoadMeasure(p + kHdr, plen64, nullptr, &why);
    if (need < 0) return refuse(Code::invalid, why == wire::integrity_mismatch ? "decode_record: payload checksum mismatch; restore backup" : why == wire::unknown_form ? "decode_record: unsupported schema form; upgrade core" : "decode_record: malformed payload; restore backup");
    std::vector<std::uint8_t> region(static_cast<std::size_t>(need), 0); wire::TableReport rep;
    const wire::CoreRecord* r = wire::CoreRecordLoad(region.data(), need, p + kHdr, plen64, &rep);
    if (!r || rep.damaged || rep.refused || rep.missing_required > 0) return refuse(Code::invalid, rep.damage_reason == wire::integrity_mismatch ? "decode_record: payload checksum mismatch; restore backup" : "decode_record: malformed or unsupported payload; upgrade core or restore backup");
    CoreRecord parsed; parsed.last_good = get_build(r->last_good);
    for (const auto& s : r->shun) parsed.shun.push_back({get_s(s.id), get_s(s.reason), s.at_ms, s.count});
    parsed.probation = {r->probation.active, get_build(r->probation.candidate), r->probation.started_at_ms, r->probation.deadline_ms, get_s(r->probation.previous_last_good)};
    for (const auto& h : r->held_processes) parsed.held_processes.push_back({get_s(h.id), get_s(h.kind), get_s(h.tag), h.pid, h.start_token, h.generation, get_b(h.metadata)});
    parsed.has_handover = r->has_handover; parsed.handover = get_b(r->handover);
    Status vs = validate(parsed); if (!vs.ok()) return vs;
    if (info) *info = {true, major, minor, rep.unknown, minor > format_minor};
    out = std::move(parsed); return {};
}

Status load(const std::string& root, CoreRecord& out, LoadInfo* info, bool allow_missing) {
    if (bad_str({root}, true)) return refuse(Code::invalid, "load_record: invalid root path");
    Lock lock; Status s = acquire_lock_brief(root + "/record.lock", lock); std::string bytes;
    if (!s.ok()) return s;
    s = platform::read_file(root + "/record", max_record_bytes, bytes);
    if (allow_missing && s.code == Code::not_found) { out = {}; if (info) *info = {}; return {}; }
    if (s.ok() && (s = decode(bytes, out, info)).ok() && info) info->found = true;
    return s;
}
Status save(const std::string& root, const CoreRecord& rec, const WriteOptions& opts) { return persist(root, nullptr, &rec, opts); }
Status update(const std::string& root, const std::function<Status(CoreRecord&)>& fn, const WriteOptions& opts) { return persist(root, fn, nullptr, opts); }

Status parse_config(const std::string& text, const std::string& source, Config& out) {
    if (text.size() > max_config_bytes) return refuse(Code::too_long, source + ": config exceeds 64 KiB limit");
    Config cfg; std::vector<std::string> seen;
    const struct { const char* name; std::int64_t* dst; } nums[] = {{"first_start_deadline_ms", &cfg.first_start_deadline_ms}, {"first_start_poll_ms", &cfg.first_start_poll_ms}, {"probation_ms", &cfg.probation_ms}};
    for (std::size_t pos = 0, ln = 1; pos < text.size(); ++ln) {
        const std::size_t end = text.find('\n', pos);
        std::string_view line(text.data() + pos, (end == std::string_view::npos ? text.size() : end) - pos);
        pos = (end == std::string::npos ? text.size() : end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        for (unsigned char c : line) if (c == '\0' || (c < 0x20 && c != '\t') || c == 0x7f) return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": control byte not allowed");
        if ((line = trim_ws(line)).empty() || line[0] == '#') continue;
        const std::size_t sep = line.find_first_of(" \t");
        if (sep == std::string_view::npos) return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": key missing value");
        const std::string key(line.substr(0, sep)); const std::string_view val = trim_ws(line.substr(sep));
        for (const auto& k : seen) if (k == key) return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": duplicate key '" + key + "'");
        seen.push_back(key); std::int64_t* dst = nullptr; for (const auto& n : nums) if (key == n.name) dst = n.dst;
        if (dst) {
            std::int64_t v = 0; for (char c : val) if (c < '0' || c > '9') return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": '" + key + "' must be positive integer");
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), v);
            if (ec != std::errc{} || ptr != val.data() + val.size() || v <= 0 || v > max_config_duration_ms) return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": '" + key + "' out of range");
            *dst = v;
        } else if (key == "rescue_cli_path") {
            if (val.empty() || !(val[0] == '/' || (val.size() >= 2 && val[0] == '\\' && val[1] == '\\') || (val.size() >= 3 && ((val[0] >= 'A' && val[0] <= 'Z') || (val[0] >= 'a' && val[0] <= 'z')) && val[1] == ':' && (val[2] == '\\' || val[2] == '/'))))
                return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": 'rescue_cli_path' must be absolute path");
            cfg.rescue_cli_path = std::string(val);
        } else ++cfg.unknown_keys;
    }
    if (cfg.first_start_poll_ms > cfg.first_start_deadline_ms) return refuse(Code::invalid, source + ": first_start_poll_ms exceeds first_start_deadline_ms");
    out = std::move(cfg); return {};
}

Status load_config(const std::string& root, Config& out) {
    if (bad_str({root}, true)) return refuse(Code::invalid, "load_config: invalid root path");
    std::string text; Status s = platform::read_file(root + "/config", max_config_bytes, text);
    if (s.code == Code::not_found) { out = {}; return {}; }
    if (s.ok()) { Config cfg; if ((s = parse_config(text, root + "/config", cfg)).ok()) { cfg.found = true; out = std::move(cfg); } }
    return s;
}

}  // namespace nexus::core::record
