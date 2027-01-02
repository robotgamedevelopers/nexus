// See ai_readiness.h. Each function is the step of models/AIReadiness.tla named beside it.

#include "server/ai_readiness.h"

#include <algorithm>
#include <set>
#include <utility>

namespace nexus::server {

using sync::Readiness;

void ReadinessBook::track(const std::vector<std::string>& ais) {
    const std::set<std::string> held(ais.begin(), ais.end());
    for (auto it = entries_.begin(); it != entries_.end();) {
        it = held.contains(it->first) ? std::next(it) : entries_.erase(it);     // Remove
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
    e.shown = Readiness::Checking;
    e.wanted = true;
    e.deepWanted = true;
}

void ReadinessBook::changedAll() {
    for (auto& [ai, e] : entries_) changed(ai);
}

std::vector<Ticket> ReadinessBook::due(std::size_t room) {                      // Start
    std::vector<Ticket> out;
    for (auto& [ai, e] : entries_) {
        if (out.size() >= room) break;
        if (!e.wanted || e.running) continue;
        e.wanted = false;
        e.running = true;
        e.runGeneration = e.generation;
        e.runDeep = std::exchange(e.deepWanted, false);
        if (!e.judged) e.shown = Readiness::Checking;
        out.push_back(Ticket{ai, e.generation, e.runDeep});
    }
    return out;
}

bool ReadinessBook::finish(const Ticket& ticket, const Verdict& verdict, Millis now) {    // Finish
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
    const Readiness before = e.shown;
    const Verdict was = e.verdict;
    e.verdict = verdict;
    if (e.runDeep) {
        // How far it got: ready, or refused at the provider's step, is as far as the provider (Reaches).
        const bool refused = verdict.state == Readiness::NotReady && verdict.check == kProviderCheck;
        e.reached = verdict.state == Readiness::Ready || refused;
        e.provider = refused ? std::optional<Verdict>(verdict) : std::nullopt;
    } else if (e.provider && verdict.state != Readiness::NotReady) {
        e.verdict = *e.provider;                  // nothing local stops it: the provider's refusal stands
    }
    e.judged = true;
    // Ready, Unknown (a driver too old to say), or else NotReady: a verdict never shows Checking.
    e.shown = e.verdict.state == Readiness::Ready || e.verdict.state == Readiness::Unknown ? e.verdict.state :
        Readiness::NotReady;
    e.verdict.state = e.shown;
    if (e.shown == Readiness::Ready) e.verdict = Verdict{Readiness::Ready, {}, {}, {}};
    e.recheckAt = now + (e.shown == Readiness::NotReady ? notReadyRecheckMs : readyRecheckMs);
    return before != e.shown || was != e.verdict;
}

std::vector<std::string> ReadinessBook::tick(Millis now) {                      // Recheck
    std::vector<std::string> wanted;
    for (auto& [ai, e] : entries_) {
        if (!e.running && !e.wanted && e.judged && e.shown != Readiness::Checking && now >= e.recheckAt) {
            e.wanted = true;
            // Deep only while the last deep check stopped before the provider's step (models AIReadiness Tick).
            e.deepWanted = e.deepWanted || !e.reached || fault == Fault::TimedSession;
            wanted.push_back(ai);
        }
    }
    return wanted;
}

void ReadinessBook::recheckNow(const std::string& ai) {
    if (const auto it = entries_.find(ai); it != entries_.end()) it->second.recheckAt = 0;
}

bool ReadinessBook::prompted(const std::string& ai) {                          // Prompt
    auto it = entries_.find(ai);
    if (it == entries_.end() || it->second.shown != Readiness::NotReady) return false;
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
        return kv.second.shown == Readiness::Checking || !kv.second.judged;
    });
}

} // namespace nexus::server
