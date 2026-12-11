// nexus core, layer 3: core record, survival storage (good_ring, ballast, ping-pong slots), and core config.
#include "record/record.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <initializer_list>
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
using platform::EmergencyFdReserve;
using platform::Lock;
namespace wire = nexuscorerecord;

namespace {

constexpr std::size_t kHdr = 16, kSlotHdr = 32;
// Slot frames: version 2 checks its payload with FNV-1a-64 over the generation and the payload. Version 1 (still
// read) used CRC32C, which cannot tell payloads apart: each ends with its own CRC32C (the generated table's), so by
// CRC's residue property every one has the same CRC32C, and a write torn over an older record of the same length
// read back as valid, the old record under the new generation (found by the record's trace check).
constexpr std::uint32_t kSlotVersion = 2;

std::uint64_t slot_check(std::uint64_t gen, const std::uint8_t* payload, std::size_t len) {
    std::uint64_t h = 14695981039346656037ull;
    auto mix = [&](std::uint8_t b) {
        h ^= b;
        h *= 1099511628211ull;
    };
    for (int i = 0; i < 8; ++i) {
        mix(static_cast<std::uint8_t>((gen >> (8 * i)) & 0xffu));
    }
    for (std::size_t i = 0; i < len; ++i) {
        mix(payload[i]);
    }
    return h;
}

Status refuse(Code c, const std::string& w) { return {c, 0, w}; }

// The record's lock, waited on for a moment when another process holds it (a CLI verb and the daemon each hold it
// only for one load or save): busy only past that.
constexpr int kLockWaitMs = 500;

Status acquire_record_lock(const std::string& root, Lock& lock) {
    Status s;
    for (int waited = 0; waited <= kLockWaitMs; ++waited) {
        s = Lock::try_acquire(root + "/record.lock", lock);
        if (s.code != Code::busy) {
            return s;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return s;
}
bool bad_str(std::initializer_list<std::string_view> ss, bool req = false) {
    for (auto s : ss) if ((req && s.empty()) || s.find('\0') != std::string_view::npos) return true;
    return false;
}
void put64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xffu);
}
std::uint64_t get64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    return v;
}
struct RecEncoder {
    wire::TableWorker& w;
    bool ok = true;
    void str(wire::TableRef& slot, const std::string& s) {
        if (!s.empty() && !wire::TableStringEmplace(w, slot, s.data(), static_cast<std::int64_t>(s.size()))) ok = false;
    }
    void bytes(wire::TableRef& slot, const std::vector<std::uint8_t>& b) {
        if (b.empty()) return;
        if (auto* p = wire::TableBytesEmplace(w, slot, static_cast<std::int64_t>(b.size()))) std::memcpy(p, b.data(), b.size());
        else ok = false;
    }
    void build(wire::BuildInfo& d, const BuildInfo& s) {
        str(d.id, s.id); str(d.path, s.path);
        d.iface_major = s.iface_major; d.iface_minor = s.iface_minor;
        d.store_version = s.store_version; d.min_store_version = s.min_store_version;
    }
};
std::string get_s(const wire::TableRef& ref) {
    const auto v = wire::TableStringAt(ref);
    return (v.data && v.length > 0) ? std::string(v.data, static_cast<std::size_t>(v.length)) : std::string{};
}
std::vector<std::uint8_t> get_b(const wire::TableRef& ref) {
    const auto v = wire::TableBytesAt(ref);
    return (v.data && v.length > 0) ? std::vector<std::uint8_t>(v.data, v.data + static_cast<std::size_t>(v.length))
                                    : std::vector<std::uint8_t>{};
}
BuildInfo get_build(const wire::BuildInfo& s) {
    return {get_s(s.id), get_s(s.path), s.iface_major, s.iface_minor, s.store_version, s.min_store_version};
}
std::uint64_t raw_payload_bytes(const CoreRecord& rec) {
    std::uint64_t raw = rec.has_handover ? rec.handover.size() : 0;
    raw += rec.last_good.id.size() + rec.last_good.path.size() + rec.rescue_build.size() + rec.rescue_reason.size();
    raw += rec.probation.candidate.id.size() + rec.probation.candidate.path.size() + rec.probation.previous_last_good.size();
    for (const auto& g : rec.good_ring) raw += g.id.size() + g.path.size();
    for (const auto& s : rec.shun) raw += s.id.size() + s.reason.size();
    for (const auto& h : rec.held_processes) raw += h.id.size() + h.kind.size() + h.tag.size() + h.metadata.size();
    return raw;
}
Status commit(CoreRecord& dst, CoreRecord&& next, std::uint64_t slot_bytes) {
    Status s = validate_for_slot(next, slot_bytes);
    if (s.ok()) dst = std::move(next);
    return s;
}
void add_shun(CoreRecord& rec, const std::string& id, const std::string& reason, std::int64_t at_ms) {
    for (auto& s : rec.shun) {
        if (s.id == id) { s.reason = reason; s.at_ms = at_ms; if (s.count < 0xffffffffu) ++s.count; return; }
    }
    rec.shun.push_back({id, reason, at_ms, 1});
}
void push_ring(CoreRecord& rec, const BuildInfo& b) {
    for (auto it = rec.good_ring.begin(); it != rec.good_ring.end();) {
        if (it->id == b.id) it = rec.good_ring.erase(it); else ++it;
    }
    rec.good_ring.insert(rec.good_ring.begin(), b);
    if (rec.good_ring.size() > max_good_ring) rec.good_ring.resize(max_good_ring);
    rec.last_good = b;
}
template <typename Vec> Status erase_id(Vec& v, const std::string& id, const char* what) {
    if (bad_str({id}, true)) return refuse(Code::invalid, std::string(what) + ": invalid id");
    for (auto it = v.begin(); it != v.end(); ++it) if (it->id == id) { v.erase(it); return {}; }
    return refuse(Code::not_found, std::string(what) + ": '" + id + "' not found");
}
template <typename Vec> bool has_dup_id(const Vec& v) {
    for (std::size_t i = 0; i < v.size(); ++i)
        for (std::size_t j = i + 1; j < v.size(); ++j)
            if (v[j].id == v[i].id) return true;
    return false;
}
std::string_view trim_ws(std::string_view s) {
    const auto a = s.find_first_not_of(" \t");
    return a == std::string_view::npos ? std::string_view{} : s.substr(a, s.find_last_not_of(" \t") - a + 1);
}

