#include "jobs/jobs.h"

#include <limits>

namespace nexus::app::jobs {

std::int64_t next_timer_due(std::int64_t start_unix, std::int64_t period_seconds, std::int64_t now_unix) {
    if (period_seconds <= 0 || start_unix < 0) return 0;
    if (now_unix < start_unix) return start_unix;
    const auto span = static_cast<std::uint64_t>(now_unix) - static_cast<std::uint64_t>(start_unix);
    const auto per = static_cast<std::uint64_t>(period_seconds);
    const auto steps = span / per + 1u;
    if (steps > std::numeric_limits<std::uint64_t>::max() / per) return std::numeric_limits<std::int64_t>::max();
    const auto adv = steps * per;
    const auto max_add = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) -
                         static_cast<std::uint64_t>(start_unix);
    if (adv > max_add) return std::numeric_limits<std::int64_t>::max();
    return static_cast<std::int64_t>(static_cast<std::uint64_t>(start_unix) + adv);
}

Status MemoryTimerStore::load(std::uint64_t& next_id, std::vector<TimerEntry>& timers,
                              std::vector<TimerReceipt>& receipts) {
    next_id = next_id_;
    timers = timers_;
    receipts = receipts_;
    return Status{};
}

Status MemoryTimerStore::save_meta(std::uint64_t next_id) {
    next_id_ = next_id;
    return Status{};
}

Status MemoryTimerStore::upsert_timer(const TimerEntry& timer) {
    for (TimerEntry& t : timers_) {
        if (t.id == timer.id) {
            t = timer;
            return Status{};
        }
    }
    timers_.push_back(timer);
    return Status{};
}

Status MemoryTimerStore::record_receipt(const TimerReceipt& receipt) {
    for (const TimerReceipt& r : receipts_) {
        if (r.timer_id == receipt.timer_id && r.due_unix == receipt.due_unix) return Status{};
    }
    receipts_.push_back(receipt);
    return Status{};
}

TimerWheel::TimerWheel(Clock& clock, AuditLog& audit, TimerStore* store)
    : clock_(clock), audit_(audit), store_(store != nullptr ? store : &fallback_store_) {}

Status TimerWheel::load() { return store_->load(next_id_, timers_, receipts_); }

bool TimerWheel::has_receipt(std::uint64_t timer_id, std::int64_t due_unix) const {
    for (const TimerReceipt& r : receipts_) {
        if (r.timer_id == timer_id && r.due_unix == due_unix) return true;
    }
    return false;
}

Status TimerWheel::post(const TimerSpec& spec, TimerEntry& out) {
    if (spec.owner.empty() || spec.message.empty()) {
        return Status{Code::invalid, 0, "timer post: owner and message are required"};
    }
    if (spec.at_unix < 0 || spec.in_seconds < 0) {
        return Status{Code::invalid, 0, "timer post: at_unix and in_seconds must be non-negative"};
    }
    if (spec.at_unix > 0 && spec.in_seconds > 0) {
        return Status{Code::invalid, 0, "timer post: specify at_unix or in_seconds, not both"};
    }
    const std::int64_t now = clock_.now_seconds();
    if (spec.in_seconds > 0 && now > std::numeric_limits<std::int64_t>::max() - spec.in_seconds) {
        return Status{Code::invalid, 0, "timer post: in_seconds overflow"};
    }
    std::int64_t first_due = 0;
    if (spec.every_seconds != 0) {
        if (spec.every_seconds < kMinTimerPeriodSeconds || spec.every_seconds > kMaxTimerPeriodSeconds) {
            return Status{Code::invalid, 0, "timer post: every_seconds must be between 5m and 30d"};
        }
        if (spec.at_unix <= 0 && spec.in_seconds <= 0 &&
            now > std::numeric_limits<std::int64_t>::max() - spec.every_seconds) {
            return Status{Code::invalid, 0, "timer post: every_seconds overflow"};
        }
        first_due = spec.at_unix > 0 ? spec.at_unix : spec.in_seconds > 0 ? now + spec.in_seconds : now + spec.every_seconds;
    } else {
        first_due = spec.at_unix > 0 ? spec.at_unix : spec.in_seconds > 0 ? now + spec.in_seconds : 0;
    }
    if (first_due <= now) {
        return Status{Code::invalid, 0, "timer post: due time must be in the future"};
    }

    const std::uint64_t id = next_id_;
    Status s = store_->save_meta(id + 1);
    if (!s.ok()) return s;

    // Key-based replacement: a new post with the same key replaces any active pending timer cleanly, never stacks.
    struct SavedPrev { std::size_t idx; std::int64_t due; bool replaced; };
    std::vector<SavedPrev> saved_prevs;
    auto rollback_prevs = [&]() {
        for (const SavedPrev& sp : saved_prevs) {
            timers_[sp.idx].next_due_unix = sp.due;
            timers_[sp.idx].replaced = sp.replaced;
            (void)store_->upsert_timer(timers_[sp.idx]);
        }
    };
    if (!spec.key.empty()) {
        for (std::size_t i = 0; i < timers_.size(); ++i) {
            TimerEntry& prev = timers_[i];
            if (!prev.cancelled && prev.next_due_unix != 0 && prev.owner == spec.owner && prev.key == spec.key) {
                TimerEntry updated = prev;
                updated.next_due_unix = 0;
                updated.replaced = true;
                Status ps = store_->upsert_timer(updated);
                if (!ps.ok()) {
                    rollback_prevs();
                    return ps;
                }
                saved_prevs.push_back({i, prev.next_due_unix, prev.replaced});
                prev = std::move(updated);
            }
        }
    }

    TimerEntry entry;
    entry.id = id;
    entry.owner = spec.owner;
    entry.key = spec.key;
    entry.target = spec.target;
    entry.message = spec.message;
    entry.start_unix = first_due;
    entry.period_seconds = spec.every_seconds;
    entry.next_due_unix = first_due;
    if (!(s = store_->upsert_timer(entry)).ok()) {
        rollback_prevs();
        return s;
    }
    next_id_ = id + 1;
    timers_.push_back(entry);
    out = entry;
    return audit_.record(AuditKind::timer_post, spec.owner, "timer-" + std::to_string(id), "ok", spec.key);
}

