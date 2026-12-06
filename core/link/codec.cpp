#include <algorithm>
#include <cstring>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4305)
#endif
#include "gen/LinkTable.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#include "link/link.h"

namespace nexus::core::link {
namespace {

constexpr std::size_t kFrameHeaderBytes = kTimingBytes + kFragmentHeaderBytes, kMaxAssemblySlots = 8;

void put_u16_be(std::uint8_t* dst, std::uint16_t v) noexcept { dst[0] = static_cast<std::uint8_t>((v >> 8) & 0xFFu); dst[1] = static_cast<std::uint8_t>(v & 0xFFu); }
void put_u64_be(std::uint8_t* dst, std::uint64_t v) noexcept { for (int i = 7; i >= 0; --i) { dst[i] = static_cast<std::uint8_t>(v & 0xFFu); v >>= 8; } }
std::uint16_t get_u16_be(const std::uint8_t* s) noexcept { return static_cast<std::uint16_t>((static_cast<std::uint16_t>(s[0]) << 8) | s[1]); }
std::uint64_t get_u64_be(const std::uint8_t* s) noexcept { std::uint64_t v = 0; for (int i = 0; i < 8; ++i) v = (v << 8) | s[i]; return v; }

template <typename T>
struct TableRootGuard {
    const T* root = nullptr;
    ~TableRootGuard() { if (root) corelink::table_release(corelink::TableDefaultAllocator(), const_cast<T*>(root)); }
};

bool copy_bytes(corelink::TableWorker& w, corelink::TableRef& slot, const std::vector<std::uint8_t>& src) {
    if (src.empty()) return true;
    std::uint8_t* p = corelink::TableBytesEmplace(w, slot, static_cast<int64_t>(src.size()));
    if (!p) return false;
    std::memcpy(p, src.data(), src.size());
    return true;
}

}  // namespace

Status encode_diff(const WireDiff& diff, std::vector<std::uint8_t>& out) {
    out.clear();
    corelink::LinkDiffBuilder b;
    corelink::LinkDiff* root = b.GetRoot();
    if (!root) return Status{Code::os, 0, "alloc failed"};
    for (const auto& op : diff.opens) {
        auto* d = corelink::LinkDiffOpensAdd(b.main, root->opens);
        if (!d) return Status{Code::os, 0, "alloc open failed"};
        d->id = op.id;
        if (!op.name.empty() && !corelink::TableStringEmplace(b.main, d->name, op.name.data(), static_cast<int64_t>(op.name.size()))) return Status{Code::os, 0, "alloc name"};
    }
    for (const auto& ch : diff.chunks) {
        auto* d = corelink::LinkDiffChunksAdd(b.main, root->chunks);
        if (!d || !copy_bytes(b.main, d->data, ch.data)) return Status{Code::os, 0, "alloc chunk"};
        d->id = ch.id;
        d->offset = ch.offset;
    }
    for (const auto& cl : diff.closes) {
        auto* d = corelink::LinkDiffClosesAdd(b.main, root->closes);
        if (!d) return Status{Code::os, 0, "alloc close"};
        d->id = cl.id;
        d->eof_offset = cl.eof_offset;
    }
    for (const auto& ack : diff.acks) {
        auto* d = corelink::LinkDiffAcksAdd(b.main, root->acks);
        if (!d) return Status{Code::os, 0, "alloc ack"};
        d->id = ack.id;
        d->received = ack.received;
        d->window = ack.window;
    }
    if (!b.Lock()) return Status{Code::os, 0, "lock failed"};
    std::int64_t n = corelink::LinkDiffMeasure(b);
    if (n < 0 || static_cast<std::size_t>(n) > kMaxInstructionBytes) return Status{Code::protocol, 0, "diff too large"};
    out.resize(static_cast<std::size_t>(n));
    if (corelink::LinkDiffSave(b, out.data(), n) != n) { out.clear(); return Status{Code::protocol, 0, "save failed"}; }
    return Status{};
}

Status decode_diff(const std::uint8_t* data, std::size_t size, WireDiff& out) {
    out = WireDiff{};
    if (size == 0) return Status{};
    if (!data || size > kMaxInstructionBytes) return Status{Code::protocol, 0, "bad diff size"};
    corelink::TableRefuseReason why = corelink::ok;
    TableRootGuard<corelink::LinkDiff> guard{corelink::LinkDiffReadStrict(data, static_cast<int64_t>(size), &why)};
    if (!guard.root) return Status{Code::protocol, 0, "diff wire rejected"};
    const corelink::LinkDiff& src = *guard.root;
    for (int32_t i = 0; i < src.opens.size(); ++i) {
        corelink::TableStringView s = corelink::TableStringAt(src.opens[i].name);
        out.opens.push_back({src.opens[i].id, (s.data && s.length > 0) ? std::string(s.data, static_cast<std::size_t>(s.length)) : ""});
    }
    for (int32_t i = 0; i < src.chunks.size(); ++i) {
        corelink::TableBytesView v = corelink::TableBytesAt(src.chunks[i].data);
        WireChannelChunk c{src.chunks[i].id, src.chunks[i].offset, {}};
        if (v.data && v.length > 0) c.data.assign(v.data, v.data + static_cast<std::size_t>(v.length));
        out.chunks.push_back(std::move(c));
    }
    for (int32_t i = 0; i < src.closes.size(); ++i) out.closes.push_back({src.closes[i].id, src.closes[i].eof_offset});
    for (int32_t i = 0; i < src.acks.size(); ++i) out.acks.push_back({src.acks[i].id, src.acks[i].received, src.acks[i].window});
    return Status{};
}

Status encode_instruction(const WireInstruction& inst, std::vector<std::uint8_t>& out) {
    out.clear();
    if (inst.diff.size() > kMaxInstructionBytes || inst.chaff.size() > kMaxInstructionBytes - inst.diff.size()) return Status{Code::protocol, 0, "too large"};
    corelink::InstructionBuilder b;
    corelink::Instruction* root = b.GetRoot();
    if (!root) return Status{Code::os, 0, "alloc failed"};
    root->protocol_version = inst.protocol_version;
    root->old_num = inst.old_num;
    root->new_num = inst.new_num;
    root->ack_num = inst.ack_num;
    root->throwaway_num = inst.throwaway_num;
    if (!copy_bytes(b.main, root->diff, inst.diff) || !copy_bytes(b.main, root->chaff, inst.chaff)) return Status{Code::os, 0, "blob alloc failed"};
    if (!b.Lock()) return Status{Code::os, 0, "lock failed"};
    std::int64_t n = corelink::InstructionMeasure(b);
    if (n < 0 || static_cast<std::size_t>(n) > kMaxInstructionBytes) return Status{Code::protocol, 0, "too large"};
    out.resize(static_cast<std::size_t>(n));
    if (corelink::InstructionSave(b, out.data(), n) != n) { out.clear(); return Status{Code::protocol, 0, "save failed"}; }
    return Status{};
}

Status decode_instruction(const std::uint8_t* data, std::size_t size, WireInstruction& out) {
    out = WireInstruction{};
    if (!data || size == 0 || size > kMaxInstructionBytes) return Status{Code::protocol, 0, "bad instruction size"};
    corelink::TableRefuseReason why = corelink::ok;
    TableRootGuard<corelink::Instruction> guard{corelink::InstructionReadStrict(data, static_cast<int64_t>(size), &why)};
    if (!guard.root) return Status{Code::protocol, 0, "instruction wire rejected"};
    const corelink::Instruction& src = *guard.root;
    if (src.protocol_version != kProtocolVersion) return Status{Code::protocol, 0, "unsupported protocol version"};
    out.protocol_version = src.protocol_version;
    out.old_num = src.old_num;
    out.new_num = src.new_num;
    out.ack_num = src.ack_num;
    out.throwaway_num = src.throwaway_num;
    corelink::TableBytesView dv = corelink::TableBytesAt(src.diff), cv = corelink::TableBytesAt(src.chaff);
    if (dv.data && dv.length > 0) out.diff.assign(dv.data, dv.data + static_cast<std::size_t>(dv.length));
    if (cv.data && cv.length > 0) out.chaff.assign(cv.data, cv.data + static_cast<std::size_t>(cv.length));
    return Status{};
}

Status slice_fragments(std::uint64_t fragment_id, std::uint16_t timestamp_ms, std::uint16_t timestamp_reply_ms,
                       const std::vector<std::uint8_t>& payload, std::size_t max_frag_payload,
                       std::vector<std::vector<std::uint8_t>>& out_frames) {
    out_frames.clear();
    if (max_frag_payload == 0) return Status{Code::invalid, 0, "zero fragment limit"};
    std::size_t count = payload.empty() ? 1 : ((payload.size() - 1) / max_frag_payload + 1);
    if (count > kMaxFragmentsPerMessage) return Status{Code::protocol, 0, "exceeds max fragments"};
    out_frames.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t off = i * max_frag_payload, len = payload.empty() ? 0 : std::min(max_frag_payload, payload.size() - off);
        std::vector<std::uint8_t> frame(kFrameHeaderBytes + len);
        put_u16_be(frame.data(), timestamp_ms);
        put_u16_be(frame.data() + 2, timestamp_reply_ms);
        put_u64_be(frame.data() + 4, fragment_id);
        put_u16_be(frame.data() + 12, static_cast<std::uint16_t>(((i + 1 == count) ? 0x8000u : 0u) | (i & 0x7FFFu)));
        if (len > 0) std::memcpy(frame.data() + kFrameHeaderBytes, payload.data() + off, len);
        out_frames.push_back(std::move(frame));
    }
    return Status{};
}

