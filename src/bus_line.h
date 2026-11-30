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
std::string byteSize(std::size_t bytes);

} // namespace nexus