Status TimerWheel::cancel(std::uint64_t id) {
    for (TimerEntry& t : timers_) {
        if (t.id == id) {
            if (t.cancelled || t.next_due_unix == 0) {
                return Status{Code::closed, 0, "timer cancel: timer is not active"};
            }
            TimerEntry updated = t;
            updated.cancelled = true;
            updated.next_due_unix = 0;
            Status s = store_->upsert_timer(updated);
            if (!s.ok()) return s;
            t = std::move(updated);
            return audit_.record(AuditKind::timer_cancel, t.owner, "timer-" + std::to_string(id), "ok", t.key);
        }
    }
    return Status{Code::not_found, 0, "timer cancel: not found"};
}

Status TimerWheel::cancel_key(const std::string& owner, const std::string& key) {
    if (key.empty()) return Status{Code::invalid, 0, "timer cancel_key: empty key"};
    bool found = false;
    for (TimerEntry& t : timers_) {
        if (!t.cancelled && t.next_due_unix != 0 && t.owner == owner && t.key == key) {
            TimerEntry updated = t;
            updated.cancelled = true;
            updated.next_due_unix = 0;
            Status s = store_->upsert_timer(updated);
            if (!s.ok()) return s;
            t = std::move(updated);
            Status as = audit_.record(AuditKind::timer_cancel, owner, "timer-" + std::to_string(t.id), "ok", key);
            if (!as.ok()) return as;
            found = true;
        }
    }
    return found ? Status{} : Status{Code::not_found, 0, "timer cancel_key: no active timer for key"};
}

Status TimerWheel::step(const std::string& owner, bool turn_open, std::vector<TimerEntry>& delivered) {
    delivered.clear();
    const std::int64_t now = clock_.now_seconds();
    for (TimerEntry& t : timers_) {
        if (t.owner != owner || t.cancelled || t.replaced || t.next_due_unix == 0 || t.next_due_unix > now) continue;
        const std::int64_t slot = t.next_due_unix;
        const bool already_fired = has_receipt(t.id, slot);
        if (!already_fired && turn_open) {
            // RepeatWakes NoMidTurn: wait until the open turn ends rather than delivering mid-turn.
            continue;
        }
        const std::int64_t next_due = t.period_seconds > 0 ? next_timer_due(t.start_unix, t.period_seconds, now) : 0;
        TimerEntry updated = t;
        updated.next_due_unix = next_due;
        if (!already_fired) {
            TimerReceipt r{t.id, slot};
            Status rs = store_->record_receipt(r);
            if (!rs.ok()) return rs;
            receipts_.push_back(r);
            Status us = store_->upsert_timer(updated);
            if (!us.ok()) return us;
            t.next_due_unix = next_due;
            delivered.push_back(t);
            Status as = audit_.record(AuditKind::timer_fire, owner, "timer-" + std::to_string(t.id), "ok",
                                      "slot=" + std::to_string(slot));
            if (!as.ok()) return as;
        } else {
            // Receipt already recorded before crash: advance past due slot without re-delivering.
            Status us = store_->upsert_timer(updated);
            if (!us.ok()) return us;
            t.next_due_unix = next_due;
        }
    }
    return Status{};
}

std::vector<TimerEntry> TimerWheel::list(const std::string& owner) const {
    std::vector<TimerEntry> out;
    for (const TimerEntry& t : timers_) {
        if (owner.empty() || t.owner == owner) out.push_back(t);
    }
    return out;
}

}  // namespace nexus::app::jobs
