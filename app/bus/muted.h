// The friend-note kinds an AI turned off (nexus_bus_status notify), as the store keeps them: a record an AI under a kind of
// their own, by the kinds' names. A build that does not know it never reads it, so it still opens the store; a name this
// build does not know is a note it never tells.
#pragma once

#include "presence.h"

#include <string>
#include <string_view>

namespace nexus::app::bus {

inline constexpr const char* kMutedKind = "bus.muted";     // key: the AI's name in lower case

inline std::string encode_muted(KindsOff off) {
    std::string names;
    for (unsigned i = 0; i < static_cast<unsigned>(NoteKind::Count); ++i) {
        const auto kind = static_cast<NoteKind>(i);
        if ((off & bit(kind)) != 0) names += (names.empty() ? "" : ",") + std::string(kind_name(kind));
    }
    return names;
}

inline KindsOff decode_muted(std::string_view names) {
    KindsOff off = 0;
    while (!names.empty()) {
        const auto comma = names.find(',');
        if (const auto kind = kind_named(names.substr(0, comma))) off |= bit(*kind);
        names = comma == std::string_view::npos ? std::string_view{} : names.substr(comma + 1);
    }
    return off;
}

}  // namespace nexus::app::bus
