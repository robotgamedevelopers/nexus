#pragma once

// Muse's token reports reach the session's meter, one model call at a time.
// v1 backends.py:2812-2836 (muse_usage): promptTokens holds the cache's reads
// and writes (v1 uncached: counted out of the input, never below zero); the
// context is totalTokens, else prompt plus output; the cost is Muse's own
// cumulative estimate, said only when no leg of it lacked a price (its done's
// session_cost_usd; the latest stands). v1 adds one report's counts to the
// turn's tally and sets its context and cost; it never sums input/output
// itself. Taken here from rowan/drivers-gaps 4033fc632, whose second event
// per report the refusals branch is removing for its double-send: each report
// is exactly one Usage (the counts, added once by the book: session_add) and
// at most one MeterUpdate (the context and cost, set: session_context). The
// running sums below are only what the session meter shows (health), which
// v1's Turn.tokens accumulates the same way through add_tokens; the book
// never adds them, so each token is counted once.
//
// Nothing here does I/O: the adapter owns one MuseMeter per session and pushes
// its report beside the Usage (adapters.cpp), and the tests read both.

#include "json.h"
#include "protocol.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace nexus::app::drivers {

struct MuseMeter {
    // Every model call's counts so far, for what the session meter shows.
    proto::Usage sum;
    // One report's MeterUpdate, or nothing when it says nothing new (v1
    // emits a session-usage update only when the meter changed).
    std::optional<proto::MeterUpdate> report(const JsonValue& params);
};

inline std::optional<proto::MeterUpdate> MuseMeter::report(const JsonValue& params) {
    const JsonValue* usage = params.get("usage");
    if (usage && !usage->is_object()) usage = nullptr;
    const auto count = [&](const char* key) -> std::optional<std::uint64_t> {
        return usage ? usage->get_u64(key) : std::nullopt;
    };
    const auto read = count("cacheReadTokens");
    const auto write = count("cacheWriteTokens");
    const auto output = count("outputTokens");
    // v1 uncached (backends.py:714-718): the input not read from or written
    // to a cache, never below zero.
    std::optional<std::uint64_t> input = params.get_u64("promptTokens");
    if (input && read) *input -= std::min(*input, *read);
    if (input && write) *input -= std::min(*input, *write);
    // v1 Turn.tokens (driver.py:1442-1448): one report's counts added, each
    // capped at 2**53 - 1.
    static constexpr std::uint64_t kMost = (std::uint64_t{1} << 53) - 1;
    const auto add = [](std::optional<std::uint64_t>& to, const std::optional<std::uint64_t>& more) {
        if (more && *more <= kMost) to = std::min(kMost, to.value_or(0) + *more);
    };
    add(sum.input, input);
    add(sum.output, output);
    add(sum.cache_read, read);
    add(sum.cache_write, write);
    // What this report says that is new (v1 emits a session-usage update
    // only when the meter changed): a report that adds, sets, or prices
    // nothing says nothing, even with older sums to show.
    const auto fresh = [](const std::optional<std::uint64_t>& v) { return v && *v <= kMost; };
    const bool said = fresh(input) || fresh(output) || fresh(read) || fresh(write);
    proto::MeterUpdate out;
    if (sum.input || sum.output || sum.cache_read || sum.cache_write) out.usage = sum;
    out.context_used = params.get_u64("totalTokens");
    if (!out.context_used) {
        const auto prompt = params.get_u64("promptTokens");
        if (prompt && output && *prompt <= kMost && *output <= kMost - *prompt) {
            out.context_used = *prompt + *output;
        }
    }
    if (const JsonValue* cumulative = params.get("cumulative");
        cumulative && cumulative->is_object()) {
        if (const JsonValue* cost = cumulative->get("cost");
            cost && cost->is_object() && cost->get_bool("partial") == false) {
            // v1 Turn.cost (driver.py:1450-1456): the harness's own estimate
            // of the whole session's cost; the latest stands.
            if (const auto usd = cost->get_double("usd"); usd && std::isfinite(*usd) && *usd >= 0) {
                out.cost_usd = usd;
            }
        }
    }
    if (!said && !out.context_used && !out.cost_usd) return std::nullopt;
    return out;
}

}  // namespace nexus::app::drivers
