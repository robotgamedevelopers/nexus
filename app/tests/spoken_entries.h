// What was said in a transcript: the person's prompts, the AI's text and the notices, without the lines for tools the AI
// used and the entries for other AIs' messages. For a test of who said what in which order; the tool lines and the
// messages themselves are checked by engine_desktop_transcript_test and app/drivers/tests/transcript_entries_test.
#pragma once

#include "app/drivers/sessions.h"
#include "app/window/transcript.h"

#include <vector>

namespace nexus::app::test {

inline std::vector<window::TranscriptEntry> spoken(const window::SessionTranscript& view) {
    std::vector<window::TranscriptEntry> out;
    for (const auto& e : view.committed_entries()) {
        if (e.kind != window::TranscriptEntryKind::Tool && e.kind != window::TranscriptEntryKind::Bus) out.push_back(e);
    }
    return out;
}

inline std::vector<drivers::SessionSnapshot::TranscriptItem> spoken(
    const std::vector<drivers::SessionSnapshot::TranscriptItem>& items) {
    using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
    std::vector<drivers::SessionSnapshot::TranscriptItem> out;
    for (const auto& item : items) {
        if (item.kind != Kind::Tool && item.kind != Kind::Bus) out.push_back(item);
    }
    return out;
}

}  // namespace nexus::app::test
