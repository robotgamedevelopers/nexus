// nexus_bus_status pending, following Hub::busStatus in src/sync/hub.cpp.
#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>

#include "app/broker/duty_tool.h"
#include "app/bus/bus.h"

namespace nexus::app::broker {

inline DutyAnswer pending_status(bus::BusEngine& engine, const CallerContext& caller, std::uint64_t now_ms) {
    std::uint64_t session = 0;
    const char* end = caller.session_id.data() + caller.session_id.size();
    const auto parsed = std::from_chars(caller.session_id.data(), end, session);
    if (caller.is_child || caller.ai_name.empty() || parsed.ec != std::errc{} || parsed.ptr != end || !session)
        return {false, kDutyCallerRefusal};

    bus::BusState state;
    if (const auto status = engine.snapshot_checked(state); !status.ok) return {false, status.message};
    const auto name = bus::ascii_lower(caller.ai_name);
    const auto tab = std::find_if(state.sessions.begin(), state.sessions.end(),
                                  [&](const auto& entry) { return entry.id == session; });
    if (tab == state.sessions.end() || tab->archived || bus::ascii_lower(tab->ai_name) != name ||
        std::none_of(state.ais.begin(), state.ais.end(), [&](const auto& ai) {
            return !ai.removed && ai.ai_uid == tab->ai_uid && bus::ascii_lower(ai.name) == name;
        })) return {false, kDutyCallerRefusal};

    const auto age_text = [](std::uint64_t ms) {
        const auto seconds = ms / 1000;
        if (seconds < 60) return std::to_string(seconds) + "s";
        if (seconds < 3600) return std::to_string(seconds / 60) + "m";
        return std::to_string(seconds / 3600) + "h " + std::to_string(seconds % 3600 / 60) + "m";
    };
    std::size_t count = 0, in_driver = 0;
    std::optional<std::uint64_t> oldest;
    std::string items;
    // A duty hold is not driver mail. Show in-flight mail first, then the queue, never prompt or body text.
    for (const auto stage : {bus::MessageStage::TakenPending, bus::MessageStage::Queued}) {
        for (const auto& mail : state.messages) {
            if (mail.stage != stage || mail.from_timer || mail.to_session != session ||
                bus::ascii_lower(mail.to_ai) != name || mail.subject.empty()) continue;
            const bool held = stage == bus::MessageStage::TakenPending;
            std::optional<std::uint64_t> age;
            if (held) {
                if (mail.origin_session != session) continue;
                ++in_driver;
                if (mail.given_at_ms && now_ms >= mail.given_at_ms) {
                    age = now_ms - mail.given_at_ms;
                    if (!oldest || *age > *oldest) oldest = age;
                }
            }
            if (++count > 100) continue;
            items += "\nNexus message from " + mail.from_ai + " (id " + mail.id + ")  " +
                     bus::bus_subject_line(mail.subject);
            if (held) {
                items += "  (held in the driver";
                if (age) items += ", " + age_text(*age);
                items += ")";
            }
        }
    }
    std::string result = "Waiting " + std::to_string(count);
    if (in_driver) {
        result += " (" + std::to_string(in_driver) + " in driver";
        if (oldest) result += ", oldest " + age_text(*oldest);
        result += ")";
    }
    if (count > 100) items += "\nShowing the first 100.";
    return {true, result + items};
}

}  // namespace nexus::app::broker
