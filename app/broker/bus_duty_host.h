// nexus application, layers A7+A9: nexus_duty kept by the bus. The presence, its until and note, and the holding of other
// AIs' messages while off are BusEngine::set_duty's (app/bus/bus.cpp); this gives v1's answers (Hub::setDuty) on top.
// Header-only: include it only where both nexus_app_broker and nexus_app_bus are linked (the engine).
#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>

#include "app/broker/duty_tool.h"
#include "app/bus/bus.h"
#include "app/bus/presence.h"

namespace nexus::app::broker {

class BusDutyHost final : public DutyHost {
public:
    BusDutyHost(bus::BusEngine& bus, const bus::Clock& clock) : bus_(bus), clock_(clock) {}

    DutyAnswer duty(const DutyAsk& ask) override {
        const bus::Presence was = bus_.presence(ask.ai);
        if (ask.state.empty()) return {true, "Your presence: " + bus::presence_line(was, clock_.now_ms()) + "."};
        const std::optional<bus::Duty> duty = bus::duty_named(ask.state);
        if (!duty) return {false, "Give state as on, available or off (or none, to ask what it is)."};
        std::string summary;
        const bus::Status st = bus_.set_duty(ask.ai, *duty, ask.until, ask.note, session_of(ask.session_id), &summary);
        if (!st.ok) {
            if (st.code == "bad_until") {
                return {false, "Give until as +<n>m or +<n>h from now (at most a week), or a UTC time after now such "
                               "as 2026-12-01T18:00:00Z."};
            }
            if (st.code == "bad_note") {
                return {false, "Give the note as one line of at most " + std::to_string(kMaxDutyNoteBytes) + " bytes."};
            }
            return {false, "Your presence was not kept: " + st.message + (st.fix.empty() ? "" : " (" + st.fix + ")")};
        }
        const std::uint64_t now = clock_.now_ms();
        const bus::Presence next = bus_.presence(ask.ai);
        const std::string set = "You are " + bus::presence_line(next, now) + ".";
        if (was.duty != bus::Duty::Off || next.duty == bus::Duty::Off) {
            if (next.duty == bus::Duty::Off) return {true, set + kDutyOffAnswer};
            if (next.duty == bus::Duty::Available) return {true, set + kDutyAvailableAnswer};
            return {true, set};
        }
        // Back from off duty: the answer is the return summary; what was held goes to the AI now (the bus releases it).
        std::string text = set + " You were off duty since " + bus::utc_time(was.since_ms) + ".";
        if (!summary.empty()) text += "\n\n" + summary;
        return {true, text};
    }

private:
    // The bus session the caller's conversation is, when the broker was given it (the engine mints it decimal).
    static std::uint64_t session_of(const std::string& id) {
        std::uint64_t n = 0;
        const char* end = id.data() + id.size();
        const auto r = std::from_chars(id.data(), end, n);
        return (r.ec == std::errc{} && r.ptr == end) ? n : 0;
    }

    bus::BusEngine& bus_;
    const bus::Clock& clock_;
};

}  // namespace nexus::app::broker
