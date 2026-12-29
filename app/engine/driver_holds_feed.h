#pragma once

// The bus's holds, fed from driver state (roadmap row 2.6, t-sp-peer-start; audit 06 H2). Each engine pass reads every
// driver session and gives the bus, per AI, what holds another AI's message for it: the account signed out, or out
// of credits until a time ahead (v1 Hub::holdReason, src/sync/hub.cpp:2091-2103). BusEngine::set_driver_holds writes
// only a change, so a quiet pass writes nothing.
//
// v1 asks it of the one session a message is for. Here an AI is held only when every open tab of it is: with one that is
// not, the message is offered to its own tab, and that tab's hold keeps it (bus_wake_sink.cpp). A closed tab holds nothing.

#include "app/bus/bus.h"
#include "app/drivers/peer_start.h"
#include "app/drivers/sessions.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::engine {

// `is_open`: whether a session's tab is open. Asked only of the tabs of an AI that some session of it holds.
inline std::map<std::string, bus::DriverHolds> driver_holds_of(const drivers::DriverSessionManager& d, std::uint64_t now_ms,
                                                               const std::function<bool(const std::string& id)>& is_open) {
    struct Tab {
        std::string id;
        bool refused = false, signed_out = false, out_of_credits = false;
    };
    std::map<std::string, std::vector<Tab>> tabs;
    for (const auto& id : d.session_ids()) {
        const drivers::SessionSnapshot* s = d.session(id);
        if (s == nullptr || s->config.ai_name.empty()) continue;
        tabs[bus::ascii_lower(s->config.ai_name)].push_back({id, s->starts_held || d.start_is_refused(id),
                                                             d.held_for_sign_in(id), drivers::credits_hold_peers(*s, now_ms)});
    }
    std::map<std::string, bus::DriverHolds> out;
    for (auto& [ai, all] : tabs) {
        bus::DriverHolds& h = out[ai];
        const auto holds = [](const Tab& t) { return t.refused || t.signed_out || t.out_of_credits; };
        if (std::none_of(all.begin(), all.end(), holds)) continue;
        all.erase(std::remove_if(all.begin(), all.end(), [&](const Tab& t) { return !is_open(t.id); }), all.end());
        const auto count = [&all = all](bool Tab::*what) {
            return static_cast<std::uint32_t>(std::count_if(all.begin(), all.end(), [&](const Tab& t) { return t.*what; }));
        };
        const std::uint32_t signed_out = count(&Tab::signed_out), out_of_credits = count(&Tab::out_of_credits);
        h.starts_held = count(&Tab::refused);  // a change of it tries the mail again
        h.signed_out = signed_out != 0 && signed_out == all.size();
        h.out_of_credits = out_of_credits != 0 && out_of_credits == all.size();
        // A tab's hold that is not the AI's is counted: a change of it tries the mail again too.
        if (!h.signed_out) h.starts_held += signed_out;
        if (!h.out_of_credits) h.starts_held += out_of_credits;
        for (const Tab& t : all) {
            const drivers::SessionSnapshot& s = *d.session(t.id);
            if (h.signed_out && h.account.empty()) h.account = s.config.account;
            if (!h.out_of_credits) continue;
            const std::uint64_t until_s = (drivers::credits_hold_until_ms(s, now_ms) + 999) / 1000;
            h.until_s = h.until_s == 0 ? until_s : std::max(h.until_s, until_s);
        }
    }
    return out;
}

inline void feed_driver_holds(bus::BusEngine& b, const drivers::DriverSessionManager& d, std::uint64_t now_ms) {
    std::optional<std::set<std::string>> closed;  // one look at the bus's tabs a pass, and none when nothing holds
    const auto is_open = [&](const std::string& id) {
        if (!closed) {
            closed.emplace();
            for (const auto& tab : b.snapshot().sessions) {
                if (tab.archived) closed->insert(std::to_string(tab.id));
            }
        }
        return closed->count(id) == 0;
    };
    for (const auto& [ai, holds] : driver_holds_of(d, now_ms, is_open)) (void)b.set_driver_holds(ai, holds);
}

}  // namespace nexus::app::engine
