// nexus application: the broker's TimerPort over the server's own bus (app/bus, layer A9).
//
// Header-only so the broker library keeps no link to app/bus: whoever owns both (the engine, the tests) includes this
// and links nexus_app_bus. The bound caller's session is used only when the bus knows it as that AI's live session;
// otherwise the wake is the AI's own, set from no session (v1: a self-wake comes back to the session it was set in,
// while that session is open; otherwise to the AI's continuing session).
#pragma once

#include "app/broker/timer_tools.h"
#include "app/bus/bus.h"

#include <cstdint>
#include <string>

namespace nexus::app::broker {

class BusTimerPort final : public TimerPort {
public:
    explicit BusTimerPort(bus::BusEngine& engine) : bus_(engine) {}

    TimerAnswer schedule(const TimerScheduleCall& call) override {
        bus::ScheduleRequest req;
        req.from_session = live_session(call.ai, call.session_id);
        req.author_ai = call.ai;
        req.to = call.to;
        req.subject = call.subject;
        req.body = call.body;
        req.at = call.at;
        req.in = call.in;
        req.every = call.every;
        req.key = call.key;
        const bus::ScheduleReceipt rc = bus_.schedule(req);
        if (!rc.status.ok) return refused(rc.status);
        return TimerAnswer{true, false, rc.summary};
    }

    TimerAnswer scheduled(const std::string& ai, const std::string& session_id) override {
        return TimerAnswer{true, false, bus_.scheduled(ai, live_session(ai, session_id))};
    }

    TimerAnswer cancel(const std::string& ai, const std::string& id) override {
        std::string summary;
        const bus::Status st = bus_.cancel_wake(ai, id, &summary);
        if (!st.ok) return refused(st);
        return TimerAnswer{true, false, summary};
    }

private:
    static TimerAnswer refused(const bus::Status& st) {
        // The bus refuses a timed message in v1's words; they stand alone.
        return TimerAnswer{false, true, st.message};
    }

    std::uint64_t live_session(const std::string& ai, const std::string& session_id) const {
        if (session_id.empty() || session_id.size() > 19) return 0;
        std::uint64_t sid = 0;
        for (char c : session_id) {
            if (c < '0' || c > '9') return 0;
            sid = sid * 10 + static_cast<std::uint64_t>(c - '0');
        }
        if (sid == 0) return 0;
        const bus::BusState st = bus_.snapshot();
        const auto* s = bus::find_session(st, sid);
        if (s == nullptr || s->archived || bus::ascii_lower(s->ai_name) != bus::ascii_lower(ai)) return 0;
        return sid;
    }

    bus::BusEngine& bus_;
};

}  // namespace nexus::app::broker