Status parse_fragment_frame(const std::uint8_t* frame, std::size_t size, DecodedFragment& out) {
    out = DecodedFragment{};
    if (!frame || size < kFrameHeaderBytes) return Status{Code::protocol, 0, "truncated frame"};
    out.timestamp_ms = get_u16_be(frame);
    out.timestamp_reply_ms = get_u16_be(frame + 2);
    out.fragment_id = get_u64_be(frame + 4);
    std::uint16_t tag = get_u16_be(frame + 12);
    out.final = (tag & 0x8000u) != 0;
    out.fragment_num = static_cast<std::uint16_t>(tag & 0x7FFFu);
    out.payload = frame + kFrameHeaderBytes;
    out.payload_len = size - kFrameHeaderBytes;
    return Status{};
}

Status FragmentAssembly::feed(const DecodedFragment& frag, bool& complete, std::vector<std::uint8_t>& out_payload) {
    complete = false;
    out_payload.clear();
    if (frag.fragment_num >= kMaxFragmentsPerMessage || frag.payload_len > kMaxInstructionBytes) return Status{Code::protocol, 0, "fragment bounds exceeded"};
    if (frag.fragment_num == 0 && frag.final) {
        out_payload.assign(frag.payload, frag.payload + frag.payload_len);
        complete = true;
        return Status{};
    }
    ++clock_;
    auto it = std::find_if(slots_.begin(), slots_.end(), [&](const Slot& s) { return s.id == frag.fragment_id; });
    if (it == slots_.end()) {
        if (slots_.size() >= kMaxAssemblySlots) {
            it = std::min_element(slots_.begin(), slots_.end(), [](const Slot& a, const Slot& b) { return a.last_seen < b.last_seen; });
            *it = Slot{};
        } else {
            slots_.emplace_back();
            it = slots_.end() - 1;
        }
        it->id = frag.fragment_id;
    }
    Slot& slot = *it;
    slot.last_seen = clock_;
    if (slot.has_total && frag.fragment_num >= slot.total) { slots_.erase(it); return Status{Code::protocol, 0, "fragment past final"}; }
    if (frag.final) {
        std::uint16_t needed = static_cast<std::uint16_t>(frag.fragment_num + 1);
        if ((slot.has_total && slot.total != needed) || needed < slot.have.size()) { slots_.erase(it); return Status{Code::protocol, 0, "inconsistent final"}; }
        slot.has_total = true;
        slot.total = needed;
    }
    if (frag.fragment_num < slot.have.size() && slot.have[frag.fragment_num]) return Status{};
    if (frag.payload_len > kMaxInstructionBytes - slot.total_bytes) { slots_.erase(it); return Status{Code::protocol, 0, "message too large"}; }
    if (slot.have.size() <= frag.fragment_num) { slot.have.resize(frag.fragment_num + 1, false); slot.parts.resize(frag.fragment_num + 1); }
    slot.have[frag.fragment_num] = true;
    slot.parts[frag.fragment_num].assign(frag.payload, frag.payload + frag.payload_len);
    slot.total_bytes += frag.payload_len;
    ++slot.got;
    if (slot.has_total && slot.got == slot.total) {
        out_payload.reserve(slot.total_bytes);
        for (std::uint16_t i = 0; i < slot.total; ++i) out_payload.insert(out_payload.end(), slot.parts[i].begin(), slot.parts[i].end());
        slots_.erase(it);
        complete = true;
    }
    return Status{};
}

