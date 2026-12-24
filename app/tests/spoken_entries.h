// What was said in a transcript: the person's prompts, the AI's text and the notices, without the lines for tools the AI
// used and the entries for other AIs' messages. Text a message was taken into the middle of is one entry again: the
// second part says it goes on (v1 SessionEntry::continues). For a test of who said what in which order; the tool lines and the
// messages themselves are checked by engine_desktop_transcript_test and app/drivers/tests/transcript_entries_test.
#pragma once

#include "app/drivers/sessions.h"
#include "app/window/transcript.h"

#include <cstddef>
#include <string>
#include <vector>

namespace nexus::app::test {

inline std::vector<window::TranscriptEntry> spoken(const window::SessionTranscript& view) {
    std::vector<window::TranscriptEntry> out;
    for (const auto& e : view.committed_entries()) {
        if (e.kind == window::TranscriptEntryKind::Tool || e.kind == window::TranscriptEntryKind::Bus) continue;
        if (e.kind == window::TranscriptEntryKind::Ai && e.continues && !out.empty() &&
            out.back().kind == window::TranscriptEntryKind::Ai) {
            out.back().text += e.text;
        } else {
            out.push_back(e);
        }
    }
    return out;
}

inline std::vector<drivers::SessionSnapshot::TranscriptItem> spoken(
    const std::vector<drivers::SessionSnapshot::TranscriptItem>& items) {
    using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
    std::vector<drivers::SessionSnapshot::TranscriptItem> out;
    for (const auto& item : items) {
        if (item.kind == Kind::Tool || item.kind == Kind::Bus) continue;
        if (item.kind == Kind::AiText && item.continues && !out.empty() && out.back().kind == Kind::AiText) {
            out.back().text += item.text;
        } else {
            out.push_back(item);
        }
    }
    return out;
}

// Whether the transcript holds another AI's message exactly once, as the person reads it: the sender, then the
// subject and the body, never the envelope the AI was given.
inline bool shows_message(const window::SessionTranscript& view, const std::string& text) {
    std::size_t n = 0;
    for (const auto& e : view.committed_entries()) {
        n += e.kind == window::TranscriptEntryKind::Bus && e.text == text ? 1u : 0u;
    }
    return n == 1;
}

}  // namespace nexus::app::test
