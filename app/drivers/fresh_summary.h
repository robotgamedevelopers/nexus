// What goes before the first prompt of a conversation begun afresh in place of one its harness cannot resume: v1.0.80's
// summary of it (src/server/drivers.cpp:275-347 summaryOf, src/sync/bus_envelope.cpp:93 summaryLines).
#pragma once

#include "app/drivers/sessions.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

// v1's kSummaryBytes: the most of the conversation a summary carries.
inline constexpr std::size_t kFreshSummaryBytes = 16 * 1024;

// The conversation's newest entries, oldest first, within kFreshSummaryBytes, each said whose it is, its further lines
// indented under that. With `prompt_shown` the transcript has the prompt already (its last entry with that text), and
// only what came before it is given.
[[nodiscard]] std::string fresh_session_summary(std::string_view ai_name,
                                                const std::vector<SessionSnapshot::TranscriptItem>& transcript,
                                                std::string_view prompt, bool prompt_is_peer, bool prompt_shown);

} // namespace nexus::app::drivers