Status Aes256OcbCipher::create(const std::vector<std::uint8_t>& key, Aes256OcbCipher& out) {
    if (key.size() != kAes256KeyBytes) {
        return Status{Code::invalid, 0, "Aes256OcbCipher: post-quantum policy requires 256-bit (32-byte) key"};
    }
    nexus::core::crypto::Status s = out.session_.init(key.data(), key.size());
    if (!s.ok()) return Status{Code::invalid, 0, s.what};
    return Status{};
}

Status Aes256OcbCipher::seal(std::uint64_t dseq, const std::uint8_t* pt, std::size_t pt_len, std::vector<std::uint8_t>& out) {
    nexus::core::crypto::Status s = session_.seal_mosh(dseq, pt, pt_len, out);
    if (s.ok()) return Status{};
    using C = nexus::core::crypto::Code;
    return (s.code == C::nonce_reused || s.code == C::limit_exceeded) ? Status{Code::nonce_exhausted, 0, s.what}
                                                                      : Status{Code::invalid, 0, s.what};
}

Status Aes256OcbCipher::open(const std::uint8_t* pkt, std::size_t len, std::uint64_t& dseq, std::vector<std::uint8_t>& out) {
    nexus::core::crypto::Status s = session_.open_mosh(pkt, len, dseq, out);
    if (s.ok()) return Status{};
    return (s.code == nexus::core::crypto::Code::auth_failed) ? Status{Code::auth_failed, 0, s.what}
                                                              : Status{Code::invalid, 0, s.what};
}

}  // namespace nexus::core::link
