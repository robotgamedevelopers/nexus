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

std::string capability_refusal(const CapabilityChecker* caps, const std::string& principal,
                               const std::string& capability) {
    const std::string who = principal.empty() ? "this AI" : principal;
    std::string how;
    if (caps != nullptr) {
        how = caps->grant_how(principal, capability);
    } else {
        how = "adding the line \"" + (principal.empty() ? std::string("<your AI name>") : principal) + " " +
              capability + "\" to the server's grants";
    }
    return "requires the " + capability + " capability, which " + who + " does not hold; the person, or the AI " +
           "marked admin in ais.json, grants it by " + how + "; ask for it with nexus_bus_send to the admin AI, or " +
           "ask the person in your tab, naming " + capability + " and what you need it for";
}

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
    std::lock_guard<std::mutex> lock(mu_);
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

Status ReservePool::next_token(std::string& out_token) {
    std::uint8_t raw[16]{};
    if (token_rng_) {
        if (!token_rng_(raw, sizeof raw)) return Status{Code::os, 0, "reserve: token RNG failed"};
    } else {
        Status rs = core::platform::random_bytes(raw, sizeof raw);
        if (!rs.ok()) {
            return Status{rs.code == Code::ok ? Code::os : rs.code, rs.os_error,
                          "reserve: CSPRNG failed minting lease token"};
        }
    }
    static constexpr char kHex[] = "0123456789abcdef";
    out_token.clear();
    out_token.reserve(32);
    for (std::uint8_t b : raw) {
        out_token.push_back(kHex[(b >> 4) & 0x0fu]);
        out_token.push_back(kHex[b & 0x0fu]);
    }
    return Status{};
}

Status ReservePool::commit(int capacity, std::vector<ReserveLease> leases) {
    Status ss = store_->save(capacity, leases);
    if (!ss.ok()) return ss;
    capacity_ = capacity;
    leases_ = std::move(leases);
    return Status{};
}

std::vector<ReserveLease> ReservePool::active_leases() {
    std::lock_guard<std::mutex> lock(mu_);
    expire_leases(clock_.now_seconds());
    return leases_;
}

bool ReservePool::check_slot(std::string_view owner, int want_slots, bool exclusive,
                             int& out_available, bool* out_held_by_owner) noexcept {
    std::lock_guard<std::mutex> lock(mu_);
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
    std::lock_guard<std::mutex> lock(mu_);
    return execute_locked(req, reply);
}

