#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4305)
#endif
#include "gen/LinkTable.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#include "link/link.h"
#include "platform/internal.h"

namespace nexus::core::link {
namespace {

constexpr std::size_t kFrameHeaderBytes = kTimingBytes + kFragmentHeaderBytes, kMaxAssemblySlots = 8, kMaxMeasureRegionBytes = kMaxInstructionBytes * 4;
void put_u16_be(std::uint8_t* d, std::uint16_t v) noexcept { d[0] = static_cast<std::uint8_t>(v >> 8); d[1] = static_cast<std::uint8_t>(v); }
void put_u64_be(std::uint8_t* d, std::uint64_t v) noexcept { for (int i = 7; i >= 0; --i) { d[i] = static_cast<std::uint8_t>(v); v >>= 8; } }
std::uint16_t get_u16_be(const std::uint8_t* s) noexcept { return static_cast<std::uint16_t>((static_cast<std::uint16_t>(s[0]) << 8) | s[1]); }
std::uint64_t get_u64_be(const std::uint8_t* s) noexcept { std::uint64_t v = 0; for (int i = 0; i < 8; ++i) v = (v << 8) | s[i]; return v; }

struct LinkScratch {
    static constexpr std::size_t kSeg = corelink::kTableSegmentSize, kSm = 32768;
    std::uint8_t* seg = nullptr; bool seg_busy = false; std::size_t seg_dirty = 0;
    std::array<std::uint8_t*, 4> sm{}; std::array<std::size_t, 4> sm_dirty{}; std::array<bool, 4> sm_busy{};
    ~LinkScratch() { std::free(seg); for (auto* p : sm) std::free(p); }
    void* alloc(std::int64_t bytes) {
        if (bytes <= 0) return nullptr;
        const auto n = static_cast<std::size_t>(bytes);
        if (n == kSeg && !seg_busy) { if (!seg) seg = static_cast<std::uint8_t*>(std::calloc(1, kSeg)); if (!seg) return nullptr; seg_busy = true; seg_dirty = kSeg; return seg; }
        if (n <= kSm) for (int i = 0; i < 4; ++i) if (!sm_busy[i]) { if (!sm[i]) sm[i] = static_cast<std::uint8_t*>(std::calloc(1, kSm)); if (!sm[i]) return nullptr; sm_busy[i] = true; sm_dirty[i] = n; return sm[i]; }
        return std::calloc(1, n);
    }
    void release(void* p) {
        if (!p) return;
        if (seg && p == seg) { if (seg_dirty) std::memset(seg, 0, seg_dirty); seg_busy = false; return; }
        for (int i = 0; i < 4; ++i) if (sm[i] && p == sm[i]) { if (sm_dirty[i]) std::memset(p, 0, sm_dirty[i]); sm_busy[i] = false; return; }
        std::free(p);
    }
    template <typename B> void trim(const B& b) {
        const std::uint32_t cur = b.arena.cursor.load(std::memory_order_relaxed);
        if ((cur >> corelink::kTableSegmentBits) == 0 && b.arena.segments[0].load(std::memory_order_relaxed) == seg)
            seg_dirty = (cur <= corelink::kTableSlabBytes) ? std::min<std::size_t>(b.main.next, kSeg) : std::min<std::size_t>(cur, kSeg);
    }
    corelink::TableAllocator allocator() {
        return {[](void* c, std::int64_t n) { return static_cast<LinkScratch*>(c)->alloc(n); },
                [](void* c, void* p) { static_cast<LinkScratch*>(c)->release(p); }, this};
    }
};
LinkScratch& link_scratch() { thread_local LinkScratch s; return s; }

bool copy_bytes(corelink::TableWorker& w, corelink::TableRef& slot, const std::vector<std::uint8_t>& src) {
    if (src.empty()) return true;
    std::uint8_t* p = corelink::TableBytesEmplace(w, slot, static_cast<int64_t>(src.size()));
    if (!p) return false;
    std::memcpy(p, src.data(), src.size());
    return true;
}

}  // namespace

Status encode_diff(const WireDiff& diff, std::vector<std::uint8_t>& out) {
    out.clear(); LinkScratch& sc = link_scratch();
    corelink::LinkDiffBuilder b(sc.allocator());
    corelink::LinkDiff* root = b.GetRoot();
    auto fail = [&](Code c, const char* m) { sc.trim(b); return Status{c, 0, m}; };
    if (!root) return fail(Code::os, "alloc failed");
    for (const auto& op : diff.opens) { auto* d = corelink::LinkDiffOpensAdd(b.main, root->opens); if (!d) return fail(Code::os, "alloc open"); d->id = op.id; if (!op.name.empty() && !corelink::TableStringEmplace(b.main, d->name, op.name.data(), static_cast<int64_t>(op.name.size()))) return fail(Code::os, "alloc name"); }
    for (const auto& ch : diff.chunks) { auto* d = corelink::LinkDiffChunksAdd(b.main, root->chunks); if (!d || !copy_bytes(b.main, d->data, ch.data)) return fail(Code::os, "alloc chunk"); d->id = ch.id; d->offset = ch.offset; }
    for (const auto& cl : diff.closes) { auto* d = corelink::LinkDiffClosesAdd(b.main, root->closes); if (!d) return fail(Code::os, "alloc close"); d->id = cl.id; d->eof_offset = cl.eof_offset; }
    for (const auto& ack : diff.acks) { auto* d = corelink::LinkDiffAcksAdd(b.main, root->acks); if (!d) return fail(Code::os, "alloc ack"); d->id = ack.id; d->received = ack.received; d->window = ack.window; }
    std::int64_t n = corelink::LinkDiffMeasure(b);
    if (n < 0 || static_cast<std::size_t>(n) > kMaxInstructionBytes) return fail(Code::protocol, "diff too large");
    out.resize(static_cast<std::size_t>(n));
    if (corelink::LinkDiffSave(b, out.data(), n) != n) { out.clear(); return fail(Code::protocol, "save failed"); }
    sc.trim(b);
    return Status{};
}

namespace detail {
Status decode_diff_cached(const std::uint8_t* data, std::size_t size, WireDiff& out, std::vector<std::vector<std::uint8_t>>& stash) {
    for (auto& c : out.chunks) if (c.data.capacity() > 0) stash.push_back(std::move(c.data));
    out.opens.clear(); out.chunks.clear(); out.closes.clear(); out.acks.clear();
    if (size == 0) return Status{};
    if (!data || size > kMaxInstructionBytes) return Status{Code::protocol, 0, "bad diff size"};
    corelink::TableRefuseReason why = corelink::ok;
    const std::int64_t sz64 = static_cast<std::int64_t>(size);
    const std::int64_t need = corelink::LinkDiffLoadMeasure(data, sz64, nullptr, &why);
    if (need <= 0 || static_cast<std::uint64_t>(need) > kMaxMeasureRegionBytes) return Status{Code::protocol, 0, "diff wire rejected"};
    alignas(corelink::kTableAlign) std::array<std::uint8_t, 16384> stack_reg;
    std::unique_ptr<std::uint8_t, void (*)(void*)> heap_reg(nullptr, &std::free);
    if (static_cast<std::size_t>(need) > stack_reg.size()) {
        heap_reg.reset(static_cast<std::uint8_t*>(std::calloc(1, static_cast<std::size_t>(need))));
        if (!heap_reg) return Status{Code::os, 0, "diff region alloc failed"};
    }
    std::uint8_t* rp = static_cast<std::size_t>(need) <= stack_reg.size() ? stack_reg.data() : heap_reg.get();
    corelink::TableReport report;
    const corelink::LinkDiff* root = corelink::LinkDiffLoad(rp, need, data, sz64, &report);
    if (!root || report.damaged || report.refused || report.missing_required > 0) return Status{Code::protocol, 0, "diff wire rejected"};
    const corelink::LinkDiff& src = *root;
    for (int32_t i = 0; i < src.opens.size(); ++i) {
        corelink::TableStringView s = corelink::TableStringAt(src.opens[i].name);
        out.opens.push_back({src.opens[i].id, (s.data && s.length > 0) ? std::string(s.data, static_cast<std::size_t>(s.length)) : ""});
    }
    out.chunks.resize(static_cast<std::size_t>(src.chunks.size()));
    for (int32_t i = 0; i < src.chunks.size(); ++i) {
        auto& c = out.chunks[static_cast<std::size_t>(i)];
        c.id = src.chunks[i].id; c.offset = src.chunks[i].offset;
        if (!stash.empty()) { c.data = std::move(stash.back()); stash.pop_back(); }
        corelink::TableBytesView v = corelink::TableBytesAt(src.chunks[i].data);
        if (v.data && v.length > 0) c.data.assign(v.data, v.data + static_cast<std::size_t>(v.length)); else c.data.clear();
    }
    for (int32_t i = 0; i < src.closes.size(); ++i) out.closes.push_back({src.closes[i].id, src.closes[i].eof_offset});
    for (int32_t i = 0; i < src.acks.size(); ++i) out.acks.push_back({src.acks[i].id, src.acks[i].received, src.acks[i].window});
    return Status{};
}
}  // namespace detail

Status decode_diff(const std::uint8_t* data, std::size_t size, WireDiff& out) {
    std::vector<std::vector<std::uint8_t>> unused;
    return detail::decode_diff_cached(data, size, out, unused);
}

Status encode_instruction(const WireInstruction& inst, std::vector<std::uint8_t>& out) {
    out.clear(); if (inst.diff.size() > kMaxInstructionBytes || inst.chaff.size() > kMaxInstructionBytes - inst.diff.size()) return Status{Code::protocol, 0, "too large"};
    LinkScratch& sc = link_scratch();
    corelink::InstructionBuilder b(sc.allocator());
    corelink::Instruction* root = b.GetRoot();
    auto fail = [&](Code c, const char* m) { sc.trim(b); return Status{c, 0, m}; };
    if (!root) return fail(Code::os, "alloc failed");
    root->protocol_version = inst.protocol_version; root->old_num = inst.old_num; root->new_num = inst.new_num;
    root->ack_num = inst.ack_num; root->throwaway_num = inst.throwaway_num;
    if (!copy_bytes(b.main, root->diff, inst.diff) || !copy_bytes(b.main, root->chaff, inst.chaff)) return fail(Code::os, "blob alloc failed");
    std::int64_t n = corelink::InstructionMeasure(b);
    if (n < 0 || static_cast<std::size_t>(n) > kMaxInstructionBytes) return fail(Code::protocol, "too large");
    out.resize(static_cast<std::size_t>(n));
    if (corelink::InstructionSave(b, out.data(), n) != n) { out.clear(); return fail(Code::protocol, "save failed"); }
    sc.trim(b);
    return Status{};
}

Status decode_instruction(const std::uint8_t* data, std::size_t size, WireInstruction& out) {
    out.protocol_version = kProtocolVersion; out.old_num = out.new_num = out.ack_num = out.throwaway_num = 0;
    out.diff.clear(); out.chaff.clear();
    if (!data || size == 0 || size > kMaxInstructionBytes) return Status{Code::protocol, 0, "bad instruction size"};
    corelink::TableRefuseReason why = corelink::ok;
    const std::int64_t sz64 = static_cast<std::int64_t>(size);
    const std::int64_t need = corelink::InstructionLoadMeasure(data, sz64, nullptr, &why);
    if (need <= 0 || static_cast<std::uint64_t>(need) > kMaxMeasureRegionBytes) return Status{Code::protocol, 0, "instruction wire rejected"};
    alignas(corelink::kTableAlign) std::array<std::uint8_t, 16384> stack_reg;
    std::unique_ptr<std::uint8_t, void (*)(void*)> heap_reg(nullptr, &std::free);
    if (static_cast<std::size_t>(need) > stack_reg.size()) {
        heap_reg.reset(static_cast<std::uint8_t*>(std::calloc(1, static_cast<std::size_t>(need))));
        if (!heap_reg) return Status{Code::os, 0, "instruction region alloc failed"};
    }
    std::uint8_t* rp = static_cast<std::size_t>(need) <= stack_reg.size() ? stack_reg.data() : heap_reg.get();
    corelink::TableReport report;
    const corelink::Instruction* root = corelink::InstructionLoad(rp, need, data, sz64, &report);
    if (!root || report.damaged || report.refused || report.missing_required > 0) return Status{Code::protocol, 0, "instruction wire rejected"};
    const corelink::Instruction& src = *root;
    if (src.protocol_version != kProtocolVersion) return Status{Code::protocol, 0, "unsupported protocol version"};
    out.protocol_version = src.protocol_version; out.old_num = src.old_num; out.new_num = src.new_num;
    out.ack_num = src.ack_num; out.throwaway_num = src.throwaway_num;
    corelink::TableBytesView dv = corelink::TableBytesAt(src.diff), cv = corelink::TableBytesAt(src.chaff);
    if (dv.data && dv.length > 0) out.diff.assign(dv.data, dv.data + static_cast<std::size_t>(dv.length));
    if (cv.data && cv.length > 0) out.chaff.assign(cv.data, cv.data + static_cast<std::size_t>(cv.length));
    return Status{};
}

namespace detail {
Status slice_fragments_cached(std::uint64_t fragment_id, std::uint16_t timestamp_ms, std::uint16_t timestamp_reply_ms,
                              const std::vector<std::uint8_t>& payload, std::size_t max_frag_payload,
                              std::vector<std::vector<std::uint8_t>>& out_frames, std::vector<std::vector<std::uint8_t>>& pool) {
    for (auto& f : out_frames) if (f.capacity() > 0) pool.push_back(std::move(f));
    out_frames.clear(); if (max_frag_payload == 0) return Status{Code::invalid, 0, "zero fragment limit"};
    std::size_t count = payload.empty() ? 1 : ((payload.size() - 1) / max_frag_payload + 1);
    if (count > kMaxFragmentsPerMessage) return Status{Code::protocol, 0, "exceeds max fragments"};
    out_frames.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (!pool.empty()) { out_frames[i] = std::move(pool.back()); pool.pop_back(); }
        std::size_t off = i * max_frag_payload, len = payload.empty() ? 0 : std::min(max_frag_payload, payload.size() - off);
        std::vector<std::uint8_t>& frame = out_frames[i];
        frame.resize(kFrameHeaderBytes + len);
        put_u16_be(frame.data(), timestamp_ms); put_u16_be(frame.data() + 2, timestamp_reply_ms);
        put_u64_be(frame.data() + 4, fragment_id);
        put_u16_be(frame.data() + 12, static_cast<std::uint16_t>(((i + 1 == count) ? 0x8000u : 0u) | (i & 0x7FFFu)));
        if (len > 0) std::memcpy(frame.data() + kFrameHeaderBytes, payload.data() + off, len);
    }
    return Status{};
}
}  // namespace detail

