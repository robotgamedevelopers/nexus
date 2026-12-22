#include "bridge.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace nexus::app::bus {

namespace {

constexpr int kMaxCasRetries = 16;
constexpr std::string_view kMagic = "NXBRIDGE1";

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

}  // namespace

std::string encode_bridge_state(const BridgeState& st) {
    std::string out(kMagic);
    put_u64(out, static_cast<std::uint64_t>(st.pending.size()));
    for (const auto& kv : st.pending) {
        const OutboxEntry& e = kv.second;
        put_str(out, e.mail.key);
        put_str(out, e.mail.endpoint);
        put_str(out, e.mail.from_ai);
        put_str(out, e.mail.subject);
        put_str(out, e.mail.body);
        put_str(out, e.mail.reply_to);
        put_u64(out, e.accepted_at_ms);
        put_u64(out, e.failed_attempts);
        put_u64(out, e.next_attempt_ms);
        put_str(out, e.last_outcome);
    }
    put_u64(out, static_cast<std::uint64_t>(st.relayed.size()));
    for (const auto& k : st.relayed) put_str(out, k);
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
    if (!r.u64(n)) return bad("truncated outbox count");
    for (std::uint64_t i = 0; i < n; ++i) {
        OutboxEntry e;
        if (!r.str(e.mail.key) || !r.str(e.mail.endpoint) || !r.str(e.mail.from_ai) || !r.str(e.mail.subject) ||
            !r.str(e.mail.body) || !r.str(e.mail.reply_to) || !r.u64(e.accepted_at_ms) ||
            !r.u64(e.failed_attempts) || !r.u64(e.next_attempt_ms) || !r.str(e.last_outcome)) {
            return bad("truncated outbox entry");
        }
        if (e.mail.key.empty()) return bad("outbox entry without a key");
        std::string key = e.mail.key;
        if (!out.pending.emplace(std::move(key), std::move(e)).second) return bad("outbox key twice");
    }
    if (!r.u64(n)) return bad("truncated relayed count");
    for (std::uint64_t i = 0; i < n; ++i) {
        std::string k;
        if (!r.str(k)) return bad("truncated relayed key");
        if (k.empty() || out.pending.count(k) != 0) return bad("relayed key also pending");
        if (!out.relayed.insert(std::move(k)).second) return bad("relayed key twice");
    }
    if (!r.done()) return bad("trailing bytes");
    return Status::Ok();
}

OutsideBridge::OutsideBridge(StoreBackend& store, Apply apply, BridgeOptions opts)
    : store_(store), apply_(std::move(apply)), opts_(opts) {}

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

Status OutsideBridge::load(BridgeState& out) const {
    StoredState raw;
    if (const Status ls = store_.load(raw); !ls.ok) return ls;
    if (raw.encoded_bytes.empty()) {
        out = BridgeState{};
        return Status::Ok();
    }
    return decode_bridge_state(raw.encoded_bytes, out);
}

Status OutsideBridge::mutate(const std::function<Status(BridgeState&, bool&)>& fn) {
    for (int attempt = 0; attempt < kMaxCasRetries; ++attempt) {
        StoredState raw;
        if (const Status ls = store_.load(raw); !ls.ok) return ls;
        BridgeState st;
        if (!raw.encoded_bytes.empty()) {
            if (const Status ds = decode_bridge_state(raw.encoded_bytes, st); !ds.ok) return ds;
        }
        bool changed = false;
        if (const Status fs = fn(st, changed); !fs.ok) return fs;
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
    const Status st = mutate([&](BridgeState& s, bool& changed) {
        if (s.pending.count(mail.key) != 0 || s.relayed.count(mail.key) != 0) {
            dup = true;
            return Status::Ok();
        }
        OutboxEntry e;
        e.mail = mail;
        e.accepted_at_ms = now_ms;
        e.next_attempt_ms = now_ms;
        s.pending.emplace(mail.key, std::move(e));
        changed = true;
        return Status::Ok();
    });
    if (st.ok && duplicate != nullptr) *duplicate = dup;
    return st;
}

std::vector<OutboundMail> OutsideBridge::take_due(std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<OutboundMail> due;
    BridgeState st;
    if (!load(st).ok) return due;
    std::set<std::string> busy;
    for (const auto& kv : in_flight_) busy.insert(kv.second);
    for (const auto& kv : st.pending) {
        if (busy.count(kv.first) != 0 || kv.second.next_attempt_ms > now_ms) continue;
        OutboundMail m = kv.second.mail;
        if (fault_ == BridgeFault::FreshKey) m.key += "#" + std::to_string(++fault_serial_);
        in_flight_[m.key] = kv.first;
        due.push_back(std::move(m));
    }
    if (fault_ == BridgeFault::RecordBeforeRelay && !due.empty()) {
        // The reversed witness: the key recorded as relayed before the transport has said anything.
        (void)mutate([&](BridgeState& s, bool& changed) {
            for (const auto& m : due) {
                if (s.pending.erase(m.key) != 0) {
                    s.relayed.insert(m.key);
                    changed = true;
                }
            }
            return Status::Ok();
        });
    }
    return due;
}

Status OutsideBridge::finish(const std::string& key, RelayOutcome outcome, std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = in_flight_.find(key);
    if (it == in_flight_.end()) {
        return Status::Refused("not_in_flight", "no attempt of this bridge relays '" + key + "'",
                               "the message stays pending and is tried again");
    }
    const std::string outbox_key = it->second;
    in_flight_.erase(it);
    return mutate([&](BridgeState& s, bool& changed) {
        const auto p = s.pending.find(outbox_key);
        if (p == s.pending.end()) return Status::Ok();
        switch (outcome) {
            case RelayOutcome::Relayed:
                // Only now, after the transport took it, is the key recorded as relayed.
                s.pending.erase(p);
                s.relayed.insert(outbox_key);
                break;
            case RelayOutcome::NotSent:
            case RelayOutcome::Unknown:
                ++p->second.failed_attempts;
                p->second.next_attempt_ms = now_ms + retry_after(p->second.failed_attempts, opts_);
                p->second.last_outcome = outcome == RelayOutcome::NotSent ? "not_sent" : "unknown";
                break;
        }
        changed = true;
        return Status::Ok();
    });
}

bool OutsideBridge::next_due(std::uint64_t& at_ms) const {
    std::lock_guard<std::mutex> lock(mu_);
    BridgeState st;
    if (!load(st).ok) return false;
    std::set<std::string> busy;
    for (const auto& kv : in_flight_) busy.insert(kv.second);
    bool any = false;
    for (const auto& kv : st.pending) {
        if (busy.count(kv.first) != 0) continue;
        if (!any || kv.second.next_attempt_ms < at_ms) at_ms = kv.second.next_attempt_ms;
        any = true;
    }
    return any;
}

bool OutsideBridge::in_flight(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& kv : in_flight_) {
        if (kv.second == key) return true;
    }
    return false;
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
            case BridgeFault::FreshKey: key = inbound_key(mail.inbox, mail.outside_id); break;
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
