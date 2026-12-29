// What goes before the first prompt of a conversation begun afresh in place of one its harness cannot resume: v1.0.80's
// summary of it (src/server/drivers.cpp:275-347 summaryOf, src/sync/bus_envelope.cpp:93 summaryLines).
#pragma once

#include "sessions.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

// v1's kSummaryBytes: the most of the conversation a summary carries.
inline constexpr std::size_t kFreshSummaryBytes = 16 * 1024;

// The conversation's newest entries, oldest first, within kFreshSummaryBytes, each said whose it is, its further lines
// indented under that. With `prompt_shown` the transcript has the prompt already, and only what came before it is given: the
// entry whose source is `prompt_source` or a message the prompt's envelopes name, and else its last entry with that text.
[[nodiscard]] std::string fresh_session_summary(std::string_view ai_name,
                                                const std::vector<SessionSnapshot::TranscriptItem>& transcript,
                                                std::string_view prompt, bool prompt_is_peer, bool prompt_shown,
                                                std::string_view prompt_source = {});

// The first line of a summary. When another AI's message stands in it, v1's words of whose request that is
// (src/sync/bus_envelope.cpp:76): the entry has the message's text, without the envelope that said so when it came.
[[nodiscard]] std::string summary_heading(std::string_view ai_name, bool has_bus);

} // namespace nexus::app::drivers
