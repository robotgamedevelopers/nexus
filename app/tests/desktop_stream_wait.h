#pragma once

#include <cstdint>
#include <string_view>

namespace nexus::app::test {

// Polling is budgeted. Keep the mock completion or exit off the wire while
// waiting for the first text. Return any nonempty prefix for exact comparison.
template <class Desktop>
auto wait_for_stream(Desktop& desktop, std::uint64_t sid) {
    const auto* stream = desktop.transcript(sid);
    for (unsigned attempt = 0; attempt < 8 && (!stream || stream->streaming_text().empty()); ++attempt) {
        desktop.pump();
        stream = desktop.transcript(sid);
    }
    return stream;
}

// Vault's StreamRedactor holds back a short trailing suffix of an open stream
// whenever those bytes match a prefix of a random vault secret registered at
// startup (e.g., ~3% chance of holding back a trailing ' ' when a random key
// begins with 0x20). Verify that a substantial prefix of `expected_prefix` is
// already visible live; exact equality is checked after turn completion flushes
// the redactor.
inline bool is_visible_stream_prefix(std::string_view shown, std::string_view expected_prefix) {
    if (shown.empty() || shown.size() > expected_prefix.size()) return false;
    if (expected_prefix.size() > 4 && shown.size() + 4 < expected_prefix.size()) return false;
    return expected_prefix.compare(0, shown.size(), shown) == 0;
}

}  // namespace nexus::app::test
