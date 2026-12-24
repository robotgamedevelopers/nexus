#include "bridge.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace nexus::app::bus {

namespace {

constexpr int kMaxCasRetries = 16;
constexpr std::string_view kMagic = "NXBRIDGE2";
// How an attempt ended unknown, when its transport did not say (v1's words for each, src/server/bus_relay.cpp).
constexpr std::string_view kCutHow = "it was cut before its answer";
constexpr std::string_view kStoppedHow = "the server stopped while it ran";
constexpr std::string_view kNotSavedHow = "it ended, but the server could not save its answer";

void put_u64(std::string& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
}

void put_str(std::string& out, std::string_view s) {
    put_u64(out, static_cast<std::uint64_t>(s.size()));
    out.append(s.data(), s.size());
}

class Reader {
public:
    explicit Reader(std::string_view in) : in_(in) {}
    bool u64(std::uint64_t& v) {
        if (in_.size() - at_ < 8) return false;
        v = 0;
        for (int i = 0; i < 8; ++i) {
            v |= static_cast<std::uint64_t>(static_cast<unsigned char>(in_[at_ + static_cast<std::size_t>(i)]))
                 << (8 * i);
        }
        at_ += 8;
        return true;
    }
    bool str(std::string& s) {
        std::uint64_t n = 0;
        if (!u64(n) || n > in_.size() - at_) return false;
        s.assign(in_.data() + at_, static_cast<std::size_t>(n));
        at_ += static_cast<std::size_t>(n);
        return true;
    }
    bool literal(std::string_view lit) {
        if (in_.size() - at_ < lit.size() || in_.substr(at_, lit.size()) != lit) return false;
        at_ += lit.size();
        return true;
    }
    bool done() const { return at_ == in_.size(); }

private:
    std::string_view in_;
    std::size_t at_ = 0;
};

// The store's own failures: the message is not at fault, so it is not acknowledged and comes again.
bool store_failure(const std::string& code) {
    return code == "cas_conflict" || code == "cas_exhausted" || code == "store_io" || code == "corrupt_store" ||
           code == "read_only" || code == "no_home" || code == "no_keyed_store" ||
           code == "message_id_unavailable" || code == "message_id_collision";
}

bool settled(const OutboxEntry& e) {
    return e.stage == OutboxStage::Relayed ||
           ((e.stage == OutboxStage::Unknown || e.stage == OutboxStage::NotSent) && e.told);
}

bool to_tell(const OutboxEntry& e) {
    return (e.stage == OutboxStage::Unknown || e.stage == OutboxStage::NotSent) && !e.told;
}

// A settled entry keeps its key, not its text.
void drop_text(OutboxEntry& e) {
    e.mail.subject.clear();
    e.mail.body.clear();
    e.mail.reply_to.clear();
}

}  // namespace

std::string encode_bridge_state(const BridgeState& st) {
    std::string out(kMagic);
    put_u64(out, static_cast<std::uint64_t>(st.entries.size()));
    for (const auto& kv : st.entries) {
        const OutboxEntry& e = kv.second;
        put_str(out, e.mail.key);
        put_str(out, e.mail.endpoint);
        put_str(out, e.mail.from_ai);
        put_str(out, e.mail.subject);
        put_str(out, e.mail.body);
        put_str(out, e.mail.reply_to);
        put_u64(out, static_cast<std::uint64_t>(e.stage));
        put_u64(out, e.accepted_at_ms);
        put_u64(out, e.failed_attempts);
        put_u64(out, e.next_attempt_ms);
        put_u64(out, e.settled_at_ms);
        put_u64(out, e.told ? 1u : 0u);
        put_str(out, e.detail);
    }
    return out;
}

Status decode_bridge_state(std::string_view bytes, BridgeState& out) {
    out = BridgeState{};
    auto bad = [](const std::string& why) {
        return Status::Refused("corrupt_store", "bridge record unreadable: " + why, "restore the store from backup");
    };
    Reader r(bytes);
    if (!r.literal(kMagic)) return bad("not a bridge record");
    std::uint64_t n = 0;
    if (!r.u64(n)) return bad("truncated entry count");
    for (std::uint64_t i = 0; i < n; ++i) {
        OutboxEntry e;
        std::uint64_t stage = 0, told = 0;
        if (!r.str(e.mail.key) || !r.str(e.mail.endpoint) || !r.str(e.mail.from_ai) || !r.str(e.mail.subject) ||
            !r.str(e.mail.body) || !r.str(e.mail.reply_to) || !r.u64(stage) || !r.u64(e.accepted_at_ms) ||
            !r.u64(e.failed_attempts) || !r.u64(e.next_attempt_ms) || !r.u64(e.settled_at_ms) || !r.u64(told) ||
            !r.str(e.detail)) {
            return bad("truncated entry");
        }
        if (e.mail.key.empty()) return bad("entry without a key");
        if (stage > static_cast<std::uint64_t>(OutboxStage::NotSent)) return bad("unknown stage");
        if (told > 1) return bad("told is not a flag");
        e.stage = static_cast<OutboxStage>(stage);
        e.told = told == 1;
        std::string key = e.mail.key;
        if (!out.entries.emplace(std::move(key), std::move(e)).second) return bad("key twice");
    }
    if (!r.done()) return bad("trailing bytes");
    return Status::Ok();
}

