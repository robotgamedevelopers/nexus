// A bus message as its collapsed line shows it (docs/ui-configuration.md "Bus messages"): its sender, its subject (the
// first line of its body with any heading or emphasis markers taken off, cut to kSubjectBytes at a character), and its
// size, the body's bytes as "820 B", "2.4 KB" or "1.3 MB". A bus entry's text is the sender, a line feed, then the body
// (model.h EntryKind::Bus); a native message's body starts with its subject line.

#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace nexus {

struct BusLine {
    std::string_view sender;
    std::string_view body;
    std::string subject;
    std::string size;
};

inline constexpr std::size_t kSubjectBytes = 120;

BusLine busLine(std::string_view entryText);

// A short plain-English summary of a bus message from its subject (the message's first line), or empty when none is
// to be had cheaply and reliably. Glenn, live, 2026-11-29: "If a nice human readable summary can be written, then
// great!". The rule: drop tokens that are only jargon (commit hashes, #123 PR numbers), drop connectors left
// dangling at the end ("for", "in", "of", ...), and keep the rest only when it is a short readable line (under
// kSummaryBytes, no more than half the words dropped, not a path or code). No model is called.
inline constexpr std::size_t kSummaryBytes = 72;
std::string busSummary(std::string_view subject);
std::string byteSize(std::size_t bytes);

} // namespace nexus