enum class SlotKind { missing, empty, valid, corrupt, io_err };
struct SlotData {
    SlotKind kind = SlotKind::missing;
    std::uint64_t generation = 0;
    CoreRecord rec;
    LoadInfo info;
    Status err;
};

SlotData read_slot(const std::string& path) {
    SlotData out;
    std::string raw;
    Status s = platform::read_file(path, max_record_bytes, raw);
    if (s.code == Code::not_found) { out.kind = SlotKind::missing; return out; }
    if (!s.ok()) { out.kind = SlotKind::io_err; out.err = s; return out; }
    bool all_zero = !raw.empty();
    for (unsigned char c : raw) if (c != 0) { all_zero = false; break; }
    if (all_zero) { out.kind = SlotKind::empty; return out; }
    if (raw.size() < kSlotHdr) { out.kind = SlotKind::corrupt; out.err = refuse(Code::invalid, "slot truncated"); return out; }
    const auto* p = reinterpret_cast<const std::uint8_t*>(raw.data());
    const std::uint32_t version = wire::TableFixedGet32(p + 4);
    if (std::memcmp(p, "NXRS", 4) != 0 || (version != 1 && version != kSlotVersion) ||
        wire::TableFixedGet32(p + 28) != wire::schema_crc32c(p, 28)) {
        out.kind = SlotKind::corrupt; out.err = refuse(Code::invalid, "slot header mismatch"); return out;
    }
    const std::uint64_t gen = get64(p + 8);
    const std::uint32_t plen = wire::TableFixedGet32(p + 16), pcrc = wire::TableFixedGet32(p + 20);
    const bool fits = gen != 0 && plen != 0 && kSlotHdr + plen <= raw.size();
    const bool checked = fits && (version == 1 ? wire::schema_crc32c(p + kSlotHdr, plen) == pcrc
                                               : slot_check(gen, p + kSlotHdr, plen) == get64(p + 20));
    if (!checked) {
        out.kind = SlotKind::corrupt; out.err = refuse(Code::invalid, "slot payload checksum mismatch"); return out;
    }
    s = decode(raw.substr(kSlotHdr, plen), out.rec, &out.info);
    if (!s.ok()) { out.kind = SlotKind::corrupt; out.err = s; return out; }
    out.kind = SlotKind::valid;
    out.generation = gen;
    return out;
}

