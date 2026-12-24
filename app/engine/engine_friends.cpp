// The engine's half of what the AIs know of each other: it reads its drivers for them (friend_facts.h), gives the bus
// each reading when one is due (v1 Hub::serveFriendNotes), puts what the bus holds for an AI on the turn it opens
// (v1 Hub::deliverBus and apply, notesBlock) and opens the turn a new AI's note is worth (v1 Hub::wakeFriends).
#include "app/engine/engine.h"

#include "app/bus/presence.h"

#include <charconv>
#include <utility>

namespace nexus::app::engine {
namespace {

std::uint64_t session_number(const std::string& id) {
    std::uint64_t sid = 0;
    const auto parsed = std::from_chars(id.data(), id.data() + id.size(), sid);
    return parsed.ec == std::errc{} && parsed.ptr == id.data() + id.size() ? sid : 0;
}

}  // namespace

void UnifiedServerEngine::open_friend_facts(const migration::V1Registry& registry,
                                            const std::vector<RosterAiSettings>& settings) {
    FriendFactsConfig config;
    std::map<std::string, std::string> providers;
    for (const auto& account : registry.accounts) {
        providers[account.name] = account.provider;
        config.account_text[account.name] = !account.email.empty()   ? account.email
                                            : !account.label.empty() ? account.label
                                                                     : account.name;
    }
    for (std::size_t i = 0; i < registry.ais.size(); ++i) {
        const auto& ai = registry.ais[i];
        FriendSeat seat;
        seat.ai = ai.name;
        seat.account = !ai.preferred.empty() ? ai.preferred : ai.accounts.empty() ? std::string() : ai.accounts.front();
        if (const auto it = providers.find(seat.account); it != providers.end()) seat.harness = it->second;
        seat.admin = seat_is_admin(ai.name);
        if (i < settings.size()) {
            seat.limited = settings[i].limited;
            seat.max_subagents = settings[i].max_subagents;
        }
        config.seats.push_back(std::move(seat));
    }
    config.is_admin = [this](const std::string& ai) { return seat_is_admin(ai); };
    config.signed_out = [this](const std::string& account) { return ai_facts_ && ai_facts_->signed_out(account); };
    config.not_ready = [this](const std::string& ai) -> std::string {
        if (!ai_facts_ || !ai_facts_->not_ready(ai)) return {};
        const auto cause = ai_facts_->record(ai).cause;
        return "its health check " + cause.check + " failed" + (cause.error.empty() ? "" : ": " + cause.error);
    };
    friend_facts_ = std::make_unique<FriendFacts>(std::move(config));
    drivers_->set_turn_rider([this](const std::string& ai, const std::string&) { return friend_rider(ai); });
}

void UnifiedServerEngine::see_friend(const drivers::SessionSnapshot& snap, std::uint64_t sid, std::uint64_t now_ms) {
    if (!friend_facts_) return;
    friend_facts_->session_seen(snap, sid, !bus_->session_archived(sid),
                                drivers_->shown_activity(snap.config.session_id, now_ms), now_ms);
}

drivers::TurnRider UnifiedServerEngine::friend_rider(const std::string& ai) {
    drivers::TurnRider rider;
    if (waking_friends_ || !bus_) return rider;
    const auto ready = bus_->friend_notes_ready(ai);
    rider.text = bus::friend_notes_block(ready.notes);
    if (rider.text.empty()) return rider;
    if (shared_redactor_) rider.text = shared_redactor_->scrub(rider.text);
    rider.taken = [this, ai, at = ready.at_ms] { bus_->friend_notes_given(ai, at); };
    return rider;
}

bool UnifiedServerEngine::read_friends(std::uint64_t now_ms) {
    if (!friend_facts_ || !drivers_) return false;
    if (!friends_seeded_) {
        // The first reading tells nothing of what it finds, so it must find everyone.
        for (const auto& id : drivers_->session_ids()) {
            const auto* snap = drivers_->session(id);
            const auto sid = session_number(id);
            if (snap != nullptr && sid != 0) see_friend(*snap, sid, now_ms);
        }
        friends_seeded_ = true;
    }
    if (!bus_->friends_due(friend_facts_->take_changed())) return false;
    bus_->update_friends(friend_facts_->read(now_ms));
    return true;
}

std::size_t UnifiedServerEngine::wake_friends() {
    std::size_t opened = 0;
    for (const auto& wake : bus_->friend_wakes()) {
        bus::WakeDeliveryRequest req;
        req.session_id = wake.session_id;
        req.recipient_ai = wake.ai_name;
        req.recipient_address = wake.address;
        req.prompt = shared_redactor_ ? shared_redactor_->scrub(wake.prompt) : wake.prompt;
        waking_friends_ = true;
        const auto outcome = bus_wake_sink_->deliver(req);
        waking_friends_ = false;
        // Only once given: a refusal keeps them for its next turn, or the next pass.
        if (outcome.kind != bus::WakeDeliveryOutcome::Kind::AcceptedInTurn) continue;
        bus_->friend_notes_given(wake.ai_name, wake.at_ms);
        ++opened;
    }
    return opened;
}

std::string UnifiedServerEngine::who(const std::string& caller, const std::string& asked) {
    std::map<std::uint64_t, bus::BusEngine::TabSettings> settings;
    for (const auto& id : drivers_->session_ids()) {
        const auto* snap = drivers_->session(id);
        const auto sid = session_number(id);
        if (snap != nullptr && sid != 0) settings[sid] = {snap->config.model, snap->config.effort, {}, friend_facts_->down(sid)};
    }
    const std::string text = bus_->who_for(caller, asked, friend_facts_->read(engine_now_ms()), settings);
    return shared_redactor_ ? shared_redactor_->scrub(text) : text;
}

}  // namespace nexus::app::engine
