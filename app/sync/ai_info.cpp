#include "ai_info.h"

#include "sync.h"

#include <algorithm>
#include <utility>

namespace nexus::app::sync {

const char* ai_readiness_name(AiReadiness r) noexcept {
    switch (r) {
        case AiReadiness::Unknown: return "unknown";
        case AiReadiness::Checking: return "checking";
        case AiReadiness::Ready: return "ready";
        case AiReadiness::NotReady: return "not_ready";
    }
    return "unknown";
}

store::Bytes encode_ai_info_record(const AiInfoRecord& rec) {
    store::Writer w;
    w.u8(1u);
    w.str(rec.ai);
    w.u32(rec.order);
    w.u8(rec.can_auto_account ? 1u : 0u);
    w.u32(static_cast<std::uint32_t>(rec.accounts.size()));
    for (const LinkedAccount& a : rec.accounts) {
        w.str(a.name);
        w.str(a.label);
        w.str(a.email);
        w.str(a.provider);
        w.u8(a.needs_sign_in ? 1u : 0u);
    }
    w.u8(static_cast<std::uint8_t>(rec.readiness));
    w.str(rec.cause.check);
    w.str(rec.cause.harness);
    w.str(rec.cause.account);
    w.str(rec.cause.path);
    w.str(rec.cause.error);
    w.str(rec.cause.place);
    w.u8(rec.cause.opened ? 1u : 0u);
    w.str(rec.cause.machine);
    w.str(rec.cause.default_home);
    return w.take();
}

bool decode_ai_info_record(store::ByteSpan data, AiInfoRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    AiInfoRecord rec;
    rec.ai = r.str();
    rec.order = r.u32();
    const std::uint8_t can_auto = r.u8();
    const std::uint32_t n = r.u32();
    if (!r.ok() || can_auto > 1u) return false;
    rec.can_auto_account = can_auto == 1u;
    // No reserve: the count is the sender's word, and a short record ends the loop at its first missing byte.
    for (std::uint32_t i = 0; i < n; ++i) {
        LinkedAccount a;
        a.name = r.str();
        a.label = r.str();
        a.email = r.str();
        a.provider = r.str();
        const std::uint8_t needs = r.u8();
        if (!r.ok() || needs > 1u || a.name.empty()) return false;
        a.needs_sign_in = needs == 1u;
        rec.accounts.push_back(std::move(a));
    }
    const std::uint8_t readiness = r.u8();
    rec.cause.check = r.str();
    rec.cause.harness = r.str();
    rec.cause.account = r.str();
    rec.cause.path = r.str();
    rec.cause.error = r.str();
    rec.cause.place = r.str();
    const std::uint8_t opened = r.u8();
    rec.cause.machine = r.str();
    rec.cause.default_home = r.str();
    if (!r.ok() || !r.done() || rec.ai.empty() || opened > 1u) return false;
    rec.cause.opened = opened == 1u;
    // A value this build does not know claims least (v1's rule for a later server's readiness).
    rec.readiness = readiness > static_cast<std::uint8_t>(AiReadiness::NotReady) ? AiReadiness::Unknown
                                                                                : static_cast<AiReadiness>(readiness);
    out = std::move(rec);
    return true;
}

std::vector<AiInfoRecord> read_replicated_ai_infos(const WindowSync& win) {
    std::vector<AiInfoRecord> out;
    for (const store::Record& rec : win.list(kKindAiInfo)) {
        AiInfoRecord a;
        if (decode_ai_info_record(rec.value, a) && a.ai == rec.key) out.push_back(std::move(a));
    }
    std::sort(out.begin(), out.end(), [](const AiInfoRecord& a, const AiInfoRecord& b) {
        return a.order != b.order ? a.order < b.order : a.ai < b.ai;
    });
    return out;
}

}  // namespace nexus::app::sync
