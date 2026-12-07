#pragma once

#include "../store/codec.h"
#include "../store/status.h"

#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

using Bytes = store::Bytes;
using ByteSpan = store::ByteSpan;
using Status = store::Status;

enum class Harness {
    Claude,
    Codex,
    Antigravity,
    Grok,
    Muse,
    Mock,
};

inline constexpr std::string_view harness_name(Harness h) {
    switch (h) {
        case Harness::Claude: return "claude";
        case Harness::Codex: return "codex";
        case Harness::Antigravity: return "antigravity";
        case Harness::Grok: return "grok";
        case Harness::Muse: return "muse";
        case Harness::Mock: return "mock";
    }
    return "unknown";
}

inline std::optional<Harness> parse_harness(std::string_view s) {
    if (s == "claude") return Harness::Claude;
    if (s == "codex") return Harness::Codex;
    if (s == "antigravity") return Harness::Antigravity;
    if (s == "grok") return Harness::Grok;
    if (s == "muse") return Harness::Muse;
    if (s == "mock") return Harness::Mock;
    return std::nullopt;
}

// v1.0.35 parity: every harness's wall supports `--read-dir` grants for older home checkouts / shared SDK reads.
inline constexpr bool takes_read_dirs(Harness) {
    return true;
}

// Harnesses whose running turn queues incoming prompts (Antigravity ACP session/prompt).
inline constexpr bool harness_queues(Harness h) {
    switch (h) {
        case Harness::Antigravity: return true;
        case Harness::Claude:
        case Harness::Codex:
        case Harness::Grok:
        case Harness::Muse:
        case Harness::Mock:
            return false;
    }
    return false;
}

} // namespace nexus::app::drivers