std::string build_slot_frame(std::uint64_t gen, const std::string& payload) {
    std::string buf(kSlotHdr + payload.size(), '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(buf.data());
    std::memcpy(p, "NXRS", 4);
    wire::TableFixedPut32(p + 4, kSlotVersion);
    put64(p + 8, gen);
    wire::TableFixedPut32(p + 16, static_cast<std::uint32_t>(payload.size()));
    put64(p + 20, slot_check(gen, reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
    wire::TableFixedPut32(p + 28, wire::schema_crc32c(p, 28));
    std::memcpy(p + kSlotHdr, payload.data(), payload.size());
    return buf;
}

bool probe_slots(const std::string& root, SlotData& sa, SlotData& sb) {
    sa = read_slot(root + "/record.slot.a");
    sb = read_slot(root + "/record.slot.b");
    return sa.kind != SlotKind::missing || sb.kind != SlotKind::missing;
}

Status load_unlocked(const std::string& root, CoreRecord& out, LoadInfo* info, bool allow_missing,
                     bool* any_slot = nullptr, int* active_slot = nullptr, std::uint64_t* max_gen = nullptr,
                     SlotKind* sa_kind = nullptr, SlotKind* sb_kind = nullptr) {
    SlotData sa, sb;
    const bool has_slot = probe_slots(root, sa, sb);
    if (any_slot) *any_slot = has_slot;
    if (sa_kind) *sa_kind = sa.kind;
    if (sb_kind) *sb_kind = sb.kind;
    if (sa.kind == SlotKind::io_err) return sa.err;
    if (sb.kind == SlotKind::io_err) return sb.err;
    if (sa.kind == SlotKind::valid || sb.kind == SlotKind::valid) {
        const bool pick_b = sb.kind == SlotKind::valid && (sa.kind != SlotKind::valid || sb.generation >= sa.generation);
        const SlotData& best = pick_b ? sb : sa;
        out = best.rec;
        if (active_slot) *active_slot = pick_b ? 2 : 1;
        if (max_gen) *max_gen = best.generation;
        if (info) {
            *info = best.info;
            info->found = true;
            info->slot_generation = best.generation;
            info->active_slot = pick_b ? 2 : 1;
        }
        return {};
    }
    // One slot corrupt and the other still empty: no write ever finished (the first one was torn by a power loss),
    // so there is no record yet, as before that write (CoreRecord.tla, FirstTearReadable). Both corrupt is unreadable.
    const bool one_corrupt_one_zero = (sa.kind == SlotKind::corrupt && sb.kind == SlotKind::empty) || (sb.kind == SlotKind::corrupt && sa.kind == SlotKind::empty);
    const Status slot_err = sa.kind == SlotKind::corrupt ? sa.err : sb.err;
    if ((sa.kind == SlotKind::corrupt || sb.kind == SlotKind::corrupt) && !one_corrupt_one_zero) return slot_err;
    std::string bytes; Status s = platform::read_file(root + "/record", max_record_bytes, bytes);
    if (s.ok()) {
        s = decode(bytes, out, info);
        if (s.ok()) { if (info) info->found = true; return {}; }
        return one_corrupt_one_zero ? slot_err : s;
    }
    if ((allow_missing || one_corrupt_one_zero) && s.code == Code::not_found) { out = {}; if (info) *info = {}; return {}; }
    return s;
}

Status release_ballast_unlocked(const std::string& root, bool* released) {
    if (released) *released = false;
    const std::string path = root + "/ballast"; std::uint64_t sz = 0;
    Status s = platform::file_size(path, sz);
    if (s.code == Code::not_found || (s.ok() && sz == 0)) return {};
    if (!s.ok()) return s;
    s = platform::truncate_file(path, 0);
    if (s.ok() && released) *released = true;
    return s;
}
template <typename Fn> Status with_ballast_retry(const std::string& root, Fn&& fn) {
    Status s = fn();
    if (platform::is_no_space(s)) { bool rel = false; if (release_ballast_unlocked(root, &rel).ok() && rel) s = fn(); }
    return s;
}

Status resolve_slot_capacity(const std::string& slot_path, const std::string& other_path,
                             std::uint64_t& cap_out, bool& need_prealloc_out) {
    std::uint64_t cap = 0, other_cap = 0;
    Status cs = platform::file_size(slot_path, cap);
    const bool have_other = !other_path.empty() && platform::file_size(other_path, other_cap).ok();
    if ((cs.code == Code::not_found && have_other) || (cs.ok() && have_other && cap < other_cap) || (cs.ok() && cap < min_slot_bytes && have_other)) {
        cap_out = std::min<std::uint64_t>(std::max<std::uint64_t>(other_cap, min_slot_bytes), max_record_bytes);
        need_prealloc_out = true;
        return {};
    }
    if (!cs.ok()) return cs;
    cap_out = cap;
    need_prealloc_out = false;
    return {};
}

Status write_slot_with_ballast(const std::string& root, const std::string& slot_path, const std::string& other_path, const std::string& frame) {
    std::uint64_t cap = 0;
    bool need_prealloc = false;
    if (Status cs = resolve_slot_capacity(slot_path, other_path, cap, need_prealloc); !cs.ok()) return cs;
    if (need_prealloc) {
        if (Status s = with_ballast_retry(root, [&]() { return platform::preallocate_file(slot_path, cap); }); !s.ok()) return s;
    }
    if (frame.size() > cap) return refuse(Code::too_long, "record: encoded frame (" + std::to_string(frame.size()) + " bytes) exceeds pre-allocated slot (" + std::to_string(cap) + " bytes)");
    return with_ballast_retry(root, [&]() { return platform::overwrite_file_inplace(slot_path, frame.data(), frame.size()); });
}

Status encode_body_raw(const CoreRecord& rec, std::string& out);

Status persist(const std::string& root, const std::function<Status(CoreRecord&)>& fn, const CoreRecord* direct, const WriteOptions& opts) {
    if (bad_str({root}, true) || opts.stop_after_step < 0 || opts.stop_after_step > platform::internal::sync_dir) {
        return refuse(Code::invalid, "record: invalid root or stop_after_step");
    }
    if (opts.slot_bytes != 0 && (opts.slot_bytes < min_slot_bytes || opts.slot_bytes > max_record_bytes)) {
        return refuse(Code::invalid, "record: invalid slot_bytes");
    }
    if (direct) {
        Status vs = validate_fields(*direct);
        if (!vs.ok()) return vs;
        if (opts.slot_bytes != 0 && raw_payload_bytes(*direct) > opts.slot_bytes - kSlotHdr - kHdr) {
            return refuse(Code::too_long, "record: payload exceeds slot capacity (" + std::to_string(opts.slot_bytes) + " bytes)");
        }
    }
    if (opts.fd_reserve != nullptr) {
        EmergencyFdReserve::ScopedLoan loan(*opts.fd_reserve, 4);
        WriteOptions inner = opts;
        inner.fd_reserve = nullptr;
        return persist(root, fn, direct, inner);
    }
    Lock lock;
    Status s = platform::durable_make_directory(root);
    if (!s.ok() || !(s = acquire_record_lock(root, lock)).ok()) return s;

    bool any_slot = false;
    int active_slot = 0;
    std::uint64_t max_gen = 0;
    SlotKind sa_kind = SlotKind::missing, sb_kind = SlotKind::missing;
    CoreRecord rec;
    LoadInfo li;
    s = load_unlocked(root, rec, &li, true, &any_slot, &active_slot, &max_gen, &sa_kind, &sb_kind);
    if (!s.ok() && (!direct || !opts.allow_corrupt_overwrite || sa_kind == SlotKind::io_err || sb_kind == SlotKind::io_err)) return s;
    if (s.ok() && (li.newer_minor || li.unknown_fields > 0) && !opts.allow_minor_downgrade) {
        return refuse(Code::invalid, "record: newer minor fields present; allow_minor_downgrade required");
    }
    const CoreRecord* src = direct;
    if (!direct) {
        if (!(s = fn(rec)).ok()) return s;
        src = &rec;
    }

    std::string bytes;
    if (any_slot) {
        // The slot not holding the record read: so a torn write leaves that one. With none valid, the empty slot
        // (a corrupt one, a torn first write, is kept until the next write).
        const bool write_b = (active_slot == 1) || (active_slot == 0 && (sb_kind == SlotKind::missing || sa_kind == SlotKind::corrupt));
        const std::string target = root + (write_b ? "/record.slot.b" : "/record.slot.a");
        const std::string other  = root + (write_b ? "/record.slot.a" : "/record.slot.b");
        std::uint64_t cap = 0;
        bool need_prealloc = false;
        if (!(s = resolve_slot_capacity(target, other, cap, need_prealloc)).ok()) return s;
        if (cap < min_slot_bytes) {
            if (!(s = validate_fields(*src)).ok()) return s;
            if (!(s = encode_body_raw(*src, bytes)).ok()) return s;
            if (kSlotHdr + bytes.size() > cap || (opts.slot_bytes != 0 && kSlotHdr + bytes.size() > opts.slot_bytes)) {
                return refuse(Code::too_long, "record: encoded slot frame (" + std::to_string(kSlotHdr + bytes.size()) +
                                              " bytes) exceeds slot capacity (" + std::to_string(cap) + " bytes)");
            }
        } else {
            const std::uint64_t clamped_cap = std::min<std::uint64_t>(cap, max_record_bytes);
            const std::uint64_t budget = opts.slot_bytes != 0 ? std::min(clamped_cap, opts.slot_bytes) : clamped_cap;
            if (!(s = encode_for_slot(*src, bytes, budget)).ok()) return s;
        }
        const std::string frame = build_slot_frame(max_gen + 1, bytes);
        if (opts.stop_after_step != 0) {
            // The power fails half way through the frame: its first half over the slot, the rest as it was.
            if (!(s = platform::overwrite_file_inplace(target, frame.data(), frame.size() / 2)).ok()) return s;
            return refuse(Code::os, "stopped after step " + std::to_string(opts.stop_after_step) + " (a torn slot write)");
        }
        return write_slot_with_ballast(root, target, other, frame);
    }
    const std::uint64_t budget = opts.slot_bytes != 0 ? opts.slot_bytes : default_slot_bytes;
    if (!(s = encode_for_slot(*src, bytes, budget)).ok()) return s;
    auto do_replace = [&]() { return platform::internal::durable_replace_until(root + "/record", bytes.data(), bytes.size(), opts.stop_after_step, opts.step_seen, opts.step_context); };
    return opts.stop_after_step == 0 ? with_ballast_retry(root, do_replace) : do_replace();
}
}  // namespace

bool is_shunned(const CoreRecord& rec, const std::string& id) {
    for (const auto& s : rec.shun) if (!id.empty() && s.id == id) return true;
    return false;
}

namespace {

Status encode_body_raw(const CoreRecord& rec, std::string& out) {
    wire::CoreRecordBuilder b; auto* r = b.GetRoot(); if (!r) return refuse(Code::os, "encode_record: alloc failed");
    RecEncoder enc{b.main, true};
    enc.build(r->last_good, rec.last_good);
    for (const auto& g : rec.good_ring) {
        auto* w = wire::CoreRecordGoodRingAdd(b.main, r->good_ring); if (!w) return refuse(Code::os, "encode_record: alloc failed");
        enc.build(*w, g);
    }
    for (const auto& sh : rec.shun) {
        auto* w = wire::CoreRecordShunAdd(b.main, r->shun); if (!w) return refuse(Code::os, "encode_record: alloc failed");
        enc.str(w->id, sh.id); enc.str(w->reason, sh.reason); w->at_ms = sh.at_ms; w->count = sh.count;
    }
    r->probation.active = rec.probation.active; enc.build(r->probation.candidate, rec.probation.candidate);
    r->probation.started_at_ms = rec.probation.started_at_ms; r->probation.deadline_ms = rec.probation.deadline_ms;
    enc.str(r->probation.previous_last_good, rec.probation.previous_last_good);
    for (const auto& hp : rec.held_processes) {
        auto* w = wire::CoreRecordHeldProcessesAdd(b.main, r->held_processes); if (!w) return refuse(Code::os, "encode_record: alloc failed");
        enc.str(w->id, hp.id); enc.str(w->kind, hp.kind); enc.str(w->tag, hp.tag);
        w->pid = hp.pid; w->start_token = hp.start_token; w->generation = hp.generation; enc.bytes(w->metadata, hp.metadata);
    }
    r->has_handover = rec.has_handover; if (rec.has_handover) enc.bytes(r->handover, rec.handover);
    enc.str(r->rescue_build, rec.rescue_build);
    enc.str(r->rescue_reason, rec.rescue_reason);
    r->next_frame_seq = rec.next_frame_seq;
    if (!enc.ok || !b.Lock()) return refuse(Code::os, "encode_record: alloc or Lock failed");
    const std::int64_t n = wire::CoreRecordMeasure(b);
    if (n <= 0 || static_cast<std::size_t>(n) > max_record_bytes - kHdr) return refuse(Code::too_long, "encode_record: exceeds size limit");
    std::string buf(kHdr + static_cast<std::size_t>(n), '\0'); auto* p = reinterpret_cast<std::uint8_t*>(buf.data());
    std::memcpy(p, "NXCR", 4);
    p[4] = static_cast<std::uint8_t>(format_major & 0xffu); p[5] = static_cast<std::uint8_t>(format_major >> 8);
    p[6] = static_cast<std::uint8_t>(format_minor & 0xffu); p[7] = static_cast<std::uint8_t>(format_minor >> 8);
    wire::TableFixedPut32(p + 8, static_cast<std::uint32_t>(n)); wire::TableFixedPut32(p + 12, wire::schema_crc32c(p, 12));
    if (wire::CoreRecordSave(b, p + kHdr, n) != n) return refuse(Code::os, "encode_record: save failed");
    out = std::move(buf); return {};
}

}  // namespace

Status validate_fields(const CoreRecord& rec) {
    if (rec.handover.size() > max_handover_bytes) return refuse(Code::too_long, "record: handover exceeds 2 MiB limit");
    if (bad_str({rec.last_good.id, rec.last_good.path, rec.probation.previous_last_good,
                 rec.probation.candidate.id, rec.probation.candidate.path, rec.rescue_build, rec.rescue_reason})) {
        return refuse(Code::invalid, "record: NUL byte");
    }
    if (rec.good_ring.size() > max_good_ring) return refuse(Code::invalid, "record: good_ring exceeds depth 3");
    if (has_dup_id(rec.good_ring) || has_dup_id(rec.shun) || has_dup_id(rec.held_processes)) {
        return refuse(Code::invalid, "record: duplicate id");
    }
    for (const auto& g : rec.good_ring) {
        if (bad_str({g.id}, true) || bad_str({g.path}) || is_shunned(rec, g.id)) {
            return refuse(Code::invalid, "record: invalid or shunned good_ring entry");
        }
    }
    if (rec.last_good.id.empty() && !rec.good_ring.empty()) {
        return refuse(Code::invalid, "record: good_ring non-empty while last_good empty");
    }
    if (!rec.last_good.id.empty() && !rec.good_ring.empty() && rec.good_ring[0].id != rec.last_good.id) {
        return refuse(Code::invalid, "record: good_ring[0] disagrees with last_good");
    }
    for (const auto& s : rec.shun) {
        if (bad_str({s.id}, true) || bad_str({s.reason}) || s.id == rec.last_good.id) {
            return refuse(Code::invalid, "record: invalid or forbidden shun entry");
        }
    }
    for (const auto& h : rec.held_processes) {
        if (bad_str({h.id}, true) || bad_str({h.kind, h.tag}) || h.metadata.size() > max_handover_bytes)
            return refuse(h.metadata.size() > max_handover_bytes ? Code::too_long : Code::invalid, "record: invalid held_process");
    }
    const auto& p = rec.probation;
    if (p.active && (p.candidate.id.empty() || p.candidate.id == rec.last_good.id || is_shunned(rec, p.candidate.id) ||
                     p.deadline_ms < p.started_at_ms || p.previous_last_good != rec.last_good.id)) return refuse(Code::invalid, "record: invalid probation state");
    if (!p.active && (!p.candidate.id.empty() || !p.previous_last_good.empty())) return refuse(Code::invalid, "record: inactive probation has leftover fields");
    return {};
}

Status encode_for_slot(const CoreRecord& rec, std::string& out, std::uint64_t slot_bytes) {
    if (slot_bytes < min_slot_bytes || slot_bytes > max_record_bytes) {
        return refuse(Code::invalid, "record: invalid slot_bytes");
    }
    if (Status s = validate_fields(rec); !s.ok()) return s;
    if (raw_payload_bytes(rec) > slot_bytes - kSlotHdr - kHdr) {
        return refuse(Code::too_long, "record: payload exceeds slot capacity (" + std::to_string(slot_bytes) + " bytes)");
    }
    std::string buf;
    if (Status s = encode_body_raw(rec, buf); !s.ok()) return s;
    if (kSlotHdr + buf.size() > slot_bytes) {
        return refuse(Code::too_long, "record: encoded slot frame (" + std::to_string(kSlotHdr + buf.size()) +
                                      " bytes) exceeds slot capacity (" + std::to_string(slot_bytes) + " bytes)");
    }
    out = std::move(buf);
    return {};
}

Status validate_for_slot(const CoreRecord& rec, std::uint64_t slot_bytes) {
    std::string encoded;
    return encode_for_slot(rec, encoded, slot_bytes);
}

Status validate(const CoreRecord& rec) {
    return validate_for_slot(rec, default_slot_bytes);
}

Status set_last_good(CoreRecord& rec, const BuildInfo& b, std::uint64_t slot_bytes) {
    if (b.id.empty() || rec.probation.active || is_shunned(rec, b.id)) {
        return refuse(Code::invalid, "set_last_good: empty id, shunned, or active probation");
    }
    CoreRecord n = rec;
    push_ring(n, b);
    return commit(rec, std::move(n), slot_bytes);
}
Status begin_probation(CoreRecord& rec, const BuildInfo& c, std::int64_t s_ms, std::int64_t d_ms, std::uint64_t slot_bytes) {
    if (rec.probation.active) return refuse(Code::invalid, "begin_probation: probation already active");
    CoreRecord n = rec; n.probation = {true, c, s_ms, d_ms, rec.last_good.id};
    return commit(rec, std::move(n), slot_bytes);
}
Status commit_probation(CoreRecord& rec, std::uint64_t slot_bytes) {
    if (!rec.probation.active) return refuse(Code::invalid, "commit_probation: no active probation");
    CoreRecord n = rec;
    push_ring(n, n.probation.candidate);
    n.probation = {};
    n.rescue_build.clear();
    n.rescue_reason.clear();
    return commit(rec, std::move(n), slot_bytes);
}
Status rollback_probation(CoreRecord& rec, const std::string& reason, std::int64_t at_ms, std::uint64_t slot_bytes) {
    if (!rec.probation.active) return refuse(Code::invalid, "rollback_probation: no active probation");
    CoreRecord n = rec;
    const std::string bad_id = n.probation.candidate.id;
    add_shun(n, bad_id, reason, at_ms);
    for (auto it = n.good_ring.begin(); it != n.good_ring.end();) {
        if (it->id == bad_id) it = n.good_ring.erase(it); else ++it;
    }
    n.probation = {};
    return commit(rec, std::move(n), slot_bytes);
}
Status step_back_good_ring(CoreRecord& rec, const std::string& reason, std::int64_t at_ms, std::uint64_t slot_bytes) {
    if (rec.probation.active) return refuse(Code::invalid, "step_back_good_ring: roll back active probation first");
    const std::string failing = !rec.good_ring.empty() ? rec.good_ring[0].id : rec.last_good.id;
    if (failing.empty()) return refuse(Code::not_found, "step_back_good_ring: no known-good build in ring");
    CoreRecord n = rec;
    if (!n.good_ring.empty()) n.good_ring.erase(n.good_ring.begin());
    n.last_good = n.good_ring.empty() ? BuildInfo{} : n.good_ring[0];
    add_shun(n, failing, reason, at_ms);
    return commit(rec, std::move(n), slot_bytes);
}
Status shun_build(CoreRecord& rec, const std::string& id, const std::string& reason, std::int64_t at_ms, std::uint64_t slot_bytes) {
    if (rec.probation.active && id == rec.probation.candidate.id) {
        return refuse(Code::invalid, "shun_build: roll back active candidate instead");
    }
    CoreRecord n = rec;
    for (auto it = n.good_ring.begin(); it != n.good_ring.end();) {
        if (it->id == id && id != n.last_good.id) it = n.good_ring.erase(it); else ++it;
    }
    add_shun(n, id, reason, at_ms);
    return commit(rec, std::move(n), slot_bytes);
}
Status unshun_build(CoreRecord& rec, const std::string& id) { return erase_id(rec.shun, id, "unshun_build"); }
Status upsert_held(CoreRecord& rec, const HeldProcess& proc, std::uint64_t slot_bytes) {
    CoreRecord n = rec; bool found = false;
    for (auto& h : n.held_processes) if (h.id == proc.id) { h = proc; found = true; break; }
    if (!found) n.held_processes.push_back(proc);
    return commit(rec, std::move(n), slot_bytes);
}
Status remove_held(CoreRecord& rec, const std::string& id) { return erase_id(rec.held_processes, id, "remove_held"); }
Status set_handover(CoreRecord& rec, const std::vector<std::uint8_t>& bytes, std::uint64_t slot_bytes) {
    if (bytes.size() > max_handover_bytes) return refuse(Code::too_long, "set_handover: exceeds 2 MiB limit");
    CoreRecord n = rec;
    n.has_handover = true;
    n.handover = bytes;
    return commit(rec, std::move(n), slot_bytes);
}
bool take_handover(CoreRecord& rec, std::vector<std::uint8_t>& out) {
    if (!rec.has_handover) { out.clear(); return false; }
    out = std::move(rec.handover); rec.handover.clear(); rec.has_handover = false; return true;
}

Status encode(const CoreRecord& rec, std::string& out) {
    return encode_for_slot(rec, out, default_slot_bytes);
}

Status decode(const std::string& bytes, CoreRecord& out, LoadInfo* info) {
    if (bytes.size() > max_record_bytes) return refuse(Code::too_long, "decode_record: exceeds 16 MiB limit; prune record");
    if (bytes.size() < kHdr) return refuse(Code::invalid, "decode_record: truncated header; restore backup or remove corrupt record");
    const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data());
    if (std::memcmp(p, "NXCR", 4) != 0) return refuse(Code::invalid, "decode_record: bad magic (expected NXCR); inspect or restore backup");
    if (wire::TableFixedGet32(p + 12) != wire::schema_crc32c(p, 12)) return refuse(Code::invalid, "decode_record: header checksum mismatch; restore backup");
    const std::uint16_t major = static_cast<std::uint16_t>(p[4] | (std::uint16_t(p[5]) << 8));
    const std::uint16_t minor = static_cast<std::uint16_t>(p[6] | (std::uint16_t(p[7]) << 8));
    if (major != format_major) {
        return refuse(Code::invalid, "decode_record: incompatible major version " + std::to_string(major) +
                                     " (supports " + std::to_string(format_major) + "); upgrade core or migrate");
    }
    const std::uint32_t plen = wire::TableFixedGet32(p + 8);
    if (plen == 0 || plen != bytes.size() - kHdr) return refuse(Code::invalid, "decode_record: truncated or trailing payload bytes; restore backup");
    wire::TableRefuseReason why = wire::ok; const std::int64_t plen64 = static_cast<std::int64_t>(plen);
    const std::int64_t need = wire::CoreRecordLoadMeasure(p + kHdr, plen64, nullptr, &why);
    if (need < 0) {
        return refuse(Code::invalid, why == wire::integrity_mismatch ? "decode_record: payload checksum mismatch; restore backup"
                                   : why == wire::unknown_form ? "decode_record: unsupported schema form; upgrade core"
                                                               : "decode_record: malformed payload; restore backup");
    }
    std::vector<std::uint8_t> region(static_cast<std::size_t>(need), 0); wire::TableReport rep;
    const wire::CoreRecord* r = wire::CoreRecordLoad(region.data(), need, p + kHdr, plen64, &rep);
    if (!r || rep.damaged || rep.refused || rep.missing_required > 0) {
        return refuse(Code::invalid, rep.damage_reason == wire::integrity_mismatch ? "decode_record: payload checksum mismatch; restore backup"
                                                                                  : "decode_record: malformed or unsupported payload; upgrade core or restore backup");
    }
    CoreRecord parsed; parsed.last_good = get_build(r->last_good);
    for (const auto& g : r->good_ring) parsed.good_ring.push_back(get_build(g));
    if (!parsed.last_good.id.empty() && parsed.good_ring.empty()) parsed.good_ring.push_back(parsed.last_good);
    for (const auto& s : r->shun) parsed.shun.push_back({get_s(s.id), get_s(s.reason), s.at_ms, s.count});
    parsed.probation = {r->probation.active, get_build(r->probation.candidate), r->probation.started_at_ms, r->probation.deadline_ms, get_s(r->probation.previous_last_good)};
    for (const auto& h : r->held_processes) parsed.held_processes.push_back({get_s(h.id), get_s(h.kind), get_s(h.tag), h.pid, h.start_token, h.generation, get_b(h.metadata)});
    parsed.has_handover = r->has_handover; parsed.handover = get_b(r->handover);
    parsed.rescue_build = get_s(r->rescue_build);
    parsed.rescue_reason = get_s(r->rescue_reason);
    parsed.next_frame_seq = r->next_frame_seq == 0 ? 1 : r->next_frame_seq;
    Status vs = validate_fields(parsed); if (!vs.ok()) return vs;
    if (info) *info = {true, major, minor, rep.unknown, minor > format_minor, 0, 0};
    out = std::move(parsed);
    return {};
}

Status init_survival_storage(const std::string& root, const SurvivalOptions& opts) {
    if (bad_str({root}, true) || opts.slot_bytes < min_slot_bytes || opts.slot_bytes > max_record_bytes) {
        return refuse(Code::invalid, "init_survival_storage: invalid root or slot_bytes");
    }
    Status s = platform::durable_make_directory(root); if (!s.ok()) return s;
    Lock lock;
    if (!(s = acquire_record_lock(root, lock)).ok()) return s;
    if (!(s = platform::preallocate_file(root + "/record.slot.a", opts.slot_bytes)).ok()) return s;
    if (!(s = platform::preallocate_file(root + "/record.slot.b", opts.slot_bytes)).ok()) return s;
    // The ballast, made or grown back only with room to spare: on a full disk the start goes on without it (it was
    // given up to let a save through), and trying to grow it there would take the last free bytes.
    std::uint64_t have = 0, room = 0;
    const bool present = platform::file_size(root + "/ballast", have).ok();
    if (opts.ballast_bytes > 0 && (!present || have < opts.ballast_bytes) && platform::free_space(root, room).ok() &&
        room >= 2 * opts.ballast_bytes) {
        (void)platform::preallocate_file(root + "/ballast", opts.ballast_bytes);
    }
    SlotData sa = read_slot(root + "/record.slot.a"), sb = read_slot(root + "/record.slot.b");
    if ((sa.kind == SlotKind::empty && sb.kind == SlotKind::empty) || (sa.kind == SlotKind::corrupt && sb.kind == SlotKind::empty) || (sa.kind == SlotKind::empty && sb.kind == SlotKind::corrupt)) {
        std::string legacy; CoreRecord parsed;
        if (platform::read_file(root + "/record", max_record_bytes, legacy).ok() && decode(legacy, parsed).ok())
            return write_slot_with_ballast(root, root + "/record.slot.a", root + "/record.slot.b", build_slot_frame(1, legacy));
    }
    return {};
}

Status release_ballast(const std::string& root, bool* released) {
    if (released) *released = false;
    if (bad_str({root}, true)) return refuse(Code::invalid, "release_ballast: invalid root");
    if (!platform::directory_exists(root)) return {};
    Lock lock; Status ls = Lock::try_acquire(root + "/record.lock", lock);
    if (!ls.ok() && !platform::is_no_space(ls)) return ls;
    return release_ballast_unlocked(root, released);
}

Status inspect_storage(const std::string& root, StorageStatus& out) {
    out = {};
    if (bad_str({root}, true)) return refuse(Code::invalid, "inspect_storage: invalid root");
    std::uint64_t bsz = 0;
    Status bs = platform::file_size(root + "/ballast", bsz);
    if (bs.ok()) { out.ballast_present = true; out.ballast_size = bsz; }
    else if (bs.code != Code::not_found) return bs;
    SlotData sa, sb;
    (void)probe_slots(root, sa, sb);
    out.slots_present = (sa.kind != SlotKind::missing && sb.kind != SlotKind::missing);
    static const char* const kinds[] = {"missing", "empty", "valid", "corrupt", "unreadable"};
    out.slot_kind[0] = kinds[static_cast<int>(sa.kind)];
    out.slot_kind[1] = kinds[static_cast<int>(sb.kind)];
    out.slot_generation[0] = sa.kind == SlotKind::valid ? sa.generation : 0;
    out.slot_generation[1] = sb.kind == SlotKind::valid ? sb.generation : 0;
    if (sa.kind == SlotKind::valid || sb.kind == SlotKind::valid) {
        const bool pick_b = sb.kind == SlotKind::valid && (sa.kind != SlotKind::valid || sb.generation >= sa.generation);
        out.active_slot = pick_b ? 2 : 1;
        out.generation = pick_b ? sb.generation : sa.generation;
    }
    return {};
}

Status reset_storage(const std::string& root, std::vector<std::string>& kept) {
    kept.clear();
    if (bad_str({root}, true)) return refuse(Code::invalid, "reset_storage: invalid root");
    Lock lock;
    if (Status s = acquire_record_lock(root, lock); !s.ok()) return s;
    CoreRecord probe;
    if (load_unlocked(root, probe, nullptr, true).ok()) {
        return refuse(Code::exists, "reset_storage " + root + ": the record can be read; nothing to reset");
    }
    // The first <name>.bad-<n> not taken yet: an earlier reset's copies are kept too.
    int n = 1;
    std::string taken;
    while (n < 1000 && platform::read_file(root + "/record.slot.a.bad-" + std::to_string(n), 0, taken).code != Code::not_found) {
        ++n;
    }
    for (const char* name : {"record.slot.a", "record.slot.b", "record"}) {
        const std::string path = root + "/" + name;
        std::string bytes;
        Status s = platform::read_file(path, max_record_bytes, bytes);
        if (s.code == Code::not_found) continue;
        if (s.code == Code::too_long) {
            if (!(s = platform::remove_file(path)).ok()) return s;
            continue;
        }
        if (!s.ok()) return s;
        if (!bytes.empty()) {
            const std::string copy = path + ".bad-" + std::to_string(n);
            Status bs = with_ballast_retry(root, [&]() {
                return platform::durable_replace(copy, bytes.data(), bytes.size());
            });
            if (bs.ok()) {
                kept.push_back(copy);
            } else if (!platform::is_no_space(bs)) {
                return bs;
            }
        }
        if (std::string(name) == "record" || bytes.empty()) {
            if (!(s = platform::remove_file(path)).ok()) return s;
            continue;
        }
        const std::string zeros(bytes.size(), '\0');
        if (!(s = platform::overwrite_file_inplace(path, zeros.data(), zeros.size())).ok()) return s;
    }
    return {};
}

Status load(const std::string& root, CoreRecord& out, LoadInfo* info, bool allow_missing) {
    if (bad_str({root}, true)) return refuse(Code::invalid, "load_record: invalid root path");
    if (allow_missing && !platform::directory_exists(root)) {
        out = {};
        if (info) *info = {};
        return {};
    }
    Lock lock; Status s = acquire_record_lock(root, lock);
    if (!s.ok()) return s;
    return load_unlocked(root, out, info, allow_missing);
}
Status load_snapshot(const std::string& root, CoreRecord& out, LoadInfo* info, bool allow_missing) {
    if (bad_str({root}, true)) return refuse(Code::invalid, "load_snapshot: invalid root path");
    return load_unlocked(root, out, info, allow_missing);
}
Status load_all_recoverable(const std::string& root, std::vector<CoreRecord>& out) {
    out.clear();
    if (bad_str({root}, true)) return refuse(Code::invalid, "load_all_recoverable: invalid root path");
    if (!platform::directory_exists(root)) return {};
    Lock lock;
    if (Status s = acquire_record_lock(root, lock); !s.ok()) return s;
    SlotData sa, sb;
    (void)probe_slots(root, sa, sb);
    if (sa.kind == SlotKind::io_err) return sa.err;
    if (sb.kind == SlotKind::io_err) return sb.err;
    if (sa.kind == SlotKind::valid) out.push_back(std::move(sa.rec));
    if (sb.kind == SlotKind::valid) out.push_back(std::move(sb.rec));
    const bool one_c_one_z = (sa.kind == SlotKind::corrupt && sb.kind == SlotKind::empty) || (sb.kind == SlotKind::corrupt && sa.kind == SlotKind::empty);
    if (out.empty() && ((sa.kind != SlotKind::corrupt && sb.kind != SlotKind::corrupt) || one_c_one_z)) {
        std::string bytes;
        Status ls = platform::read_file(root + "/record", max_record_bytes, bytes);
        if (ls.ok()) {
            CoreRecord leg;
            if (decode(bytes, leg).ok()) out.push_back(std::move(leg));
        } else if (ls.code != Code::not_found) return ls;
    }
    return {};
}
Status save(const std::string& root, const CoreRecord& rec, const WriteOptions& opts) { return persist(root, nullptr, &rec, opts); }
Status update(const std::string& root, const std::function<Status(CoreRecord&)>& fn, const WriteOptions& opts) { return persist(root, fn, nullptr, opts); }

Status parse_config(const std::string& text, const std::string& source, Config& out) {
    if (text.size() > max_config_bytes) return refuse(Code::too_long, source + ": config exceeds 64 KiB limit");
    Config cfg; std::vector<std::string> seen;
    const struct { const char* name; std::int64_t* dst; } nums[] = {
        {"first_start_deadline_ms", &cfg.first_start_deadline_ms},
        {"first_start_poll_ms", &cfg.first_start_poll_ms},
        {"probation_ms", &cfg.probation_ms},
        {"heartbeat_timeout_ms", &cfg.heartbeat_timeout_ms},
    };
    const struct { const char* name; std::uint64_t* dst; std::uint64_t min_v; } sizes[] = {
        {"ballast_bytes", &cfg.ballast_bytes, 0},
        {"slot_bytes", &cfg.slot_bytes, min_slot_bytes},
    };
    for (std::size_t pos = 0, ln = 1; pos < text.size(); ++ln) {
        const std::size_t end = text.find('\n', pos);
        std::string_view line(text.data() + pos, (end == std::string_view::npos ? text.size() : end) - pos);
        pos = (end == std::string::npos) ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        for (unsigned char c : line) if (c == '\0' || (c < 0x20 && c != '\t') || c == 0x7f) return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": control byte not allowed");
        if ((line = trim_ws(line)).empty() || line[0] == '#') continue;
        const std::size_t sep = line.find_first_of(" \t");
        if (sep == std::string_view::npos) return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": key missing value");
        const std::string key(line.substr(0, sep)); const std::string_view val = trim_ws(line.substr(sep));
        for (const auto& k : seen) if (k == key) return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": duplicate key '" + key + "'");
        seen.push_back(key);
        std::int64_t* dst_num = nullptr; for (const auto& n : nums) if (key == n.name) dst_num = n.dst;
        std::uint64_t* dst_sz = nullptr; std::uint64_t min_sz = 0;
        for (const auto& sz : sizes) if (key == sz.name) { dst_sz = sz.dst; min_sz = sz.min_v; }
        auto parse_bound = [&](std::uint64_t lo, std::uint64_t hi, std::uint64_t& out_v) -> Status {
            for (char c : val) if (c < '0' || c > '9') return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": '" + key + "' must be integer");
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), out_v);
            if (ec != std::errc{} || ptr != val.data() + val.size() || out_v < lo || out_v > hi)
                return refuse(Code::invalid, source + " line " + std::to_string(ln) + ": '" + key + "' out of range");
            return {};
        };
        std::uint64_t pv = 0;
        if (dst_num) { if (Status ps = parse_bound(1, 86400000ULL, pv); !ps.ok()) return ps; *dst_num = static_cast<std::int64_t>(pv); }
        else if (dst_sz) { if (Status ps = parse_bound(min_sz, max_record_bytes * 16, pv); !ps.ok()) return ps; *dst_sz = pv; }
        else ++cfg.unknown_keys;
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
