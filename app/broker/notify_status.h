#pragma once

#include "app/bus/bus.h"

#include <string>
#include <string_view>

namespace nexus::app::broker {

inline std::string notify_status(bus::BusEngine& engine, std::string_view ai, std::string_view action,
                                 std::string_view target) {
    const auto describe = [](bus::KindsOff mask) {
        std::string list;
        for (unsigned i = 0; i < static_cast<unsigned>(bus::NoteKind::Count); ++i) {
            const auto kind = static_cast<bus::NoteKind>(i);
            if (!(mask & bus::bit(kind))) continue;
            if (!list.empty()) list += ", ";
            list += bus::kind_name(kind);
        }
        return list.empty() ? std::string("none") : list;
    };

    auto off = engine.kinds_off(ai);
    if (action != "notify") {
        if (action != "notify on" && action != "notify off") return {};
        bus::KindsOff named = 0;
        // v1 trims only spaces and rejects empty fields, including a final comma.
        for (;;) {
            const auto comma = target.find(',');
            auto name = target.substr(0, comma);
            while (!name.empty() && name.front() == ' ') name.remove_prefix(1);
            while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
            const auto kind = bus::kind_named(name);
            if (!kind || name != bus::kind_name(*kind))
                return "No kind named \"" + std::string(name) + "\". The kinds: " + describe(~bus::KindsOff{0}) + ".";
            named |= bus::bit(*kind);
            if (comma == std::string_view::npos) break;
            target.remove_prefix(comma + 1);
        }
        const auto next = action == "notify on" ? off & ~named : off | named;
        if (next != off && !engine.set_kinds_off(ai, next)) return "Not kept: could not save notification settings.";
        off = next;
    }
    return "Friend notes you get: " + describe(~off) + ".\nOff: " + describe(off) + ".";
}

} // namespace nexus::app::broker
