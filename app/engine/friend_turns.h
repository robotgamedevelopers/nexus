// How the friend notes the bus holds reach an AI: on the turn that opens (v1.0.80 Hub::takeNotesCheck, notesBlock,
// friendNotesGiven), and in a turn of their own where one is worth it (Hub::wakeFriends, wakeWithNotes). Used by the
// engine (engine_friends.cpp) and, the same object, by the walk of models/FriendPush.tla (app/tests/friends_rig.h).
#pragma once

#include "app/bus/bus.h"
#include "app/bus/presence.h"
#include "app/drivers/sessions.h"

#include <cstddef>
#include <functional>
#include <string>
#include <utility>

namespace nexus::app::engine {

class FriendTurns {
public:
    using Scrub = std::function<std::string(const std::string&)>;
    // refresh: gives the bus a new reading when something changed since the last, so that a turn carries the news as it
    // is now and not a second old.
    FriendTurns(bus::BusEngine& bus, bus::WakeSink& sink, Scrub scrub, std::function<void()> refresh)
        : bus_(bus), sink_(sink), scrub_(std::move(scrub)), refresh_(std::move(refresh)) {}

    // What rides on the turn `ai` is about to open. Let go only once the driver has it.
    drivers::TurnRider rider(const std::string& ai) {
        drivers::TurnRider out;
        if (waking_) return out;  // the turn being opened is the notes' own
        refresh_();
        const auto ready = bus_.friend_notes_ready(ai);
        out.text = scrub_(bus::friend_notes_block(ready.notes));
        if (!out.text.empty()) out.taken = [this, ai, at = ready.at_ms] { bus_.friend_notes_given(ai, at); };
        return out;
    }

    // Opens the turn each waking note is worth, at most `most` of them; `woken` is told of each AI.
    std::size_t wake(std::size_t most, const std::function<void(const std::string&)>& woken = {}) {
        std::size_t opened = 0;
        for (const auto& w : bus_.friend_wakes()) {
            if (opened == most) break;
            bus::WakeDeliveryRequest req;
            req.session_id = w.session_id;
            req.recipient_ai = w.ai_name;
            req.recipient_address = w.address;
            req.prompt = scrub_(w.prompt);
            req.bus_shown = {scrub_(w.shown)};
            req.peer_mail = true;   // as another AI's: a stop of the person's keeps it
            waking_ = true;
            const auto outcome = sink_.deliver(req);
            waking_ = false;
            // A refusal keeps them for its next turn, or the next pass.
            if (outcome.kind != bus::WakeDeliveryOutcome::Kind::AcceptedInTurn) continue;
            bus_.friend_notes_given(w.ai_name, w.at_ms);
            ++opened;
            if (woken) woken(w.ai_name);
        }
        return opened;
    }

private:
    bus::BusEngine& bus_;
    bus::WakeSink& sink_;
    Scrub scrub_;
    std::function<void()> refresh_;
    bool waking_ = false;
};

}  // namespace nexus::app::engine
