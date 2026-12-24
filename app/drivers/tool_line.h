// The one line the transcript shows for a tool an AI used: "<name>: <what it acts on>", in v1.0.80's words.
#pragma once

#include "json.h"

#include <string>
#include <string_view>

namespace nexus::app::drivers {

// `s` as one line: each run of control characters and line breaks (C0, DEL, C1, U+2028, U+2029) becomes one space, and
// the white space at its ends goes (v1 drivers/claude/src/protocol.ts oneLine).
[[nodiscard]] std::string one_line(std::string_view s);

// `s` cut to at most `max` UTF-16 units, "\u2026" in the last one's place, never inside a character (v1 protocol.ts cut).
[[nodiscard]] std::string cut_units(std::string_view s, std::size_t max);

// What a Claude tool call acts on, from its input (v1 drivers/claude/src/driver.ts toolSummary). `raw_input` is the
// input's own JSON text, shown when no known field names what it acts on: a parsed object has lost its order.
// Whole: the session manager redacts it, then cuts it to v1's 200 units.
[[nodiscard]] std::string claude_tool_summary(std::string_view name, const JsonValue* input, std::string_view raw_input);

// The JSON text of member `key` of the object `object_json`, or of element `index` of the array `array_json`: empty when
// there is none. The text must already have parsed as JSON.
[[nodiscard]] std::string_view raw_member(std::string_view object_json, std::string_view key);
[[nodiscard]] std::string_view raw_element(std::string_view array_json, std::size_t index);

// The entry: name, a colon and a space, the summary, held to v1's 32 KiB entry limit (Supervisor::Config::maxEntryBytes).
[[nodiscard]] std::string tool_entry_line(std::string_view name, std::string_view summary);

}  // namespace nexus::app::drivers
