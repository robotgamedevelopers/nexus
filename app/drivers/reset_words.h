#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

// When a usage limit resets, read from the words of Claude's rate_limit error, for a turn that failed with no window's own
// reset time (v1.0.80 drivers/claude/src/reset_text.ts): "You've hit your weekly limit · resets Dec 3 at 12am
// (America/New_York)", or the hour alone, "resets 5pm (America/New_York)". Unix seconds; none when the words cannot be read
// with certainty, for no time is ever made up.
//
// Claude names the zone it writes the time in, which is this machine's own: `zone` is that one's name (local_zone). A time
// in another zone is not read, UTC excepted. The clock of the zone is the system's.
std::optional<std::uint64_t> reset_from_words(std::string_view said, std::uint64_t now_ms, const std::string& zone);

// The IANA name of the machine's time zone, "America/New_York"; empty when it cannot be told.
std::string local_zone();

} // namespace nexus::app::drivers
