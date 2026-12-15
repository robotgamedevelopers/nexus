#include "jobs/jobs.h"

#include <algorithm>
#include <cstdio>
#include <limits>

namespace nexus::app::jobs {

namespace {

const char* const kPoolName =
    "this nexus server's reservations, for nexus_reserve calls only; nova-reserve in a shell keeps the "
    "machine's separate pool (/var/tmp/nova-reserve) and the two do not exclude each other";

int lease_taken(const ReserveLease& l, int capacity) {
    return l.exclusive ? capacity : std::max(1, l.slots);
}

}  // namespace

Status MemoryReserveStore::load(int& capacity, std::vector<ReserveLease>& leases) {
    capacity = capacity_;
    leases = leases_;
    return Status{};
}

Status MemoryReserveStore::save(int capacity, const std::vector<ReserveLease>& leases) {
    capacity_ = capacity;
    leases_ = leases;
    return Status{};
}

namespace {

void copy_lease_reusing_cap(ReserveLease& dst, const ReserveLease& src) {
    dst.owner.assign(src.owner.data(), src.owner.size());
    dst.token.assign(src.token.data(), src.token.size());
    dst.expires_unix = src.expires_unix;
    dst.slots = src.slots;
    dst.exclusive = src.exclusive;
    dst.job = src.job;
}

void reset_reply_reusing_cap(ReserveReply& reply, const char* pool_name) {
    reply.state.clear();
    reply.pool.assign(pool_name);
    reply.capacity = 1;
    reply.available = 1;
    reply.exit_code_hint = 0;
    reply.has_lease = false;
    reply.your_lease.owner.clear();
    reply.your_lease.token.clear();
    reply.your_lease.expires_unix = 0;
    reply.your_lease.slots = 1;
    reply.your_lease.exclusive = false;
    reply.your_lease.job = false;
}

}  // namespace

ReservePool::ReservePool(Clock& clock, AuditLog& audit, ReserveStore* store, CapabilityChecker* caps)
    : clock_(clock), audit_(audit), store_(store != nullptr ? store : &fallback_store_), caps_(caps) {
    leases_.reserve(64);
}

Status ReservePool::load() {
    Status s = store_->load(capacity_, leases_);
    if (leases_.capacity() < 64) leases_.reserve(64);
    return s;
}

void ReservePool::expire_leases(std::int64_t now) {
    leases_.erase(std::remove_if(leases_.begin(), leases_.end(),
                                 [now](const ReserveLease& l) { return l.expires_unix <= now; }),
                  leases_.end());
}

int ReservePool::used_slots() const {
    int used = 0;
    for (const ReserveLease& l : leases_) used += lease_taken(l, capacity_);
    return used;
}

int ReservePool::free_slots() const {
    const int used = used_slots();
    return capacity_ >= used ? capacity_ - used : 0;
}

std::string ReservePool::next_token() {
    ++token_seq_;
    std::uint64_t h = 14695981039346656037ull;
    const std::uint64_t vals[] = {static_cast<std::uint64_t>(clock_.now_seconds()), token_seq_};
    for (std::uint64_t v : vals) {
        for (int b = 0; b < 8; ++b) h = (h ^ ((v >> (b * 8)) & 0xffu)) * 1099511628211ull;
    }
    char buf[33];
    std::snprintf(buf, sizeof buf, "%016llx%016llx", static_cast<unsigned long long>(h),
                  static_cast<unsigned long long>(token_seq_));
    return buf;
}

std::vector<ReserveLease> ReservePool::active_leases() {
    expire_leases(clock_.now_seconds());
    return leases_;
}

bool ReservePool::check_slot(std::string_view owner, int want_slots, bool exclusive,
                             int& out_available, bool* out_held_by_owner) noexcept {
    expire_leases(clock_.now_seconds());
    out_available = free_slots();
    if (out_held_by_owner != nullptr) *out_held_by_owner = false;
    if (!owner.empty()) {
        for (const ReserveLease& l : leases_) {
            if (l.owner == owner) {
                if (out_held_by_owner != nullptr) *out_held_by_owner = true;
                if (exclusive) return l.exclusive;
                const int held = lease_taken(l, capacity_);
                return want_slots <= held;
            }
        }
    }
    if (want_slots < 1 || want_slots > capacity_) return false;
    if (exclusive) return out_available == capacity_;
    return out_available >= want_slots;
}

Status ReservePool::execute(const ReserveRequest& req, ReserveReply& reply) {
    reset_reply_reusing_cap(reply, kPoolName);
    if (req.owner.empty() && req.action != "set") {
        return Status{Code::invalid, 0, "reserve: owner is required"};
    }
    const int minutes = req.has_minutes ? req.minutes : 15;
    if (req.has_minutes && req.action != "acquire" && req.action != "renew") {
        return Status{Code::invalid, 0, "reserve: minutes applies to acquire or renew"};
    }
    if (minutes < kMinReserveMinutes || minutes > kMaxReserveMinutes) {
        return Status{Code::invalid, 0, "reserve: minutes must be between 1 and 120"};
    }
    if (req.has_exclusive && req.action != "acquire") {
        return Status{Code::invalid, 0, "reserve: exclusive applies to acquire"};
    }
    const bool needs_lease = (req.action == "renew" || req.action == "release");
    if (needs_lease != !req.lease.empty()) {
        return Status{Code::invalid, 0, "reserve: supply the lease only for renew or release"};
    }

    const std::int64_t now = clock_.now_seconds();
    expire_leases(now);

    if (req.action == "set") {
        if (caps_ == nullptr || req.principal.empty() || !caps_->granted(req.principal, "reserve.set")) {
            (void)audit_.record(AuditKind::capability_refused, req.principal, "reserve.set", "refused");
            return Status{Code::invalid, 0, "reserve set: reserve.set capability required"};
        }
        if (!req.has_slots || req.slots < 1 || req.slots > kMaxReserveCapacity) {
            return Status{Code::invalid, 0, "reserve set: capacity must be between 1 and 1024"};
        }
        Status ss = store_->save(req.slots, leases_);
        if (!ss.ok()) return ss;
        capacity_ = req.slots;
        reply.state = "configured";
        reply.capacity = capacity_;
        reply.available = free_slots();
        // As in status, report an existing reservation to its owner even
        // when the new capacity is smaller than the reservation.
        for (const auto& lease : leases_) {
            if (!req.owner.empty() && lease.owner == req.owner) {
                reply.has_lease = true;
                copy_lease_reusing_cap(reply.your_lease, lease);
                break;
            }
        }
        return audit_.record(AuditKind::reserve_set, req.principal, "pool", "ok",
                             "capacity=" + std::to_string(capacity_));
    }

    int want = 1;
    if (req.has_slots) {
        if (req.action != "acquire") return Status{Code::invalid, 0, "reserve: slots applies only to acquire or set"};
        if (req.has_exclusive && req.exclusive) {
            return Status{Code::invalid, 0, "reserve: exclusive takes every slot; give slots or exclusive, not both"};
        }
        want = req.slots;
        if (want < 1 || want > capacity_) {
            return Status{Code::invalid, 0, "reserve: slots must be between 1 and pool capacity"};
        }
    }

    reply.capacity = capacity_;
    reply.available = free_slots();

    ReserveLease* mine = nullptr;
    for (ReserveLease& l : leases_) {
        if (l.owner == req.owner) { mine = &l; break; }
    }

    if (req.action == "status") {
        reply.state.assign("status");
        if (mine != nullptr) { reply.has_lease = true; copy_lease_reusing_cap(reply.your_lease, *mine); }
        return Status{};
    }

    if (req.action == "acquire") {
        const bool want_excl = req.has_exclusive && req.exclusive;
        if (mine != nullptr) {
            if (req.job || mine->job) {
                reply.state = "busy";
                reply.exit_code_hint = kReserveNoSlotExit;
                reply.has_lease = true;
                reply.your_lease = *mine;
                (void)audit_.record(AuditKind::reserve_busy, req.owner, "pool", "busy");
                return Status{};
            }
            if (req.has_exclusive && want_excl != mine->exclusive) {
                return Status{Code::invalid, 0, "reserve: release your current reservation before changing its mode"};
            }
            if (req.has_slots && !mine->exclusive && want != lease_taken(*mine, capacity_)) {
                return Status{Code::invalid, 0, "reserve: release your current reservation before changing its slots"};
            }
            reply.state.assign("held");
            reply.has_lease = true;
            copy_lease_reusing_cap(reply.your_lease, *mine);
            return Status{};
        }
        if (reply.available < want || (want_excl && reply.available != capacity_)) {
            reply.state = "busy";
            reply.exit_code_hint = kReserveNoSlotExit;
            (void)audit_.record(AuditKind::reserve_busy, req.owner, "pool", "busy",
                          "want=" + std::to_string(want_excl ? capacity_ : want) + ",avail=" + std::to_string(reply.available));
            return Status{};
        }
        ReserveLease created;
        created.owner = req.owner;
        created.token = next_token();
        const std::int64_t ttl = static_cast<std::int64_t>(minutes) * 60;
        if (now > std::numeric_limits<std::int64_t>::max() - ttl) {
            return Status{Code::invalid, 0, "reserve: timestamp overflow"};
        }
        created.expires_unix = now + ttl;
        created.exclusive = want_excl;
        created.slots = want_excl ? capacity_ : want;
        created.job = req.job;
        leases_.push_back(created);
        Status ss = store_->save(capacity_, leases_);
        if (!ss.ok()) {
            leases_.pop_back();
            return ss;
        }
        reply.state = "held";
        reply.available = free_slots();
        reply.has_lease = true;
        reply.your_lease = created;
        return audit_.record(AuditKind::reserve_acquire, req.owner, created.token, "ok",
                             "slots=" + std::to_string(created.slots));
    }

    if (req.action == "renew" || req.action == "release") {
        if (mine != nullptr && mine->job && !req.job) {
            return Status{Code::invalid, 0, "reserve: a running job owns this lease"};
        }
        if (mine == nullptr) {
            if (req.action == "release") {
                reply.state = "no_lease";
                return Status{};
            }
            return Status{Code::not_found, 0, "reserve: no active reservation to renew"};
        }
        if (mine->token != req.lease) {
            return Status{Code::invalid, 0, "reserve: lease token does not match the active reservation"};
        }
        if (req.action == "release") {
            const std::string tok = mine->token;
            // A failed save must leave the active lease available for retry.
            auto remaining = leases_;
            remaining.erase(std::remove_if(remaining.begin(), remaining.end(),
                                           [&](const ReserveLease& l) { return l.owner == req.owner; }),
                            remaining.end());
            Status ss = store_->save(capacity_, remaining);
            if (!ss.ok()) return ss;
            leases_.swap(remaining);
            reply.state = "released";
            reply.available = free_slots();
            return audit_.record(AuditKind::reserve_release, req.owner, tok, "ok");
        }
        const std::int64_t ttl = static_cast<std::int64_t>(minutes) * 60;
        if (now > std::numeric_limits<std::int64_t>::max() - ttl) {
            return Status{Code::invalid, 0, "reserve: timestamp overflow"};
        }
        const auto old_expiry = mine->expires_unix;
        mine->expires_unix = now + ttl;
        Status ss = store_->save(capacity_, leases_);
        if (!ss.ok()) {
            mine->expires_unix = old_expiry;
            return ss;
        }
        const ReserveLease& updated = *mine;
        reply.state = "held";
        reply.has_lease = true;
        reply.your_lease = updated;
        return audit_.record(AuditKind::reserve_renew, req.owner, updated.token, "ok");
    }

    return Status{Code::invalid, 0, "reserve: unknown reservation action"};
}

}  // namespace nexus::app::jobs
