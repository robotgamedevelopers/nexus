#pragma once

// What a wake says of the results that opened it, as v1's rpc driver writes it (drivers/rpc/nexus_rpc/backends.py woke()
// and sentence_cut(), words in drivers/rpc/nexus_rpc/wake.json), and what goes to a Codex AI with the results
// (codex_prompt, backends.py:1823-1829). Lengths are in characters, as v1 counts them.

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers::wake_words {

inline constexpr std::string_view kEmpty = "Sub-agents finished.";
inline constexpr std::string_view kCodexGoal = "Codex started a turn to continue its goal.";
inline constexpr std::string_view kCodexIntro =
    "[nexus: your sub-agents finished while no turn was open. Their results follow.]";
inline constexpr std::size_t kMaxLines = 16;
inline constexpr std::size_t kMaxChars = 400;
inline constexpr std::size_t kMaxResultChars = 65536;

// `text` whole when it fits in `limit` characters; else its start within the limit, ended at the last sentence end there,
// else at the last word boundary, else at the limit.
std::string sentence_cut(std::string_view text, std::size_t limit);

// The wake's summary: how many finished, and a line for each of the first kMaxLines.
std::string woke(const std::vector<std::string>& results);

// The results in full, (agent's path, text) in the order they came, as the AI is given them.
std::string codex_results(const std::vector<std::pair<std::string, std::string>>& results);

}  // namespace nexus::app::drivers::wake_words