OutsideBridge::OutsideBridge(StoreBackend& store, Apply apply, Tell tell, BridgeOptions opts)
    : store_(store), apply_(std::move(apply)), tell_(std::move(tell)), opts_(opts) {}

void OutsideBridge::set_fault_for_test(BridgeFault fault) {
    std::lock_guard<std::mutex> lock(mu_);
    fault_ = fault;
}

std::uint64_t OutsideBridge::retry_after(std::uint64_t failed_attempts, const BridgeOptions& opts) {
    std::uint64_t wait = std::min(opts.first_retry_ms, opts.retry_cap_ms);
    // Doubles once per failure after the first, and stops at the cap (so never overflows, and never loops long).
    for (std::uint64_t i = 1; i < failed_attempts && wait != 0 && wait < opts.retry_cap_ms; ++i) {
        wait = wait > opts.retry_cap_ms / 2 ? opts.retry_cap_ms : wait * 2;
    }
    return wait;
}

std::string OutsideBridge::inbound_key(std::string_view inbox, std::string_view outside_id) {
    std::string k(inbox);
    k += '#';
    k.append(outside_id.data(), outside_id.size());
    return k;
}

std::string OutsideBridge::unknown_subject(const OutboundMail& mail) {
    return "Not confirmed: your message to " + mail.endpoint;
}

std::string OutsideBridge::unknown_body(const OutboundMail& mail, std::string_view how) {
    // v1's answer to a send that did not finish (src/server/bus_relay.cpp BusRelay::outcome), word for word.
    return "Not confirmed: nova-bus send did not finish (" + std::string(how.empty() ? kCutHow : how) +
           "), so the message may or may not have reached " + mail.endpoint + ". Ask " + mail.endpoint +
           " before sending it again.\nIts subject: " + mail.subject;
}

std::string OutsideBridge::not_sent_subject(const OutboundMail& mail) {
    return "Not sent: your message to " + mail.endpoint;
}

std::string OutsideBridge::not_sent_body(const OutboundMail& mail, std::string_view cause) {
    // v1's answer to a send nova-bus refused (src/server/bus_relay.cpp BusRelay::outcome), word for word.
    return "Not sent to " + mail.endpoint + ": " + std::string(cause) + ". Send it again once that is put right." +
           "\nIts subject: " + mail.subject;
}

Status OutsideBridge::load(BridgeState& out) const {
    StoredState raw;
    if (const Status ls = store_.load(raw); !ls.ok) return ls;
    if (raw.encoded_bytes.empty()) {
        out = BridgeState{};
        return Status::Ok();
    }
    return decode_bridge_state(raw.encoded_bytes, out);
}

