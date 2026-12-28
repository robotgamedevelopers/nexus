// The engine's bus WakeSink: hands a bus batch to the driver session it is for, and answers the bus's probe of an
// attempt left TakenPending (a driver exit, or a restart that lost a kept finish).
//
// Row 3.8 (t-sp-after-commit), part 2, area bus, the restart half of BUS-1 / ENG-1 (audit 06 M1): the probe answers
// from what the driver's record holds (app/drivers/bus_given.h), not from whether the driver is alive. Its give goes
// through DriverSessionManager::submit_bus_prompt / steer_bus_turn, which store the bus attempt in the same transaction
// as the session record that first holds the prompt; so ConfirmedAccepted means the driver took this attempt and
// ConfirmedNotAccepted means its record never held it. v1 has no probe to answer: it holds what a pass tells a driver
// until the pass's batch is durable (src/server/pass.h:1-24, Drivers::release at src/server/drivers.cpp:2475-2540),
// and fails stop when the store fails (src/server/server.cpp:3180-3195, src/store/store.cpp:805, 845).
//
// Moved here from app/engine/engine.cpp's anonymous namespace (the give and the probe are its only changes) so that a
// test drives the engine's own sink.
#pragma once

#include "app/bus/traits.h"
#include "app/drivers/sessions.h"

#include <cstdint>
#include <optional>
#include <string>

namespace nexus::app::engine {

class EngineBusWakeSink : public bus::WakeSink {
public:
    // Fault builds the broken sink for a test's negative control; the engine never sets one.
    //   ProbeByLiveness  the probe of before row 3.8's restart half: a driver that is down never had it, and a live
    //                    one is still pending, whatever its record holds.
    enum class Fault { None, ProbeByLiveness };

    EngineBusWakeSink(drivers::DriverSessionManager& drivers, bus::Clock& clock, Fault fault = Fault::None)
        : drivers_(drivers), clock_(clock), fault_(fault) {}

    // Everything that keeps a delivery from being tried: asked before the bus takes the mail, and again by deliver().
    std::optional<bus::WakeDeliveryOutcome> refuses_now(std::uint64_t session_id, const std::string& recipient_ai,
                                                        bool steer) override;
    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override;
    ReconcileProbe probe_attempt(std::uint64_t session_id, std::uint64_t attempt_id,
                                 const std::string& message_id) override;
    // Row 2.10: tells the recipient a nexus notice (a message whose stage is unknown), never a message's content: into
    // its open turn, or as a turn of its own when idle. False when it cannot be told now (no live driver, the person's
    // stop, a turn waiting for the person); the bus tells it again later.
    bool tell(std::uint64_t session_id, const std::string& recipient_ai, const std::string& notice) override;

private:
    std::string resolve_session_id(std::uint64_t session_id, const std::string& recipient_ai) const;
    // What keeps a message from a driver that runs, or can be started for it with no wait: the credits, an open turn it
    // does not steer into, a boot or an end under way. Nothing: it can be given.
    std::optional<bus::WakeDeliveryOutcome> busy_now(const drivers::SessionSnapshot& snap, const std::string& sid,
                                                     bool steer) const;

    drivers::DriverSessionManager& drivers_;
    bus::Clock& clock_;
    Fault fault_;
};

}  // namespace nexus::app::engine
