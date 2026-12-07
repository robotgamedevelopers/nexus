#pragma once

#include "json.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::drivers {

inline constexpr std::size_t kMaxGeneratedImageBytes = 20u * 1024u * 1024u;
inline constexpr std::size_t kMaxGeneratedImageSide = 8192u;
inline constexpr std::uint64_t kMaxGeneratedImagePixels = 32ull * 1024ull * 1024ull;

struct CodexImageScope {
    std::string cwd;
    std::string account_home;
    std::vector<std::string> keep_out;
};

// Stages completed Codex `imageGeneration` items once per turn and formats Markdown image blocks.
class CodexTurnImages {
public:
    void reset();

    std::optional<std::string> handle_item(const JsonValue& item, const CodexImageScope& scope);

private:
    std::set<std::string> seen_ids_;
    std::set<std::string> seen_sources_;
};

} // namespace nexus::app::drivers
