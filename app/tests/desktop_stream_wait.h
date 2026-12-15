#pragma once

#include <cstdint>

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

}  // namespace nexus::app::test