Status ReservePool::execute_locked(const ReserveRequest& in, ReserveReply& reply) {
    reset_reply_reusing_cap(reply, kPoolName);
    // set is judged first, its grant and then its capacity, and then answers as status does with the new capacity,
    // the caller's own lease included (v1 operate: set becomes status).
    ReserveRequest req = in;
    const bool set = in.action == "set";
    int set_capacity = capacity_;
    if (set) {
        if (caps_ == nullptr || in.principal.empty() || !caps_->granted(in.principal, "reserve.set")) {
            (void)audit_.record(AuditKind::capability_refused, in.principal, "reserve.set", "refused");
            return Status{Code::invalid, 0, "reserve: " + capability_refusal(caps_, in.principal, "reserve.set")};
        }
        if (!in.has_slots || in.slots < 1 || in.slots > kMaxReserveCapacity) {
            return Status{Code::invalid, 0, "reserve: slots must be between 1 and 1024"};
        }
        set_capacity = in.slots;
        req.action = "status";
        req.has_slots = false;
    }
    if (req.owner.empty() && !set && req.action != "status") {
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
    if (req.has_slots && req.action != "acquire") {
        return Status{Code::invalid, 0, "reserve: slots applies to set, acquire or run"};
    }

    const std::int64_t now = clock_.now_seconds();
    expire_leases(now);

    bool configured = false;
    if (set) {
        if (Status ss = commit(set_capacity, leases_); !ss.ok()) return ss;
        Status as = audit_.record(AuditKind::reserve_set, req.principal, "pool", "ok",
                                  "capacity=" + std::to_string(capacity_));
        if (!as.ok()) return as;
        configured = true;
    }

    int want = 1;
    if (req.has_slots) {
        if (req.has_exclusive && req.exclusive) {
            return Status{Code::invalid, 0, "reserve: exclusive takes every slot; give slots or exclusive, not both"};
        }
        want = req.slots;
        if (want < 1 || want > capacity_) {
            return Status{Code::invalid, 0,
                          "reserve: slots is the number of slots to take, 1 to this host's capacity, " +
                              std::to_string(capacity_) + "; " + std::to_string(want) + " asked"};
        }
    }

    reply.capacity = capacity_;
    reply.available = free_slots();

    const ReserveLease* mine = nullptr;
    std::size_t mine_at = 0;
    if (!req.owner.empty()) {
        for (std::size_t i = 0; i < leases_.size(); ++i) {
            if (leases_[i].owner == req.owner) { mine = &leases_[i]; mine_at = i; break; }
        }
    }

    if (req.action == "status" || configured) {
        reply.state.assign(configured ? "configured" : "status");
        if (mine != nullptr) { reply.has_lease = true; copy_lease_reusing_cap(reply.your_lease, *mine); }
        return Status{};
    }

    if (req.action == "acquire") {
        const bool want_excl = req.has_exclusive && req.exclusive;
        if (mine != nullptr) {
            if (req.job || mine->job) {
                reply.state = "busy";
                reply.exit_code_hint = kReserveNoSlotExit;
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
        if (Status ts = next_token(created.token); !ts.ok()) return ts;
        const std::int64_t ttl = static_cast<std::int64_t>(minutes) * 60;
        if (now > std::numeric_limits<std::int64_t>::max() - ttl) {
            return Status{Code::invalid, 0, "reserve: timestamp overflow"};
        }
        created.expires_unix = now + ttl;
        created.exclusive = want_excl;
        created.slots = want_excl ? capacity_ : want;
        created.job = req.job;
        std::vector<ReserveLease> next = leases_;
        next.push_back(created);
        if (Status ss = commit(capacity_, std::move(next)); !ss.ok()) return ss;
        reply.state = "held";
        reply.available = free_slots();
        reply.has_lease = true;
        reply.your_lease = created;
        return audit_.record(AuditKind::reserve_acquire, req.owner, "lease", "ok",
                             "slots=" + std::to_string(created.slots));
    }

    if (req.action == "renew" || req.action == "release") {
        if (mine != nullptr && mine->job && !req.job) {
            return Status{Code::invalid, 0, "reserve: the command owns this lease"};
        }
        if (mine == nullptr) {
            if (req.action == "release") {
                reply.state = "no_lease";
                return Status{};
            }
            return Status{Code::not_found, 0, "reserve: no active reservation to renew"};
        }
        if (mine->token != req.lease) {
            return Status{Code::invalid, 0, "reserve: the lease does not match the active reservation"};
        }
        std::vector<ReserveLease> next = leases_;
        if (req.action == "release") {
            next.erase(next.begin() + static_cast<std::ptrdiff_t>(mine_at));
            if (Status ss = commit(capacity_, std::move(next)); !ss.ok()) return ss;
            reply.state = "released";
            reply.available = free_slots();
            return audit_.record(AuditKind::reserve_release, req.owner, "lease", "ok");
        }
        const std::int64_t ttl = static_cast<std::int64_t>(minutes) * 60;
        if (now > std::numeric_limits<std::int64_t>::max() - ttl) {
            return Status{Code::invalid, 0, "reserve: timestamp overflow"};
        }
        next[mine_at].expires_unix = now + ttl;
        const ReserveLease updated = next[mine_at];
        if (Status ss = commit(capacity_, std::move(next)); !ss.ok()) return ss;
        reply.state = "held";
        reply.has_lease = true;
        reply.your_lease = updated;
        return audit_.record(AuditKind::reserve_renew, req.owner, "lease", "ok");
    }

    return Status{Code::invalid, 0, "reserve: unknown reservation action"};
}

}  // namespace nexus::app::jobs
