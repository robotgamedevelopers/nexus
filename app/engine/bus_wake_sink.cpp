#include "app/engine/bus_wake_sink.h"

#include "app/bus/types.h"
#include "app/drivers/bus_given.h"

namespace nexus::app::engine {

bus::WakeDeliveryOutcome EngineBusWakeSink::deliver(const bus::WakeDeliveryRequest& req) {
    bus::WakeDeliveryOutcome out;
    const std::string sid = resolve_session_id(req.session_id, req.recipient_ai);
    if (sid.empty()) {
        out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
        out.detail = "no driver session for " + req.recipient_ai + "." + std::to_string(req.session_id);
        return out;
    }
    const drivers::SessionSnapshot* snap = drivers_.session(sid);
    // A waiting person goes first at the next turn boundary. A peer can still steer a
    // running turn, unless that specific turn is unwinding after a stop (checked by the driver).
    if (snap && (snap->stopped_by_person || snap->await_person ||
                 (snap->open_turn == 0 && !snap->queue.empty() &&
                  !snap->queue.front().is_peer && !snap->queue.front().is_wake))) {
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "waiting for the person's prompt: " + sid;
        return out;
    }
    if (snap == nullptr || !snap->driver_alive || snap->driver_down) {
        out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
        out.detail = "driver session offline: " + sid;
        return out;
    }
    // The driver's record that first holds this prompt carries the bus attempt (bus_given.h).
    const drivers::BusGive give{req.session_id, req.expected_attempt};
    if (snap->open_turn != 0) {
        if (req.is_turn_open_steer) {
            const auto st = drivers_.steer_bus_turn(sid, req.prompt, give, req.bus_shown, req.bus_full);
            if (st.is_ok()) {
                out.kind = bus::WakeDeliveryOutcome::Kind::AcceptedInTurn;
                out.vendor_turn_id = "turn-" + sid + "-" + std::to_string(snap->open_turn);
                out.detail = "steered open driver turn " + sid;
                return out;
            }
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = st.message();
            return out;
        }
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "driver turn already open: " + sid;
        return out;
    }
    if (!snap->credits.can_auto_send(clock_.now_ms(), snap->config.harness, snap->config.account_has_fallback)) {
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "driver session held for credits: " + sid;
        return out;
    }
    if (drivers_.driver_not_ready(sid)) {
        // Its driver is starting or ending: the message stays in the bus, where the person's stop finds it and its
        // receipt is true, and is given once the driver takes a prompt.
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "the driver is not ready yet: " + sid;
        return out;
    }
    std::uint64_t turn_id = 0;
    const auto st = drivers_.submit_bus_prompt(sid, req.prompt, give, &turn_id, /*is_peer=*/req.peer_talk,
                                                     req.bus_shown, req.bus_full);
    if (st.is_ok()) {
        // Turn 0: it joined the session's queue (an earlier prompt still waiting), which is stored and which the driver
        // sends itself. The driver has it, so the bus must not give it again (AppRestart.tla QueuedIsBusy).
        out.kind = bus::WakeDeliveryOutcome::Kind::AcceptedInTurn;
        out.vendor_turn_id = "turn-" + sid + "-" + (turn_id != 0 ? std::to_string(turn_id) : std::string("queued"));
        out.detail = (turn_id != 0 ? "delivered to driver session " : "in the queue of driver session ") + sid;
        return out;
    }
    if (st.code() == drivers::Status::Code::Conflict || turn_id == 0) {
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = st.message().empty() ? "driver busy" : st.message();
        return out;
    }
    out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
    out.detail = st.message();
    return out;
}

// The bus asks only after the driver exited or the server restarted, never while its delivery of the attempt is in
// flight (BusEngine::reconcile_state_locked refuses while active_deliveries_ holds it), and never for an attempt whose
// answer it keeps. So the driver's record decides: it has the prompt in its queue; or it was about to be sent the line
// and nothing says whether it was (bus_given.h); or the driver never took it.
bus::WakeSink::ReconcileProbe EngineBusWakeSink::probe_attempt(std::uint64_t session_id, std::uint64_t attempt_id,
                                                               const std::string&) {
    if (fault_ == Fault::ProbeByLiveness) {
        const drivers::SessionSnapshot* snap = drivers_.session(std::to_string(session_id));
        if (snap == nullptr || !snap->driver_alive || snap->driver_down) {
            return ReconcileProbe::ConfirmedNotAccepted;
        }
        return ReconcileProbe::StillPending;
    }
    const drivers::BusGiven given = drivers_.bus_given(session_id);
    if (attempt_id != 0 && given.attempt == attempt_id) {
        return given.as == drivers::BusGivenAs::Queued ? ReconcileProbe::ConfirmedAccepted
                                                       : ReconcileProbe::MayHaveAccepted;
    }
    return ReconcileProbe::ConfirmedNotAccepted;
}

std::string EngineBusWakeSink::resolve_session_id(std::uint64_t session_id, const std::string& recipient_ai) const {
    if (session_id != 0) {
        const std::string exact = std::to_string(session_id);
        if (drivers_.session(exact) != nullptr) return exact;
    }
    const std::string target_low = bus::ascii_lower(recipient_ai);
    std::string fallback;
    for (const auto& id : drivers_.session_ids()) {
        const drivers::SessionSnapshot* snap = drivers_.session(id);
        if (snap == nullptr) continue;
        if (bus::ascii_lower(snap->config.ai_name) != target_low) continue;
        if (snap->driver_alive && !snap->driver_down) return id;
        if (fallback.empty()) fallback = id;
    }
    return fallback;
}

}  // namespace nexus::app::engine
