#include "bus_line.h"

namespace nexus {

BusLine busLine(std::string_view text) {
    BusLine line;
    const auto separator = text.find('\n');
    if (separator == text.npos) {
        line.body = text;
    } else {
        line.sender = text.substr(0, separator);
        line.body = text.substr(separator + 1);
    }
    return line;
}

} // namespace nexus
