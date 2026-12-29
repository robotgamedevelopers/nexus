#pragma once

// The bus's holds, fed from driver state (roadmap row 2.6, t-sp-peer-start; audit 06 H2). Each engine pass reads every
// driver session and gives the bus, per AI, what holds another AI's message for it: the account signed out, or out
// of credits until a time ahead (v1 Hub::holdReason, src/sync/hub.cpp:2091-2103). BusEngine::set_driver_holds writes
// only a change, so a quiet pass writes nothing.

#include "app/bus/bus.h"
#include "app/drivers/peer_start.h"
#include "app/drivers/sessions.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>

namespace nexus::app::engine {

inline std::map<std::string, bus::DriverHolds> driver_holds_of(const drivers::DriverSessionManager& d,
                                                               std::uint64_t now_ms) {
    std::map<std::string, bus::DriverHolds> out;
    for (const auto& id : d.session_ids()) {
        const drivers::SessionSnapshot* s = d.session(id);
        if (s == nullptr || s->config.ai_name.empty()) continue;
        bus::DriverHolds& h = out[bus::ascii_lower(s->config.ai_name)];
        if (s->starts_held || d.start_is_refused(id)) ++h.starts_held;  // a change of it tries the mail again
        if (d.held_for_sign_in(id) && !h.signed_out) {
            h.signed_out = true;
            h.account = s->config.account;
        }
        if (drivers::credits_hold_peers(*s, now_ms)) {
            h.out_of_credits = true;
            const std::uint64_t until_s = (drivers::credits_hold_until_ms(*s, now_ms) + 999) / 1000;
            h.until_s = h.until_s == 0 ? until_s : std::max(h.until_s, until_s);
        }
    }
    return out;
}

inline void feed_driver_holds(bus::BusEngine& b, const drivers::DriverSessionManager& d, std::uint64_t now_ms) {
    for (const auto& [ai, holds] : driver_holds_of(d, now_ms)) (void)b.set_driver_holds(ai, holds);
}

}  // namespace nexus::app::engine