Status OutsideBridge::mutate(std::uint64_t now_ms, const std::function<Status(BridgeState&, bool&)>& fn) {
    for (int attempt = 0; attempt < kMaxCasRetries; ++attempt) {
        StoredState raw;
        if (const Status ls = store_.load(raw); !ls.ok) return ls;
        BridgeState st;
        if (!raw.encoded_bytes.empty()) {
            if (const Status ds = decode_bridge_state(raw.encoded_bytes, st); !ds.ok) return ds;
        }
        bool changed = false;
        if (const Status fs = fn(st, changed); !fs.ok) return fs;
        // Settled keys past their time are forgotten (the record is rewritten whole on every change).
        for (auto it = st.entries.begin(); it != st.entries.end();) {
            const OutboxEntry& e = it->second;
            if (settled(e) && now_ms > e.settled_at_ms && now_ms - e.settled_at_ms > opts_.settled_kept_ms) {
                it = st.entries.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        if (!changed) return Status::Ok();
        StoredState next;
        next.version = raw.version;
        next.encoded_bytes = encode_bridge_state(st);
        const Status cs = store_.commit(raw.version, next);
        if (cs.ok) return Status::Ok();
        if (cs.code != "cas_conflict") return cs;
    }
    return Status::Refused("cas_exhausted", "bridge store commit conflicted across retries", "retry operation");
}

Status OutsideBridge::enqueue(const OutboundMail& mail, std::uint64_t now_ms, bool* duplicate) {
    if (duplicate != nullptr) *duplicate = false;
    if (mail.key.empty()) {
        return Status::Refused("missing_key", "an outbound bridge message needs a key", "pass the bus message id");
    }
    if (mail.endpoint.empty()) {
        return Status::Refused("missing_endpoint", "an outbound bridge message needs an outside name",
                               "address an outside name");
    }
    std::lock_guard<std::mutex> lock(mu_);
    bool dup = false;
    const Status st = mutate(now_ms, [&](BridgeState& s, bool& changed) {
        if (s.entries.count(mail.key) != 0) {
            dup = true;
            return Status::Ok();
        }
        OutboxEntry e;
        e.mail = mail;
        e.accepted_at_ms = now_ms;
        e.next_attempt_ms = now_ms;
        s.entries.emplace(mail.key, std::move(e));
        changed = true;
        return Status::Ok();
    });
    if (st.ok && duplicate != nullptr) *duplicate = dup;
    return st;
}

std::vector<OutboundMail> OutsideBridge::take_due(std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<OutboundMail> due;
    const Status st = mutate(now_ms, [&](BridgeState& s, bool& changed) {
        due.clear();
        for (auto& kv : s.entries) {
            OutboxEntry& e = kv.second;
            if (e.stage != OutboxStage::Pending || e.next_attempt_ms > now_ms || in_flight_.count(kv.first) != 0) {
                continue;
            }
            if (fault_ == BridgeFault::RecordBeforeRelay) {
                // The reversed witness: the key recorded relayed before the transport has said anything.
                e.stage = OutboxStage::Relayed;
                e.settled_at_ms = now_ms;
            } else {
                // Marked sending in the store before the transport is handed it (v1 notes a nonce before its send).
                e.stage = OutboxStage::Sending;
            }
            due.push_back(e.mail);
            changed = true;
        }
        return Status::Ok();
    });
    if (!st.ok) return {};
    for (const auto& m : due) in_flight_.insert(m.key);
    return due;
}

Status OutsideBridge::finish(const std::string& key, RelayOutcome outcome, std::uint64_t now_ms, std::string how) {
    std::lock_guard<std::mutex> lock(mu_);
    if (in_flight_.erase(key) == 0) {
        return Status::Refused("not_in_flight", "no attempt of this bridge relays '" + key + "'",
                               "an answer for an attempt this image did not start is not taken");
    }
    return mutate(now_ms, [&](BridgeState& s, bool& changed) {
        const auto p = s.entries.find(key);
        if (p == s.entries.end() || p->second.stage != OutboxStage::Sending) return Status::Ok();
        OutboxEntry& e = p->second;
        switch (outcome) {
            case RelayOutcome::Relayed:
                // Only now, after the transport took it, is the key recorded as relayed.
                e.stage = OutboxStage::Relayed;
                e.settled_at_ms = now_ms;
                e.detail = how;
                drop_text(e);
                break;
            case RelayOutcome::Refused:
                if (fault_ == BridgeFault::RefusedRequeued) {
                    // The reversed witness: a refused message made pending, and so sent again.
                    e.stage = OutboxStage::Pending;
                    e.next_attempt_ms = now_ms + retry_after(1, opts_);
                    break;
                }
                // Refused for good: never tried again, and its sender is told why (tell).
                e.stage = OutboxStage::NotSent;
                e.settled_at_ms = now_ms;
                e.told = false;
                e.detail = how.empty() ? std::string("nova-bus refused it") : how;
                break;
            case RelayOutcome::NotSent:
                // Nothing was appended: it is sent again, after the backoff.
                e.stage = OutboxStage::Pending;
                ++e.failed_attempts;
                e.next_attempt_ms = now_ms + retry_after(e.failed_attempts, opts_);
                e.detail = how;
                break;
            case RelayOutcome::Unknown:
                if (fault_ == BridgeFault::ResendUnknown) {
                    // The reversed witness: a message that may have been appended is sent again.
                    e.stage = OutboxStage::Pending;
                    e.next_attempt_ms = now_ms + retry_after(1, opts_);
                    break;
                }
                // It may or may not have been appended: never sent again, and its sender is told (tell).
                e.stage = OutboxStage::Unknown;
                e.settled_at_ms = now_ms;
                e.told = false;
                e.detail = how.empty() ? std::string(kCutHow) : how;
                break;
        }
        changed = true;
        return Status::Ok();
    });
}

Status OutsideBridge::recover(std::uint64_t now_ms, RecoverCause cause) {
    std::lock_guard<std::mutex> lock(mu_);
    return mutate(now_ms, [&](BridgeState& s, bool& changed) {
        for (auto& kv : s.entries) {
            OutboxEntry& e = kv.second;
            // A message an attempt of this image still runs is that attempt's (the RecoverInFlight witness takes it).
            if (e.stage != OutboxStage::Sending ||
                (fault_ != BridgeFault::RecoverInFlight && in_flight_.count(kv.first) != 0)) {
                continue;
            }
            if (fault_ == BridgeFault::ResendUnknown) {
                e.stage = OutboxStage::Pending;
                e.next_attempt_ms = now_ms;
            } else {
                e.stage = OutboxStage::Unknown;
                e.settled_at_ms = now_ms;
                e.told = false;
                e.detail = std::string(cause == RecoverCause::Restart ? kStoppedHow : kNotSavedHow);
            }
            changed = true;
        }
        return Status::Ok();
    });
}

std::size_t OutsideBridge::tell(std::uint64_t now_ms) {
    std::vector<OutboxEntry> untold;
    {
        std::lock_guard<std::mutex> lock(mu_);
        BridgeState st;
        if (!tell_ || !load(st).ok) return 0;
        for (const auto& kv : st.entries) {
            if (to_tell(kv.second)) untold.push_back(kv.second);
        }
    }
    std::size_t told = 0;
    for (const auto& e : untold) {
        // Told first, then marked: a crash between the two tells it again, never not at all. A sender the bus no
        // longer has is marked told: there is no one to tell, and the key must still age out.
        const bool unknown = e.stage == OutboxStage::Unknown;
        const Status ts = tell_(e.mail.from_ai, unknown ? unknown_subject(e.mail) : not_sent_subject(e.mail),
                                unknown ? unknown_body(e.mail, e.detail) : not_sent_body(e.mail, e.detail));
        if (!ts.ok && ts.code != "unknown_ai") continue;
        std::lock_guard<std::mutex> lock(mu_);
        const Status ms = mutate(now_ms, [&](BridgeState& s, bool& changed) {
            const auto p = s.entries.find(e.mail.key);
            if (p == s.entries.end() || !to_tell(p->second)) return Status::Ok();
            p->second.told = true;
            drop_text(p->second);
            changed = true;
            return Status::Ok();
        });
        if (ms.ok) ++told;
    }
    return told;
}

bool OutsideBridge::next_due(std::uint64_t& at_ms) const {
    std::lock_guard<std::mutex> lock(mu_);
    BridgeState st;
    if (!load(st).ok) return false;
    bool any = false;
    for (const auto& kv : st.entries) {
        if (kv.second.stage != OutboxStage::Pending) continue;
        if (!any || kv.second.next_attempt_ms < at_ms) at_ms = kv.second.next_attempt_ms;
        any = true;
    }
    return any;
}

bool OutsideBridge::in_flight(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mu_);
    return in_flight_.count(key) != 0;
}

InboundResult OutsideBridge::receive(const InboundMail& mail) {
    InboundResult res;
    if (mail.outside_id.empty()) {
        res.kind = InboundResult::Kind::Refused;
        res.status = Status::Refused("missing_outside_id", "inbound bridge message has no outside id",
                                     "the outside bus names every message it delivers");
        return res;
    }
    std::string key;
    {
        std::lock_guard<std::mutex> lock(mu_);
        switch (fault_) {
            case BridgeFault::KeyWithoutInbox: key = mail.outside_id; break;
            case BridgeFault::NoDedupe: {
                // Unique per delivery across images too (a crash makes a new bridge), so a redelivery is never
                // a duplicate.
                static std::atomic<std::uint64_t> deliveries{0};
                key = inbound_key(mail.inbox, mail.outside_id) + "#" + std::to_string(++deliveries);
                break;
            }
            case BridgeFault::None:
            case BridgeFault::RecordBeforeRelay:
            case BridgeFault::ResendUnknown:
            case BridgeFault::RecoverInFlight:
            case BridgeFault::RefusedRequeued: key = inbound_key(mail.inbox, mail.outside_id); break;
        }
    }
    if (!apply_) {
        res.status = Status::Refused("no_bus", "no bus to apply inbound bridge mail to", "wire the bridge to the bus");
        return res;
    }
    const SendReceipt rc =
        apply_(BridgeReceiveRequest{mail.inbox, key, mail.from, mail.subject, mail.body, mail.reply_to});
    if (rc.status.ok) {
        // receive_bridge answers a key it has already recorded with Ok and no message id.
        res.kind = rc.message_id.empty() ? InboundResult::Kind::Duplicate : InboundResult::Kind::Applied;
        res.message_id = rc.message_id;
        return res;
    }
    res.status = rc.status;
    if (rc.status.code == "duplicate_upstream") {
        res.kind = InboundResult::Kind::Duplicate;
    } else if (store_failure(rc.status.code)) {
        res.kind = InboundResult::Kind::Retry;
    } else {
        res.kind = InboundResult::Kind::Refused;
    }
    return res;
}

}  // namespace nexus::app::bus
