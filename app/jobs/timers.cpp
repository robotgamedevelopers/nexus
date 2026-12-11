#include "jobs/jobs.h"

#include "jobs/audit_gate.h"

#include <limits>

namespace nexus::app::jobs {

std::int64_t next_timer_due(std::int64_t start_unix, std::int64_t period_seconds, std::int64_t now_unix) {
    if (period_seconds <= 0) return 0;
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

    // Key-based replacement: a new post with the same key replaces any active pending timer cleanly, never stacks.
    std::vector<std::pair<std::uint64_t, std::int64_t>> replaced;  // (id, its due time), to undo on a failed audit
    if (!spec.key.empty()) {
        for (TimerEntry& prev : timers_) {
            if (!prev.cancelled && prev.next_due_unix != 0 && prev.owner == spec.owner && prev.key == spec.key) {
                replaced.emplace_back(prev.id, prev.next_due_unix);
                prev.next_due_unix = 0;
                prev.replaced = true;
                Status ps = store_->upsert_timer(prev);
                if (!ps.ok()) return ps;
            }
        }
    }

    const std::uint64_t id = next_id_++;
    Status s = store_->save_meta(next_id_);
    if (!s.ok()) return s;

    TimerEntry entry;
    entry.id = id;
    entry.owner = spec.owner;
    entry.key = spec.key;
    entry.target = spec.target;
    entry.message = spec.message;
    entry.start_unix = first_due;
    entry.period_seconds = spec.every_seconds;
    entry.next_due_unix = first_due;
    if (!(s = store_->upsert_timer(entry)).ok()) return s;
    if (Status as = audit_.record(AuditKind::timer_post, spec.owner, "timer-" + std::to_string(id), "ok", spec.key);
        !as.ok()) {
        // Fail closed: the new timer is cancelled (the store keeps no deletes) and the timers it replaced stand again.
        entry.cancelled = true;
        entry.next_due_unix = 0;
        Status undo = store_->upsert_timer(entry);
        timers_.push_back(entry);
        for (const auto& r : replaced) {
            for (TimerEntry& prev : timers_) {
                if (prev.id != r.first) continue;
                prev.next_due_unix = r.second;
                prev.replaced = false;
                undo = audit_gate::first_failure(undo, store_->upsert_timer(prev));
            }
        }
        return audit_gate::undone("timer post", as, undo);
    }
    timers_.push_back(entry);
    out = entry;
    return Status{};
}

Status TimerWheel::cancel(std::uint64_t id) {
    for (TimerEntry& t : timers_) {
        if (t.id == id) {
            if (t.cancelled || t.next_due_unix == 0) {
                return Status{Code::closed, 0, "timer cancel: timer is not active"};
            }
            t.cancelled = true;
            t.next_due_unix = 0;
            Status s = store_->upsert_timer(t);
            if (!s.ok()) return s;
            // A stop is never held back by the audit log (audit_gate.h); a failed record is told to the caller.
            Status as = audit_.record(AuditKind::timer_cancel, t.owner, "timer-" + std::to_string(id), "ok", t.key);
            return as.ok() ? as : audit_gate::done_unrecorded("timer cancel", as);
        }
    }
    return Status{Code::not_found, 0, "timer cancel: not found"};
}

Status TimerWheel::cancel_key(const std::string& owner, const std::string& key) {
    if (key.empty()) return Status{Code::invalid, 0, "timer cancel_key: empty key"};
    bool found = false;
    for (TimerEntry& t : timers_) {
        if (!t.cancelled && t.next_due_unix != 0 && t.owner == owner && t.key == key) {
            t.cancelled = true;
            t.next_due_unix = 0;
            Status s = store_->upsert_timer(t);
            if (!s.ok()) return s;
            Status as = audit_.record(AuditKind::timer_cancel, owner, "timer-" + std::to_string(t.id), "ok", key);
            if (!as.ok()) return audit_gate::done_unrecorded("timer cancel", as);
            found = true;
        }
    }
    return found ? Status{} : Status{Code::not_found, 0, "timer cancel_key: no active timer for key"};
}

Status TimerWheel::step(const std::string& owner, bool turn_open, std::vector<TimerEntry>& delivered) {
    delivered.clear();
    Status unrecorded;
    const std::int64_t now = clock_.now_seconds();
    for (TimerEntry& t : timers_) {
        if (t.owner != owner || t.cancelled || t.replaced || t.next_due_unix == 0 || t.next_due_unix > now) continue;
        const std::int64_t slot = t.next_due_unix;
        const bool already_fired = has_receipt(t.id, slot);
        if (!already_fired && turn_open) {
            // RepeatWakes NoMidTurn: wait until the open turn ends rather than delivering mid-turn.
            continue;
        }
        if (!already_fired) {
            // Fail closed: the fire is recorded before its receipt, so a wake the log does not hold is never given;
            // the timer stays due and fires on a later step. The wakes already in delivered were recorded and stand.
            if (Status as = audit_.record(AuditKind::timer_fire, owner, "timer-" + std::to_string(t.id), "ok",
                                          "slot=" + std::to_string(slot));
                !as.ok()) {
                if (unrecorded.ok()) unrecorded = audit_gate::not_done("timer fire", as);
                continue;
            }
        }
        t.next_due_unix = t.period_seconds > 0 ? next_timer_due(t.start_unix, t.period_seconds, now) : 0;
        if (!already_fired) {
            TimerReceipt r{t.id, slot};
            Status rs = store_->record_receipt(r);
            if (!rs.ok()) return rs;
            receipts_.push_back(r);
            Status us = store_->upsert_timer(t);
            if (!us.ok()) return us;
            delivered.push_back(t);
        } else {
            // Receipt already recorded before crash: advance past due slot without re-delivering.
            Status us = store_->upsert_timer(t);
            if (!us.ok()) return us;
        }
    }
    return unrecorded;
}

std::vector<TimerEntry> TimerWheel::list(const std::string& owner) const {
    std::vector<TimerEntry> out;
    for (const TimerEntry& t : timers_) {
        if (owner.empty() || t.owner == owner) out.push_back(t);
    }
    return out;
}

}  // namespace nexus::app::jobs
