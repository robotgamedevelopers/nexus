#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

// The wake a harness's finished sub-agents open, in v1's words (drivers/rpc/nexus_rpc/wake.json; backends.py
// sentence_cut and woke, 3095-3117).
inline constexpr std::size_t kWakeMaxLines = 16;
inline constexpr std::size_t kWakeMaxChars = 400;

// Whole when it fits in `limit` characters (never bytes); else ended at the last sentence end within it, else at the
// last space, else at the limit.
std::string wake_sentence_cut(std::string_view text, std::size_t limit);
// `count` counts every result, those past kWakeMaxLines too.
std::string wake_summary(const std::vector<std::string>& results, std::size_t count);

} // namespace nexus::app::drivers