Status slice_fragments(std::uint64_t fragment_id, std::uint16_t timestamp_ms, std::uint16_t timestamp_reply_ms,
                       const std::vector<std::uint8_t>& payload, std::size_t max_frag_payload, std::vector<std::vector<std::uint8_t>>& out_frames) {
    std::vector<std::vector<std::uint8_t>> unused;
    return detail::slice_fragments_cached(fragment_id, timestamp_ms, timestamp_reply_ms, payload, max_frag_payload, out_frames, unused);
}

Status parse_fragment_frame(const std::uint8_t* frame, std::size_t size, DecodedFragment& out) {
    out = DecodedFragment{}; if (!frame || size < kFrameHeaderBytes) return Status{Code::protocol, 0, "truncated frame"};
    out.timestamp_ms = get_u16_be(frame); out.timestamp_reply_ms = get_u16_be(frame + 2); out.fragment_id = get_u64_be(frame + 4);
    std::uint16_t tag = get_u16_be(frame + 12);
    out.final = (tag & 0x8000u) != 0; out.fragment_num = static_cast<std::uint16_t>(tag & 0x7FFFu);
    out.payload = frame + kFrameHeaderBytes; out.payload_len = size - kFrameHeaderBytes;
    return Status{};
}

void FragmentAssembly::Slot::release() noexcept {
    active = false; has_total = false; total = 0; got = 0; total_bytes = 0;
    std::size_t cap = 0; for (const auto& p : parts) cap += p.capacity();
    if (parts.capacity() > 8u || cap > 8192u) { std::vector<bool>{}.swap(have); std::vector<std::vector<std::uint8_t>>{}.swap(parts); return; }
    std::fill(have.begin(), have.end(), false);
    for (auto& p : parts) p.clear();
}
std::size_t FragmentAssembly::retained_bytes() const noexcept {
    std::size_t cap = 0; for (const auto& s : slots_) for (const auto& p : s.parts) cap += p.capacity();
    return cap;
}
Status FragmentAssembly::feed(const DecodedFragment& frag, bool& complete, std::vector<std::uint8_t>& out_payload) {
    complete = false; out_payload.clear();
    if (frag.fragment_num >= kMaxFragmentsPerMessage || frag.payload_len > kMaxInstructionBytes) return Status{Code::protocol, 0, "fragment bounds exceeded"};
    if (frag.fragment_num == 0 && frag.final) { out_payload.assign(frag.payload, frag.payload + frag.payload_len); complete = true; return Status{}; }
    ++clock_;
    auto it = std::find_if(slots_.begin(), slots_.end(), [&](const Slot& s) { return s.active && s.id == frag.fragment_id; });
    if (it == slots_.end()) {
        it = std::find_if(slots_.begin(), slots_.end(), [](const Slot& s) { return !s.active; });
        if (it == slots_.end()) {
            if (slots_.size() >= kMaxAssemblySlots) { it = std::min_element(slots_.begin(), slots_.end(), [](const Slot& a, const Slot& b) { return a.last_seen < b.last_seen; }); it->release(); }
            else { slots_.emplace_back(); it = slots_.end() - 1; }
        }
        it->active = true; it->id = frag.fragment_id;
    }
    Slot& slot = *it; slot.last_seen = clock_;
    if (slot.has_total && frag.fragment_num >= slot.total) { slot.release(); return Status{Code::protocol, 0, "fragment past final"}; }
    if (frag.final) {
        std::uint16_t needed = static_cast<std::uint16_t>(frag.fragment_num + 1);
        std::size_t highest = 0; for (std::size_t i = 0; i < slot.have.size(); ++i) if (slot.have[i]) highest = i + 1;
        if ((slot.has_total && slot.total != needed) || needed < highest) { slot.release(); return Status{Code::protocol, 0, "inconsistent final"}; }
        slot.has_total = true; slot.total = needed;
    }
    if (frag.fragment_num < slot.have.size() && slot.have[frag.fragment_num]) return Status{};
    if (frag.payload_len > kMaxInstructionBytes - slot.total_bytes) { slot.release(); return Status{Code::protocol, 0, "message too large"}; }
    if (slot.have.size() <= frag.fragment_num) { slot.have.resize(frag.fragment_num + 1, false); slot.parts.resize(frag.fragment_num + 1); }
    slot.have[frag.fragment_num] = true;
    slot.parts[frag.fragment_num].assign(frag.payload, frag.payload + frag.payload_len);
    slot.total_bytes += frag.payload_len; ++slot.got;
    if (slot.has_total && slot.got == slot.total) {
        out_payload.reserve(slot.total_bytes);
        for (std::uint16_t i = 0; i < slot.total; ++i) out_payload.insert(out_payload.end(), slot.parts[i].begin(), slot.parts[i].end());
        slot.release(); complete = true;
    }
    return Status{};
}

