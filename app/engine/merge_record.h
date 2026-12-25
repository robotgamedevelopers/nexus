// /merge's durable record (docs/design/nexus-2-sessions-and-addresses.md; v1.0.80 docs/merge.md "nexus:merge:*"):
// the sessions a merge archived, which of them it stopped, and the prompts its stops dropped, so a restart finishes
// the merge instead of losing or doubling them. Pure encode/decode over app/store's codec; the engine writes one when
// a merge starts, marks it done when the merge ends, and settles what is left behind at the next start.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app/store/codec.h"

namespace nexus::app::engine {

inline constexpr char kMergeRecordKind[] = "merge_record";

inline std::string merge_record_key(std::uint64_t merge_id) { return "merge:" + std::to_string(merge_id); }

enum class MergePhase : std::uint64_t { Merging = 0, Done = 1, Failed = 2 };

struct MergeSource {
    std::uint64_t id = 0;
    bool stopped = false;              // its work was stopped first, and does not start again by itself
    std::vector<std::string> dropped;  // the person's prompts its stop dropped, to queue again on failure
};

struct MergeRecord {
    MergePhase phase = MergePhase::Merging;
    std::string ai;
    std::uint64_t new_id = 0;  // the merged session; 0 when none was made
    bool close_all = false;    // a /close all, not a /merge: no new session name and no opening
    std::vector<MergeSource> sources;
};

// The record with the key it is kept under.
struct StoredMerge {
    std::string key;
    MergeRecord record;
};

// An open session gathered for a merge or close-all, with what its stop would drop.
struct MergeWork {
    std::string sid;
    std::uint64_t id = 0;
    bool stopped = false;
    std::vector<std::string> dropped;
};

inline store::Bytes encode_merge_record(const MergeRecord& record) {
    store::Writer out;
    out.u64(static_cast<std::uint64_t>(record.phase));
    out.str(record.ai);
    out.u64(record.new_id);
    out.u64(record.close_all ? 1 : 0);
    out.u64(record.sources.size());
    for (const auto& source : record.sources) {
        out.u64(source.id);
        out.u64(source.stopped ? 1 : 0);
        out.u64(source.dropped.size());
        for (const auto& prompt : source.dropped) out.str(prompt);
    }
    return out.take();
}

inline bool decode_merge_record(store::ByteSpan raw, MergeRecord& record) {
    store::Reader in(raw);
    const std::uint64_t phase = in.u64();
    if (!in.ok() || phase > static_cast<std::uint64_t>(MergePhase::Failed)) return false;
    record.phase = static_cast<MergePhase>(phase);
    record.ai = in.str_at_most(256);
    record.new_id = in.u64();
    record.close_all = in.u64() != 0;
    const std::uint64_t count = in.u64();
    if (!in.ok() || count > 4096) return false;
    record.sources.clear();
    for (std::uint64_t i = 0; i < count; ++i) {
        MergeSource source;
        source.id = in.u64();
        source.stopped = in.u64() != 0;
        const std::uint64_t prompts = in.u64();
        if (!in.ok() || prompts > 4096) return false;
        for (std::uint64_t p = 0; p < prompts; ++p) source.dropped.push_back(in.str_at_most(1 << 20));
        record.sources.push_back(std::move(source));
    }
    return in.ok() && in.done();
}

}  // namespace nexus::app::engine
