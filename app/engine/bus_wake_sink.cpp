#include "app/engine/bus_wake_sink.h"

#include "app/bus/types.h"
#include "app/drivers/bus_given.h"
#include "app/drivers/peer_start.h"

#include <algorithm>

#include <algorithm>

namespace nexus::app::engine {

namespace {

// v1 Hub::busDelivery's words for a failed wake (src/sync/hub.cpp:2343-2345), after "WAKE FAILED <time>: ".
std::string wake_failed(const std::string& ai) {
    return ai + "'s driver could not be started for it; nexus starts it again for what waits.";
}

}  // namespace

std::vector<bus::HeldByDriver> held_mail(const drivers::SessionSnapshot& snap) {
    std::vector<bus::HeldByDriver> out;
    if (snap.open_turn != 0) {
        for (const auto& steer : snap.pending_steers) out.push_back({steer.give, false});
        for (const std::uint64_t written : snap.untaken_steers) {
            const auto mail = std::find_if(snap.peer_steers_sent.begin(), snap.peer_steers_sent.end(),
                                           [written](const auto& s) { return s.steer_id == written; });
            out.push_back({mail == snap.peer_steers_sent.end() ? 0 : mail->give, false});
        }
    }
    for (const auto& prompt : snap.queue) {
        if (prompt.give != 0) out.push_back({prompt.give, true});
    }
    return out;
}

bus::WakeDeliveryOutcome EngineBusWakeSink::deliver(const bus::WakeDeliveryRequest& req) {
    bus::WakeDeliveryOutcome out;
    const std::string sid = resolve_session_id(req.session_id, req.recipient_ai);
    if (sid.empty()) {
        out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
        out.detail = "no driver session for " + req.recipient_ai + "." + std::to_string(req.session_id);
        return out;
    }
    const drivers::SessionSnapshot* snap = drivers_.session(sid);
    if (snap == nullptr) {
        out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
        out.detail = "driver session offline: " + sid;
        return out;
    }
    if (snap->stopped_by_person || snap->await_person) {
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "waiting for the person's prompt: " + sid;
        return out;
    }
    // At a limit: while the server chooses what the session goes on on, everything waits. With nothing to choose, another
    // AI's new message is what may have changed (app/drivers/limit_moves.cpp); a timer of the AI's own is not.
    using Waits = drivers::SessionSnapshot::Limit::Waits;
    const bool left = snap->limit.waits == Waits::Left;
    if (snap->limit.chooses() || (left && !req.peer_mail && !req.includes_unknown_peer)) {
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "held at a usage limit: " + sid;
        return out;
    }
    const bool replay = req.replay_order != 0;
    // Startup restores work the driver already owned. Its queue commit does not
    // start a driver or write a prompt. Credit checks still gate the later drain.
    const bool stage_at_startup = replay && req.startup_replay && req.peer_talk;
    // A driver that is merely not running is started for the message (row 2.6; v1 Supervisor::startDriver,
    // src/server/supervisor.cpp:2173), unless something holds it (app/drivers/peer_start.h): then not again until
    // the hold ends, at its time or on a change of state. After its failed starts it is tried again only for new
    // mail (v1 supervisor.cpp:927-932), and the message's receipt says its wake failed (v1 hub.cpp:2343-2345).
    // One that must be ended and started again first is not running for this: the message stays the bus's meanwhile.
    const bool running = snap->driver_alive && !snap->driver_down && !drivers_.starts_again_first(sid);
    // A queued replay keeps its place. Fresh mail can retry its failed start once,
    // but stays on the bus until the replay has left the queue.
    const bool replay_waits = !replay && std::any_of(snap->queue.begin(), snap->queue.end(),
        [](const auto& prompt) { return prompt.replay_order != 0; });
    const bool held_start = !running && (snap->starts_held || drivers_.start_is_refused(sid));
    // A person who lifted a stop still goes before the replay. Starting the
    // driver for that queue leaves both in place and cannot steer past either.
    const bool person_waits = !replay && !left && snap->open_turn == 0 && !snap->queue.empty() &&
                              !snap->queue.front().is_peer && !snap->queue.front().is_wake;
    // A person's prompt can also lead an unranked peer delivery already owned by the queue.
    // Fresh mail may retry a start for that delivery without retrying an ordinary person-only queue.
    const bool retry_queue = held_start && snap->open_turn == 0 &&
        (replay_waits || (person_waits && std::any_of(snap->queue.begin(), snap->queue.end(),
            [](const auto& prompt) { return prompt.is_peer && prompt.give != 0 && !prompt.timer_only; })));
    // Left at a limit, the replay waits for what new mail alone may change: it joins the queue, behind the replay, and what
    // the limit cut goes first. Once: from then on the driver has it. The account's holds are asked below.
    if (((replay_waits && !left) || person_waits) && !retry_queue) {
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = (person_waits ? "waiting for the person's prompt: " : "waiting for cut mail to be sent: ") + sid;
        return out;
    }
    // A timed message starts it as another AI's mail does (row 2.7): v1 gives both through Hub::deliverBus
    // (src/sync/hub.cpp:1883-1916) to the same pending supervisor (src/server/drivers.cpp:1185-1202).
    const bool signed_out = drivers_.held_for_sign_in(sid);
    if (running && signed_out) {
        // The account was refused on another session, or the person's own turn is trying the login: held until it lands
        // (v1 Hub::deliverBus refuses a signed-out account, hub.cpp:1834-1835).
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "held: " + sid;
        out.retry_at_ms = bus::kRetryOnNewMail;
        return out;
    }
    if (!running) {
        const auto hold = drivers::peer_start(*snap, signed_out, clock_.now_ms());
        if (hold.hold != drivers::PeerHold::None &&
            !(stage_at_startup && hold.hold == drivers::PeerHold::Credits)) {
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = "held: " + sid;
            out.retry_at_ms = hold.until_ms != 0 ? hold.until_ms : bus::kRetryOnNewMail;
            return out;
        }
        if (held_start && !replay && !req.new_mail) {
            out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
            out.detail = wake_failed(req.recipient_ai);
            out.retry_at_ms = bus::kRetryOnNewMail;
            return out;
        }
        if (drivers_.start_waits(sid)) {
            // Its start waits for what it needs, or for a refused driver to be gone: it goes on by itself.
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = "the driver is starting: " + sid;
            return out;
        }
        if (retry_queue || (!replay && drivers_.starts_before_prompt(sid))) {
            // It opens its session first: started now, and the message given once it takes a prompt.
            const auto started = drivers_.start_for_message(sid);
            out.kind = started.is_ok() ? bus::WakeDeliveryOutcome::Kind::BusyRetryLater
                                       : bus::WakeDeliveryOutcome::Kind::FailedStart;
            out.detail = started.is_ok() ? "the driver is starting: " + sid : wake_failed(req.recipient_ai);
            return out;
        }
    }
    // Held for credits: nothing but the person's own prompt goes, a steer into the person's open turn included
    // (v1 Drivers::preparePrompt refuses every send not the person's before it steers, drivers.cpp:1268-1277).
    if (!stage_at_startup &&
        !snap->credits.can_auto_send(clock_.now_ms(), snap->config.harness, snap->config.account_has_fallback)) {
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "driver session held for credits: " + sid;
        out.retry_at_ms = drivers::credits_hold_until_ms(*snap, clock_.now_ms());
        return out;
    }
    // A ranked replay can join the queue during a refused start. It spends no retry;
    // fresh mail behind it can then reach the ordinary held-start retry path.
    drivers::BusGive give{req.session_id, req.expected_attempt,
                                req.peer_mail || req.includes_unknown_peer, req.replay_order,
                                req.startup_replay || (replay && held_start),
                                req.includes_self_wake && req.peer_mail, req.shown_ids};
    // Mail v1 held has its entry already, whichever way it goes.
    std::vector<std::string> shown = req.bus_shown;
    drivers_.leave_out_shown(sid, req.shown_before, shown, &give.ids);
    if (!replay && snap->open_turn != 0) {
        if (req.is_turn_open_steer) {
            // A cut can return an unwritten steer directly to the driver's queue.
            // It keeps its original give, without a bus replay rank. Fresh mail
            // must not steer past it into the restored opener.
            if (std::any_of(snap->queue.begin(), snap->queue.end(), [](const auto& prompt) {
                    return prompt.is_peer && prompt.give != 0 && !prompt.timer_only;
                })) {
                out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
                out.detail = "waiting for queued mail to be sent: " + sid;
                return out;
            }
            using Failure = drivers::DriverSessionManager::SteerFailure;
            Failure failure = Failure::Other;
            const auto st = drivers_.steer_bus_turn(sid, req.prompt, give, std::move(shown), &failure);
            if (failure == Failure::Uncertain) {
                out.kind = bus::WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
                out.detail = "steer delivery could not be confirmed for driver session " + sid;
                return out;
            }
            if (st.is_ok()) {
                out.kind = bus::WakeDeliveryOutcome::Kind::AcceptedInTurn;
                out.vendor_turn_id = "turn-" + sid + "-" + std::to_string(snap->open_turn);
                out.detail = "steered open driver turn " + sid;
                return out;
            }
            out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
            out.detail = st.message();
            if (failure == Failure::TooLarge && req.message_ids.size() > 1)
                out.split = bus::WakeDeliveryOutcome::Split::Oldest;
            return out;
        }
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "driver turn already open: " + sid;
        return out;
    }
    if (!replay && drivers_.driver_not_ready(sid)) {
        // Its driver is starting or ending: the message stays in the bus, where the person's stop finds it and its
        // receipt is true, and is given once the driver takes a prompt.
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.detail = "the driver is not ready yet: " + sid;
        return out;
    }
    std::uint64_t turn_id = 0;
    bool delivery_uncertain = false;
    const auto st = drivers_.submit_bus_prompt(sid, req.prompt, give, &turn_id, /*is_peer=*/req.peer_talk, std::move(shown),
                                               &delivery_uncertain);
    if (delivery_uncertain) {
        // The stopped driver left durable Sending evidence. Reconciliation records the uncertainty.
        out.kind = bus::WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
        out.detail = "delivery could not be confirmed for driver session " + sid;
        return out;
    }
    if (st.is_ok()) {
        // Turn 0: it joined the session's queue (an earlier prompt still waiting), which is stored and which the driver
        // sends itself. The driver has it, so the bus must not give it again (AppRestart.tla QueuedIsBusy).
        out.kind = bus::WakeDeliveryOutcome::Kind::AcceptedInTurn;
        out.vendor_turn_id = "turn-" + sid + "-" + (turn_id != 0 ? std::to_string(turn_id) : std::string("queued"));
        out.detail = (turn_id != 0 ? "delivered to driver session " : "in the queue of driver session ") + sid;
        return out;
    }
    if (req.message_ids.size() > 1 && (st.message() == drivers::DriverSessionManager::kPromptLineTooLarge ||
                                       st.message() == drivers::DriverSessionManager::kSplitBeforeQueue)) {
        out.kind = bus::WakeDeliveryOutcome::Kind::BusyRetryLater;
        out.split = st.message() == drivers::DriverSessionManager::kSplitBeforeQueue
                        ? bus::WakeDeliveryOutcome::Split::BeforeOwnerChange
                        : bus::WakeDeliveryOutcome::Split::Oldest;
        return out;
    }
    if (!running) {
        // The start failed: tried again at the next pass; the session manager counts the failed starts and holds them
        // after kMaxFailedStarts (peer_start.h), which the check above then sees.
        out.kind = bus::WakeDeliveryOutcome::Kind::FailedStart;
        out.detail = wake_failed(req.recipient_ai);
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

bool EngineBusWakeSink::tell(std::uint64_t session_id, const std::string& recipient_ai, const std::string& notice) {
    const std::string sid = resolve_session_id(session_id, recipient_ai);
    if (sid.empty()) return false;
    const drivers::SessionSnapshot* snap = drivers_.session(sid);
    if (snap == nullptr || !snap->driver_alive || snap->driver_down || snap->stopped_by_person ||
        snap->await_person) {
        return false;
    }
    if (snap->open_turn != 0) return drivers_.steer_open_turn(sid, notice, /*person=*/false).is_ok();
    // nexus's own word is nothing that changed: it lets no refused request go (app/drivers/limit_moves.cpp).
    if (snap->limit.waits != drivers::SessionSnapshot::Limit::Waits::No) return false;
    if (!snap->queue.empty() && !snap->queue.front().is_peer && !snap->queue.front().is_wake) return false;
    if (!snap->credits.can_auto_send(clock_.now_ms(), snap->config.harness, snap->config.account_has_fallback))
        return false;
    if (drivers_.driver_not_ready(sid)) return false;
    // Taken once it is in the session's queue too: told again, it would be there twice.
    return drivers_.submit_prompt(sid, notice, nullptr, /*is_peer=*/true).is_ok();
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
    // The stop checkpoint can give an unwritten steer back to the durable session queue.
    // Its queue entry is the acceptance evidence even if the earlier single receipt named Sending.
    if (drivers_.has_queued_bus_attempt(attempt_id)) return ReconcileProbe::ConfirmedAccepted;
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
        if (bus::ascii_lower(snap->config.ai_name) != target_low || !drivers_.tab_is_open(id)) continue;
        if (snap->driver_alive && !snap->driver_down) return id;
        if (fallback.empty()) fallback = id;
    }
    return fallback;
}

}  // namespace nexus::app::engine
