// See ai_readiness.h. Each function is the step of models/AppAiReadiness.tla named beside it.

#include "ai_readiness.h"

#include <algorithm>
#include <set>
#include <utility>

namespace nexus::app::sync {

void ReadinessBook::track(const std::vector<std::string>& ais) {
    const std::set<std::string> held(ais.begin(), ais.end());
    for (auto it = entries_.begin(); it != entries_.end();) {
        it = held.count(it->first) != 0 ? std::next(it) : entries_.erase(it);     // Remove
    }
    for (const std::string& ai : ais) {
        if (entries_.try_emplace(ai).second) entries_[ai].generation = ++serial_;   // Add: Unknown, wanted
    }
}

void ReadinessBook::changed(const std::string& ai) {                            // Change
    auto it = entries_.find(ai);
    if (it == entries_.end()) return;
    Entry& e = it->second;
    e.generation = ++serial_;
    e.shown = AiReadiness::Checking;
    e.wanted = true;
    e.deepWanted = true;
}

void ReadinessBook::changedAll() {
    for (auto& [ai, e] : entries_) changed(ai);
}

std::vector<AiCheckTicket> ReadinessBook::due(std::size_t room) {                      // Start
    std::vector<AiCheckTicket> out;
    for (auto& [ai, e] : entries_) {
        if (out.size() >= room) break;
        if (!e.wanted || e.running) continue;
        e.wanted = false;
        e.running = true;
        e.runGeneration = e.generation;
        e.runDeep = std::exchange(e.deepWanted, false);
        if (!e.judged) e.shown = AiReadiness::Checking;
        out.push_back(AiCheckTicket{ai, e.generation, e.runDeep});
    }
    return out;
}

bool ReadinessBook::finish(const AiCheckTicket& ticket, const AiVerdict& verdict, std::uint64_t now) {    // Finish
    auto it = entries_.find(ticket.ai);
    if (it == entries_.end()) return false;      // dropped from the AIs while it ran
    Entry& e = it->second;
    if (!e.running || e.runGeneration != ticket.generation) return false;   // not this book's check
    e.running = false;
    if (ticket.generation != e.generation && fault != Fault::TakesStale) {
        e.wanted = true;                          // started before a change: dropped, and checked again
        e.deepWanted = e.deepWanted || e.runDeep;
        return false;
    }
    const AiReadiness before = e.shown;
    const AiVerdict was = e.verdict;
    e.verdict = verdict;
    if (e.runDeep) {
        // How far it got: ready, or refused at the provider's step, is as far as the provider (Reaches).
        const bool refused = verdict.state == AiReadiness::NotReady && verdict.cause.check == kProviderCheck;
        e.reached = verdict.state == AiReadiness::Ready || refused;
        e.provider = refused ? std::optional<AiVerdict>(verdict) : std::nullopt;
    } else if (e.provider && verdict.state != AiReadiness::NotReady) {
        e.verdict = *e.provider;                  // nothing local stops it: the provider's refusal stands
    }
    e.judged = true;
    // Ready, Unknown (a driver too old to say), or else NotReady: a verdict never shows Checking.
    e.shown = e.verdict.state == AiReadiness::Ready || e.verdict.state == AiReadiness::Unknown ? e.verdict.state :
        AiReadiness::NotReady;
    e.verdict.state = e.shown;
    if (e.shown == AiReadiness::Ready) e.verdict = AiVerdict{AiReadiness::Ready, {}};
    e.recheckAt = now + (e.shown == AiReadiness::NotReady ? notReadyRecheckMs : readyRecheckMs);
    return before != e.shown || was != e.verdict;
}

std::vector<std::string> ReadinessBook::tick(std::uint64_t now) {                      // Recheck
    std::vector<std::string> wanted;
    for (auto& [ai, e] : entries_) {
        if (!e.running && !e.wanted && e.judged && e.shown != AiReadiness::Checking && now >= e.recheckAt) {
            e.wanted = true;
            // Deep only while the last deep check stopped before the provider's step (models AppAiReadiness Tick).
            e.deepWanted = e.deepWanted || !e.reached || fault == Fault::TimedSession;
            wanted.push_back(ai);
        }
    }
    return wanted;
}

bool ReadinessBook::prompted(const std::string& ai) {                          // Prompt
    auto it = entries_.find(ai);
    if (it == entries_.end() || it->second.shown != AiReadiness::NotReady) return false;
    it->second.wanted = true;
    it->second.deepWanted = true;
    return true;
}

const ReadinessBook::Entry* ReadinessBook::find(const std::string& ai) const {
    const auto it = entries_.find(ai);
    return it == entries_.end() ? nullptr : &it->second;
}

bool ReadinessBook::settling() const {
    return std::any_of(entries_.begin(), entries_.end(), [](const auto& kv) {
        return kv.second.shown == AiReadiness::Checking || !kv.second.judged;
    });
}

} // namespace nexus::app::sync