Status Aes256OcbCipher::create(const std::vector<std::uint8_t>& key, Aes256OcbCipher& out) {
    if (key.size() != kAes256KeyBytes) return Status{Code::invalid, 0, "Aes256OcbCipher: post-quantum policy requires 256-bit (32-byte) key"};
    nexus::core::crypto::Status s = out.session_.init(key.data(), key.size());
    if (!s.ok()) return Status{Code::invalid, 0, s.what};
    platform::Status rs = platform::random_bytes(out.salt_, sizeof out.salt_);  // this run's salt (link.h)
    return rs.ok() ? Status{} : Status{Code::os, rs.os_error, "Aes256OcbCipher: no salt: " + rs.what};
}

Status Aes256OcbCipher::seal(std::uint64_t dseq, const std::uint8_t* pt, std::size_t pt_len, std::vector<std::uint8_t>& out) {
    if (pt_len > 0 && pt == nullptr) return Status{Code::invalid, 0, "Aes256OcbCipher::seal: null plaintext"};
    if (pt_len > std::numeric_limits<std::size_t>::max() - kWireNonceBytes - kWireTagBytes) return Status{Code::invalid, 0, "Aes256OcbCipher::seal: packet length overflow"};
    // Sealed into `out` itself (its storage is kept from packet to packet) unless the plaintext lies inside it.
    const bool alias = pt_len > 0 && !out.empty() && pt >= out.data() && pt < out.data() + out.size();
    std::vector<std::uint8_t> tmp;
    std::vector<std::uint8_t>& packet = alias ? tmp : out;
    packet.resize(kWireNonceBytes + pt_len + kWireTagBytes);
    std::memcpy(packet.data(), salt_, kWireSaltBytes);
    put_u64_be(packet.data() + kWireSaltBytes, dseq);
    nexus::core::crypto::Status s = session_.seal(packet.data(), nullptr, 0, pt, pt_len, packet.data() + kWireNonceBytes,
                                                  packet.data() + kWireNonceBytes + pt_len);
    if (!s.ok()) {
        secure_zero(packet.data(), packet.size());
        using C = nexus::core::crypto::Code;
        return (s.code == C::nonce_reused || s.code == C::limit_exceeded) ? Status{Code::nonce_exhausted, 0, s.what} : Status{Code::invalid, 0, s.what};
    }
    if (alias) out = std::move(tmp);
    return Status{};
}

Status Aes256OcbCipher::open(const std::uint8_t* pkt, std::size_t len, std::uint64_t& dseq, std::vector<std::uint8_t>& out) {
    if (pkt == nullptr || len < kWireNonceBytes + kWireTagBytes) return Status{Code::invalid, 0, "Aes256OcbCipher::open: short packet"};
    const std::size_t ct_len = len - kWireNonceBytes - kWireTagBytes;
    out.resize(ct_len);
    nexus::core::crypto::Status s = session_.open(pkt, nullptr, 0, pkt + kWireNonceBytes, ct_len, pkt + kWireNonceBytes + ct_len,
                                                  out.data());
    if (!s.ok()) {
        out.clear();
        return (s.code == nexus::core::crypto::Code::auth_failed) ? Status{Code::auth_failed, 0, s.what} : Status{Code::invalid, 0, s.what};
    }
    dseq = get_u64_be(pkt + kWireSaltBytes);
    return Status{};
}

}  // namespace nexus::core::link
