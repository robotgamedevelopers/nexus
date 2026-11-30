// The parts of a bus message's entry text as the window shows them: its first line (its sender, which the bubble
// words as "message from <sender>", ui_text bus_label) and the body after it, shown whole.

#pragma once

#include <string_view>

namespace nexus {

struct BusLine {
    std::string_view sender;
    std::string_view body;
};

BusLine busLine(std::string_view entryText);

} // namespace nexus
