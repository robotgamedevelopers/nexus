#include "bus_grants.h"

#include "nova_bus.h"

#include <algorithm>
#include <charconv>
#include <system_error>
#include <utility>

namespace nexus::app::bus {

bool loopback_bus_endpoint(std::string_view text) {
    constexpr std::string_view loopback = "127.0.0.1:";
    if (text.substr(0, loopback.size()) != loopback) return false;
    const std::string_view port = text.substr(loopback.size());
    if (port.empty() || port.size() > 5 || port.front() == '0') return false;
    unsigned value = 0;
    const char* end = port.data() + port.size();
    const auto [after, error] = std::from_chars(port.data(), end, value);
    return error == std::errc{} && after == end && value > 0 && value <= 65535;
}

bool parse_bus_roster(std::string_view text, BusRoster& out) {
    // The old grant-only output cannot establish that a sender is absent. Require the complete roster.
    if (text.size() > kBusRosterMaxBytes || text.substr(0, kBusRosterHeader.size()) != kBusRosterHeader) return false;
    BusRoster parsed;
    std::string_view rest = text.substr(kBusRosterHeader.size());
    // External peers can use a harness with no local driver. It only has to be a registry identifier.
    constexpr std::string_view identifiers = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._:/-";
    while (!rest.empty()) {
        const std::size_t eol = rest.find('\n');
        if (eol == std::string_view::npos) return false;
        const std::string_view line = rest.substr(0, eol);
        rest.remove_prefix(eol + 1);
        const std::size_t first = line.find('\t');
        if (first == std::string_view::npos) return false;
        const std::size_t second = line.find('\t', first + 1);
        if (second == std::string_view::npos) return false;
        const std::string_view name = line.substr(0, first);
        const std::string_view harness = line.substr(first + 1, second - first - 1);
        const std::size_t third = line.find('\t', second + 1);
        const std::string_view address =
            line.substr(second + 1, third == std::string_view::npos ? std::string_view::npos : third - second - 1);
        const std::string_view mode =
            third == std::string_view::npos ? std::string_view("sandbox") : line.substr(third + 1);
        if (mode != "sandbox" && mode != "no-sandbox") return false;
        if (!bus_peer_name(name) || harness.empty() || harness.size() > 128 ||
            harness.find_first_not_of(identifiers) != std::string_view::npos ||
            (!address.empty() && !loopback_bus_endpoint(address)))
            return false;
        BusRosterAI row{std::string(harness), std::string(address), mode == "no-sandbox"};
        if (!parsed.emplace(std::string(name), std::move(row)).second) return false;
    }
    out = std::move(parsed);
    return true;
}

namespace {

std::string how_it_ended(const BusRosterQueryEnd& end) {
    if (!end.launched) return "not_launched";
    if (end.timed_out) return "timed_out";
    if (end.signaled) return "signal " + std::to_string(end.exit_code);
    if (end.exit_code != 0) return "exit " + std::to_string(end.exit_code);
    return "not_a_roster";
}

}  // namespace

void BusGrants::refresh(const std::map<std::string, std::string>& local, std::uint64_t now_ms,
                        const std::string& sprint_bus) {
    owners_ = local;
    sprint_bus_ = sprint_bus;
    if (owners_.empty()) {
        // No AI to serve: v1 forgets the profile's query (a fresh one when an AI comes back). One in flight ends
        // unheard (complete discards it).
        roster_.reset();
        failure_.reset();
        deliveries_.clear();
        next_ms_ = 0;
    } else {
        for (auto it = deliveries_.begin(); it != deliveries_.end();) {
            if (owners_.count(it->first) == 0) it = deliveries_.erase(it);
            else ++it;
        }
        const bool requested = std::any_of(deliveries_.begin(), deliveries_.end(),
                                           [&](const auto& d) { return d.second.required > started_; });
        if (in_flight_ == 0 && (now_ms >= next_ms_ || (requested && !failure_))) {
            const std::uint64_t ticket = started_ + 1;
            std::string why;
            in_flight_ = ticket;
            if (submit_ && submit_(ticket, why)) {
                started_ = ticket;
            } else {
                in_flight_ = 0;
                failure_ = BusGrantsProblem{BusGrantsProblemKind::ReaderNotStarted, why};
                next_ms_ = now_ms + kBusRosterRetryMs;
            }
        }
    }
    recompute();
}

bool BusGrants::complete(std::uint64_t ticket, const BusRosterQueryEnd& end, std::uint64_t now_ms) {
    if (in_flight_ == 0 || ticket != in_flight_) return false;
    in_flight_ = 0;
    if (owners_.empty()) {
        recompute();
        return true;
    }
    BusRoster roster;
    if (end.launched && !end.timed_out && !end.signaled && end.exit_code == 0 && parse_bus_roster(end.out, roster)) {
        roster_ = std::move(roster);
        completed_ = ticket;
        failure_.reset();
        next_ms_ = now_ms + kBusRosterRefreshMs;
    } else {
        failure_ = BusGrantsProblem{BusGrantsProblemKind::RosterUnreadable, how_it_ended(end)};
        next_ms_ = now_ms + kBusRosterRetryMs;
    }
    recompute();
    return true;
}

void BusGrants::recompute() {
    addresses_.clear();
    lookup_problems_.clear();
    problem_.clear();
    known_senders_.clear();
    const bool at_sprint = loopback_bus_endpoint(sprint_bus_);
    if (!owners_.empty()) {
        if (failure_) {
            problem_.push_back(*failure_);
            for (const auto& owner : owners_) lookup_problems_.emplace(owner.first, *failure_);
        } else if (!roster_) {
            for (const auto& owner : owners_)
                lookup_problems_.emplace(owner.first, BusGrantsProblem{BusGrantsProblemKind::RosterNotLoaded, {}});
        } else {
            for (const auto& [name, harness] : owners_) {
                const auto grant = roster_->find(name);
                // An AI the registry runs under another harness is not this server's to serve.
                if (grant == roster_->end() || grant->second.harness != harness) continue;
                if (!grant->second.address.empty()) addresses_.emplace(name, grant->second.address);
                else if (at_sprint && !grant->second.no_sandbox) addresses_.emplace(name, sprint_bus_);
            }
        }
        if (roster_)
            for (const auto& row : *roster_) known_senders_.insert(row.first);
    }
    if (!sprint_bus_.empty() && !at_sprint)
        problem_.push_back(BusGrantsProblem{BusGrantsProblemKind::SprintBusNotLoopback, sprint_bus_});
}

BusPeer BusGrants::sender(const std::string& recipient, const std::string& id, const std::string& name) {
    if (owners_.count(recipient) == 0 || addresses_.count(recipient) == 0) {
        // The fault: a sender the registry once named is taken as an AI while no read begun after the offer says so.
        if (fault_ == BusGrantsFault::KnownSender && known_senders_.count(name) != 0) return BusPeer::AI;
        return BusPeer::Pending;
    }
    Delivery& delivery = deliveries_[recipient];
    if (delivery.id != id || delivery.sender != name)
        delivery = Delivery{id, name, fault_ == BusGrantsFault::StaleQuery ? started_ : started_ + 1};
    if (!roster_ || failure_ || completed_ < delivery.required) {
        if (fault_ == BusGrantsFault::KnownSender && known_senders_.count(name) != 0) return BusPeer::AI;
        return BusPeer::Pending;
    }
    return roster_->count(name) != 0 ? BusPeer::AI : BusPeer::Other;
}

BusGrants::Inspect BusGrants::inspect(const std::string& recipient) const {
    Inspect out;
    out.started = started_;
    out.completed = completed_;
    out.in_flight = in_flight_;
    out.has_roster = roster_.has_value();
    out.failed = failure_.has_value();
    const auto d = deliveries_.find(recipient);
    if (d != deliveries_.end()) {
        out.delivery_id = d->second.id;
        out.delivery_required = d->second.required;
    }
    return out;
}

}  // namespace nexus::app::bus
