#include "attention_record.h"

#include <utility>

namespace nexus::app::sync {

const char* attention_reason_name(AttentionReason r) noexcept {
    switch (r) {
        case AttentionReason::None: return "";
        case AttentionReason::Question: return "question";
        case AttentionReason::Finished: return "finished";
        case AttentionReason::Failed: return "failed";
    }
    return "";
}

store::Bytes encode_attention_record(const AttentionRecord& rec) {
    store::Writer w;
    w.u8(1u);
    w.u64(rec.session_id);
    w.u8(static_cast<std::uint8_t>(rec.mark.level));
    w.u8(static_cast<std::uint8_t>(rec.mark.reason));
    w.u64(rec.mark.seq);
    w.str(rec.mark.text);
    w.str(rec.code);
    return w.take();
}

bool decode_attention_record(store::ByteSpan data, AttentionRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    AttentionRecord rec;
    rec.session_id = r.u64();
    const std::uint8_t level = r.u8();
    const std::uint8_t reason = r.u8();
    rec.mark.seq = r.u64();
    rec.mark.text = r.str();
    rec.code = r.str();
    if (!r.ok() || !r.done() || rec.session_id == 0 || rec.mark.seq == 0) return false;
    if (level != static_cast<std::uint8_t>(AttentionLevel::NeedsYou)) return false;
    if (reason < static_cast<std::uint8_t>(AttentionReason::Question) ||
        reason > static_cast<std::uint8_t>(AttentionReason::Failed)) {
        return false;
    }
    rec.mark.level = AttentionLevel::NeedsYou;
    rec.mark.reason = static_cast<AttentionReason>(reason);
    out = std::move(rec);
    return true;
}

store::Bytes encode_attention_number(std::uint64_t value) {
    store::Writer w;
    w.u8(1u);
    w.u64(value);
    return w.take();
}

bool decode_attention_number(store::ByteSpan data, std::uint64_t& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    const std::uint64_t value = r.u64();
    if (!r.ok() || !r.done()) return false;
    out = value;
    return true;
}

}  // namespace nexus::app::sync
