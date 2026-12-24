// The engine's coupling of the bus to the driver manager (bus::WakeSink): a taken batch given to the driver, an
// unconfirmed attempt probed after a driver exit, and an unknown-stage notice told. Moved out of engine.cpp's
// anonymous namespace so the row 2.10 suite (tests/behaviour/v1-parity/exactly-once) drives the engine's own.
#pragma once

#include "app/bus/traits.h"
#include "app/bus/types.h"
#include "app/drivers/peer_start.h"
#include "app/drivers/sessions.h"

#include <cstdint>
#include <string>

namespace nexus::app::engine {


class EngineBusWakeSink : public bus::WakeSink {
public:
    EngineBusWakeSink(drivers::DriverSessionManager& drivers, bus::Clock& clock)
        : drivers_(drivers), clock_(clock) {}

    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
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
        if (snap == nullptr) {
            out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
            out.detail = "driver session offline: " + sid;
            return out;
        }
        // A driver that is merely not running is started for the message (row 2.6; v1 Supervisor::startDriver,
        // src/server/supervisor.cpp:2173), unless something holds it (app/drivers/peer_start.h): then not again until
        // the hold ends, at its time or on a change of state. After its failed starts it is tried again only for new
        // mail (v1 supervisor.cpp:927-932), and the message's receipt says its wake failed (v1 hub.cpp:2343-2345).
        const bool running = snap->driver_alive && !snap->driver_down;
        // A timed message starts it as another AI's mail does (row 2.7): v1 gives both through Hub::deliverBus
        // (src/sync/hub.cpp:1883-1916) to the same pending supervisor (src/server/drivers.cpp:1185-1202).
        if (!running) {
            const auto hold = drivers::peer_start(*snap, clock_.now_ms());
            if (hold.hold != drivers::PeerHold::None) {
                out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
                out.detail = "held: " + sid;
                out.retry_at_ms = hold.until_ms != 0 ? hold.until_ms : bus::kRetryOnNewMail;
                return out;
            }
            if (snap->starts_held && !req.new_mail) {
                out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
                out.detail = wake_failed(req.recipient_ai);
                out.retry_at_ms = bus::kRetryOnNewMail;
                return out;
            }
            if (drivers::DriverSessionManager::boots_before_prompt(snap->config.harness)) {
                // It opens its session first: started now, and the message given once it takes a prompt.
                const auto started = drivers_.start_for_message(sid);
                out.kind = started.is_ok() ? bus::WakeDeliveryOutcome::Kind::BusyRetryLater
                                           : bus::WakeDeliveryOutcome::Kind::FailedStart;
                out.detail = started.is_ok() ? "the driver is starting: " + sid : wake_failed(req.recipient_ai);
                return out;
            }
        }
        if (snap->open_turn != 0) {
            if (req.is_turn_open_steer) {
                const auto st = drivers_.steer_open_turn(sid, req.prompt, /*person=*/false);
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
            out.retry_at_ms = drivers::credits_hold_until_ms(*snap, clock_.now_ms());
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
        const auto st = drivers_.submit_prompt(sid, req.prompt, &turn_id, /*is_peer=*/req.peer_talk);
        if (st.is_ok()) {
            // Taken: written now, or (turn 0) behind what the session's queue holds. The bus is done with it either way;
            // offered again, the queue would take a copy at every dispatch (AppRestart.tla QueuedIsBusy).
            out.kind = bus::WakeDeliveryOutcome::Kind::AcceptedInTurn;
            if (turn_id != 0) {
                out.vendor_turn_id = "turn-" + sid + "-" + std::to_string(turn_id);
                out.detail = "delivered to driver session " + sid;
            } else {
                out.detail = "queued in driver session " + sid;
            }
            return out;
        }
        if (!running) {
            // The start failed: tried again at the next pass; the session manager counts the failed starts and holds
            // them after kMaxFailedStarts (peer_start.h), which the check above then sees.
            out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
            out.detail = wake_failed(req.recipient_ai);
            return out;
        }
        if (st.code() == drivers::Status::Code::Conflict) {
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = st.message().empty() ? "driver busy" : st.message();
            return out;
        }
        out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
        out.detail = st.message();
        return out;
    }

    // Row 2.10: tells the recipient a nexus notice (a message whose stage is unknown), never a message's content: into
    // its open turn, or as a turn of its own when idle. False when it cannot be told now (no live driver, the person's
    // stop, a turn waiting for the person); the bus tells it again later.
    bool tell(std::uint64_t session_id, const std::string& recipient_ai, const std::string& notice) override {
        const std::string sid = resolve_session_id(session_id, recipient_ai);
        if (sid.empty()) return false;
        const drivers::SessionSnapshot* snap = drivers_.session(sid);
        if (snap == nullptr || !snap->driver_alive || snap->driver_down || snap->stopped_by_person ||
            snap->await_person) {
            return false;
        }
        if (snap->open_turn != 0) return drivers_.steer_open_turn(sid, notice, /*person=*/false).is_ok();
        if (!snap->queue.empty() && !snap->queue.front().is_peer && !snap->queue.front().is_wake) return false;
        if (!snap->credits.can_auto_send(clock_.now_ms(), snap->config.harness, snap->config.account_has_fallback))
            return false;
        if (drivers_.driver_not_ready(sid)) return false;
        // Taken once it is in the session's queue too: told again, it would be there twice.
        return drivers_.submit_prompt(sid, notice, nullptr, /*is_peer=*/true).is_ok();
    }

    ReconcileProbe probe_attempt(std::uint64_t session_id, std::uint64_t, const std::string&) override {
        const std::string sid = std::to_string(session_id);
        const drivers::SessionSnapshot* snap = drivers_.session(sid);
        if (snap == nullptr || !snap->driver_alive || snap->driver_down) {
            return ReconcileProbe::ConfirmedNotAccepted;
        }
        return ReconcileProbe::StillPending;
    }

protected:
    // v1 Hub::busDelivery's words for a failed wake (src/sync/hub.cpp:2343-2345), after "WAKE FAILED <time>: ".
    static std::string wake_failed(const std::string& ai) {
        return ai + "'s driver could not be started for it; nexus starts it again for what waits.";
    }

    std::string resolve_session_id(std::uint64_t session_id, const std::string& recipient_ai) const {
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

    drivers::DriverSessionManager& drivers_;
    bus::Clock& clock_;
};

}  // namespace nexus::app::engine
