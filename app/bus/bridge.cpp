#include "bridge.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace nexus::app::bus {

namespace {

constexpr int kMaxCasRetries = 16;
constexpr std::string_view kMagicV3 = "NXBRIDGE3";
constexpr std::string_view kMagicV4 = "NXBRIDGE4";
// How an attempt ended unknown, when its transport did not say (v1's words for each, src/server/bus_relay.cpp).
constexpr std::string_view kCutHow = "it was cut before its answer";
constexpr std::string_view kStoppedHow = "the server stopped while it ran";
constexpr std::string_view kNotSavedHow = "it ended, but the server could not save its answer";
// What follows "Not sent to <name>: " when the send could not be started (v1 src/server/bus_relay.cpp BusRelay::ask).
constexpr std::string_view kNotStartedWords = "the server could not start the send. Send it again shortly.";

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

// What follows "Not sent to <name>: " for a refused send (v1 src/server/bus_relay.cpp BusRelay::outcome). A cause that
// is a whole sentence already (v1's words for a bad name) gets no second full stop.
std::string refused_words(std::string cause) {
    if (cause.empty()) cause = "nova-bus refused it";
    if (cause.back() != '.') cause += '.';
    return cause + " Send it again once that is put right.";
}

// A settled entry keeps its key, not its text.
void drop_text(OutboxEntry& e) {
    e.mail.subject.clear();
    e.mail.body.clear();
    e.mail.reply_to.clear();
}

}  // namespace

std::string encode_bridge_state(const BridgeState& st) {
    const bool v4 = !st.sprint_claims.empty();
    std::string out(v4 ? kMagicV4 : kMagicV3);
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
        put_u64(out, e.next_attempt_ms);
        put_u64(out, e.settled_at_ms);
        put_u64(out, e.told ? 1u : 0u);
        put_str(out, e.detail);
    }
    if (v4) {
        put_u64(out, static_cast<std::uint64_t>(st.sprint_claims.size()));
        for (const auto& kv : st.sprint_claims) {
            const SprintClaimIntent& c = kv.second;
            put_str(out, c.key);
            put_str(out, c.inbox);
            put_str(out, c.outside_id);
            put_str(out, c.reply_to);
            put_str(out, c.subject);
            put_str(out, c.raw_body);
            put_u64(out, static_cast<std::uint64_t>(c.card_ids.size()));
            for (const auto& id : c.card_ids) put_str(out, id);
            put_u64(out, static_cast<std::uint64_t>(c.stage));
            put_str(out, c.taken_body);
            put_str(out, c.outside_note);
            put_u64(out, c.started_at_ms);
        }
    }
    return out;
}

Status decode_bridge_state(std::string_view bytes, BridgeState& out) {
    out = BridgeState{};
    auto bad = [](const std::string& why) {
        return Status::Refused("corrupt_store", "bridge record unreadable: " + why, "restore the store from backup");
    };
    Reader r(bytes);
    bool v4 = false;
    if (r.literal(kMagicV4)) {
        v4 = true;
    } else if (!r.literal(kMagicV3)) {
        return bad("not a bridge record");
    }
    std::uint64_t n = 0;
    if (!r.u64(n) || n > bytes.size() / 8) return bad("truncated entry count");
    for (std::uint64_t i = 0; i < n; ++i) {
        OutboxEntry e;
        std::uint64_t stage = 0, told = 0;
        if (!r.str(e.mail.key) || !r.str(e.mail.endpoint) || !r.str(e.mail.from_ai) || !r.str(e.mail.subject) ||
            !r.str(e.mail.body) || !r.str(e.mail.reply_to) || !r.u64(stage) || !r.u64(e.accepted_at_ms) ||
            !r.u64(e.next_attempt_ms) || !r.u64(e.settled_at_ms) || !r.u64(told) ||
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
    if (v4) {
        std::uint64_t cn = 0;
        if (!r.u64(cn) || cn > bytes.size() / 8) return bad("truncated sprint claim count");
        for (std::uint64_t i = 0; i < cn; ++i) {
            SprintClaimIntent c;
            std::uint64_t cards_n = 0, stage = 0;
            if (!r.str(c.key) || !r.str(c.inbox) || !r.str(c.outside_id) || !r.str(c.reply_to) ||
                !r.str(c.subject) || !r.str(c.raw_body) || !r.u64(cards_n) || cards_n > bytes.size() / 8) {
                return bad("truncated sprint claim");
            }
            c.card_ids.reserve(static_cast<std::size_t>(cards_n));
            for (std::uint64_t j = 0; j < cards_n; ++j) {
                std::string card;
                if (!r.str(card)) return bad("truncated sprint claim card");
                c.card_ids.push_back(std::move(card));
            }
            if (!r.u64(stage) || !r.str(c.taken_body) || !r.str(c.outside_note) || !r.u64(c.started_at_ms)) {
                return bad("truncated sprint claim tail");
            }
            if (c.key.empty() || c.inbox.empty() || c.outside_id.empty()) return bad("sprint claim without a key");
            if (stage > static_cast<std::uint64_t>(SprintClaimStage::Claimed)) return bad("unknown sprint claim stage");
            c.stage = static_cast<SprintClaimStage>(stage);
            std::string key = c.key;
            if (!out.sprint_claims.emplace(std::move(key), std::move(c)).second) return bad("sprint claim key twice");
        }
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

std::string OutsideBridge::not_sent_body(const OutboundMail& mail, std::string_view words) {
    return "Not sent to " + mail.endpoint + ": " + std::string(words) + "\nIts subject: " + mail.subject;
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

std::optional<OutboundMail> OutsideBridge::take_one(const std::string& key, std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    std::optional<OutboundMail> taken;
    const Status st = mutate(now_ms, [&](BridgeState& s, bool& changed) {
        taken.reset();
        const auto it = s.entries.find(key);
        if (it == s.entries.end() || it->second.stage != OutboxStage::Pending ||
            it->second.next_attempt_ms > now_ms || in_flight_.count(key) != 0) {
            return Status::Ok();
        }
        OutboxEntry& e = it->second;
        if (fault_ == BridgeFault::RecordBeforeRelay) {
            e.stage = OutboxStage::Relayed;
            e.settled_at_ms = now_ms;
        } else {
            e.stage = OutboxStage::Sending;
        }
        taken = e.mail;
        changed = true;
        return Status::Ok();
    });
    if (!st.ok || !taken.has_value()) return std::nullopt;
    in_flight_.insert(taken->key);
    return taken;
}

Status OutsideBridge::finish(const std::string& key, RelayOutcome outcome, std::uint64_t now_ms, std::string how,
                             bool already_told) {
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
            case RelayOutcome::NotStarted:
                if (fault_ == BridgeFault::RefusedRequeued) {
                    // The reversed witness: a message that was not sent made pending, and so sent again.
                    e.stage = OutboxStage::Pending;
                    e.next_attempt_ms = now_ms;
                    break;
                }
                // Not sent, by nova-bus's refusal or because the send could not start: never tried again (v1 never
                // retries a send), and its sender is told why (tell).
                e.stage = OutboxStage::NotSent;
                e.settled_at_ms = now_ms;
                e.told = already_told;
                e.detail = outcome == RelayOutcome::NotStarted ? std::string(kNotStartedWords) : refused_words(how);
                if (already_told) drop_text(e);
                break;
            case RelayOutcome::Unknown:
                if (fault_ == BridgeFault::ResendUnknown) {
                    // The reversed witness: a message that may have been appended is sent again.
                    e.stage = OutboxStage::Pending;
                    e.next_attempt_ms = now_ms;
                    break;
                }
                // It may or may not have been appended: never sent again, and its sender is told (tell).
                e.stage = OutboxStage::Unknown;
                e.settled_at_ms = now_ms;
                e.told = already_told;
                e.detail = how.empty() ? std::string(kCutHow) : how;
                if (already_told) drop_text(e);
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

std::string OutsideBridge::dedupe_key_locked(std::string_view inbox, std::string_view outside_id) const {
    switch (fault_) {
        case BridgeFault::KeyWithoutInbox: return std::string(outside_id);
        case BridgeFault::NoDedupe: {
            // Unique per delivery across images too (a crash makes a new bridge), so a redelivery is never
            // a duplicate.
            static std::atomic<std::uint64_t> deliveries{0};
            return inbound_key(inbox, outside_id) + "#" + std::to_string(++deliveries);
        }
        case BridgeFault::None:
        case BridgeFault::RecordBeforeRelay:
        case BridgeFault::ResendUnknown:
        case BridgeFault::RecoverInFlight:
        case BridgeFault::RefusedRequeued:
        case BridgeFault::NoSprintClaimIntent: return inbound_key(inbox, outside_id);
    }
    return inbound_key(inbox, outside_id);
}

namespace {

InboundResult classify_apply_receipt(const SendReceipt& rc) {
    InboundResult res;
    if (rc.status.ok) {
        // receive_bridge answers a key it has already recorded with Ok and no message id.
        res.kind = rc.message_id.empty() ? InboundResult::Kind::Duplicate : InboundResult::Kind::Applied;
        res.message_id = rc.message_id;
        return res;
    }
    res.status = rc.status;
    if (rc.status.code == "duplicate_upstream") {
        res.kind = InboundResult::Kind::Duplicate;
    } else if (store_failure(rc.status.code) || rc.status.code == "outside_retry") {
        res.kind = InboundResult::Kind::Retry;
    } else {
        res.kind = InboundResult::Kind::Refused;
    }
    return res;
}

}  // namespace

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
        key = dedupe_key_locked(mail.inbox, mail.outside_id);
    }
    if (!apply_) {
        res.status = Status::Refused("no_bus", "no bus to apply inbound bridge mail to", "wire the bridge to the bus");
        return res;
    }
    const SendReceipt rc = apply_(
        BridgeReceiveRequest{mail.inbox, key, mail.from, mail.subject, mail.body, mail.reply_to, mail.outside_id, {}});
    return classify_apply_receipt(rc);
}

Status OutsideBridge::begin_sprint_claim(std::string_view inbox,
                                         std::string_view outside_id,
                                         std::string reply_to,
                                         std::string subject,
                                         std::string raw_body,
                                         std::vector<std::string> card_ids,
                                         std::uint64_t now_ms) {
    if (inbox.empty()) {
        return Status::Refused("missing_inbox", "a sprint claim needs an inbox stream", "pass the target AI stream");
    }
    if (outside_id.empty()) {
        return Status::Refused("missing_outside_id", "a sprint claim needs an outside id",
                               "the outside bus names every message it delivers");
    }
    const std::string key = inbound_key(inbox, outside_id);
    SprintClaimIntent intent;
    intent.key = key;
    intent.inbox = std::string(inbox);
    intent.outside_id = std::string(outside_id);
    intent.reply_to = std::move(reply_to);
    intent.subject = std::move(subject);
    intent.raw_body = std::move(raw_body);
    intent.card_ids = std::move(card_ids);
    intent.stage = SprintClaimStage::Claiming;
    intent.started_at_ms = now_ms;

    std::lock_guard<std::mutex> lock(mu_);
    if (fault_ == BridgeFault::NoSprintClaimIntent) {
        claiming_deals_.insert(key);
        transient_claims_[key] = std::move(intent);
        return Status::Ok();
    }
    const Status st = mutate(now_ms, [&](BridgeState& s, bool& changed) {
        if (s.sprint_claims.count(key) == 0) {
            s.sprint_claims.emplace(key, intent);
            changed = true;
        }
        return Status::Ok();
    });
    if (!st.ok) return st;
    claiming_deals_.insert(key);
    return Status::Ok();
}

Status OutsideBridge::note_sprint_claimed(std::string_view inbox,
                                          std::string_view outside_id,
                                          std::string taken_body,
                                          std::string outside_note,
                                          std::uint64_t now_ms) {
    if (inbox.empty() || outside_id.empty()) {
        return Status::Refused("missing_outside_id", "a sprint claim needs an inbox and outside id",
                               "pass the claim's inbox and outside id");
    }
    const std::string key = inbound_key(inbox, outside_id);
    std::lock_guard<std::mutex> lock(mu_);
    if (fault_ == BridgeFault::NoSprintClaimIntent) {
        const auto it = transient_claims_.find(key);
        if (it == transient_claims_.end()) {
            return Status::Refused("unknown_sprint_claim", "no sprint claim is active for " + key,
                                   "call begin_sprint_claim before note_sprint_claimed");
        }
        it->second.stage = SprintClaimStage::Claimed;
        it->second.taken_body = std::move(taken_body);
        it->second.outside_note = std::move(outside_note);
        return Status::Ok();
    }
    return mutate(now_ms, [&](BridgeState& s, bool& changed) {
        const auto it = s.sprint_claims.find(key);
        if (it == s.sprint_claims.end()) {
            return Status::Refused("unknown_sprint_claim", "no sprint claim is recorded for " + key,
                                   "call begin_sprint_claim before note_sprint_claimed");
        }
        it->second.stage = SprintClaimStage::Claimed;
        it->second.taken_body = taken_body;
        it->second.outside_note = outside_note;
        changed = true;
        return Status::Ok();
    });
}

InboundResult OutsideBridge::apply_sprint_claim(std::string_view inbox,
                                                std::string_view outside_id,
                                                std::string body_override,
                                                std::string note_override,
                                                std::uint64_t now_ms,
                                                bool require_not_claiming) {
    InboundResult res;
    if (inbox.empty() || outside_id.empty()) {
        res.kind = InboundResult::Kind::Refused;
        res.status = Status::Refused("missing_outside_id", "sprint claim has no inbox or outside id",
                                     "the outside bus names every message it delivers");
        return res;
    }
    if (!apply_) {
        res.status = Status::Refused("no_bus", "no bus to apply inbound bridge mail to", "wire the bridge to the bus");
        return res;
    }
    const std::string key = inbound_key(inbox, outside_id);
    SprintClaimIntent intent;
    std::string bus_key;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (require_not_claiming && claiming_deals_.count(key) != 0) {
            res.kind = InboundResult::Kind::Retry;
            res.status = Status::Refused("sprint_claim_in_flight", "sprint claim " + key + " is still running",
                                         "wait for the running wake to finish");
            return res;
        }
        BridgeState st;
        if (const Status ls = load(st); !ls.ok) {
            res.kind = InboundResult::Kind::Retry;
            res.status = ls;
            return res;
        }
        const auto it = st.sprint_claims.find(key);
        if (it != st.sprint_claims.end()) {
            intent = it->second;
        } else {
            const auto tit = transient_claims_.find(key);
            if (tit == transient_claims_.end()) {
                res.kind = InboundResult::Kind::Refused;
                res.status = Status::Refused("unknown_sprint_claim", "no sprint claim is recorded for " + key,
                                             "call begin_sprint_claim before committing");
                return res;
            }
            intent = tit->second;
        }
        bus_key = dedupe_key_locked(intent.inbox, intent.outside_id);
    }

    const std::string& body = !body_override.empty()
                                  ? body_override
                                  : (!intent.taken_body.empty() ? intent.taken_body : intent.raw_body);
    const std::string& note = !note_override.empty() ? note_override : intent.outside_note;
    const SendReceipt rc = apply_(BridgeReceiveRequest{
        intent.inbox, bus_key, "sprint", intent.subject, body, intent.reply_to, intent.outside_id, note});
    res = classify_apply_receipt(rc);

    std::lock_guard<std::mutex> lock(mu_);
    claiming_deals_.erase(key);
    if (res.acknowledge()) {
        transient_claims_.erase(key);
        (void)mutate(now_ms, [&](BridgeState& s, bool& changed) {
            if (s.sprint_claims.erase(key) != 0) changed = true;
            return Status::Ok();
        });
    } else if (fault_ != BridgeFault::NoSprintClaimIntent) {
        // BusEngine returned Retry (store_io or recipient momentarily off-duty/stopped/signed-out): keep the durable
        // intent (with the claimed brief saved) so the taken card is never forgotten across a crash or restart.
        (void)mutate(now_ms, [&](BridgeState& s, bool& changed) {
            const auto it = s.sprint_claims.find(key);
            if (it == s.sprint_claims.end()) return Status::Ok();
            if (it->second.stage != SprintClaimStage::Claimed || it->second.taken_body != body ||
                it->second.outside_note != note) {
                it->second.stage = SprintClaimStage::Claimed;
                it->second.taken_body = body;
                it->second.outside_note = note;
                changed = true;
            }
            return Status::Ok();
        });
    }
    return res;
}

InboundResult OutsideBridge::commit_sprint_claim(std::string_view inbox,
                                                 std::string_view outside_id,
                                                 std::string taken_body,
                                                 std::string outside_note,
                                                 std::uint64_t now_ms) {
    return apply_sprint_claim(inbox, outside_id, std::move(taken_body), std::move(outside_note), now_ms, false);
}

std::optional<SprintClaimIntent> OutsideBridge::find_sprint_claim(std::string_view inbox,
                                                                  std::string_view outside_id) const {
    if (inbox.empty() || outside_id.empty()) return std::nullopt;
    const std::string key = inbound_key(inbox, outside_id);
    std::lock_guard<std::mutex> lock(mu_);
    BridgeState st;
    if (load(st).ok) {
        const auto it = st.sprint_claims.find(key);
        if (it != st.sprint_claims.end()) return it->second;
    }
    const auto tit = transient_claims_.find(key);
    if (tit != transient_claims_.end()) return tit->second;
    return std::nullopt;
}

Status OutsideBridge::pending_sprint_claims(std::vector<SprintClaimIntent>& out) const {
    out.clear();
    std::lock_guard<std::mutex> lock(mu_);
    BridgeState st;
    if (const Status ls = load(st); !ls.ok) return ls;
    for (const auto& kv : st.sprint_claims) {
        if (claiming_deals_.count(kv.first) == 0) out.push_back(kv.second);
    }
    return Status::Ok();
}

InboundResult OutsideBridge::resolve_sprint_claim_recovered(std::string_view inbox,
                                                            std::string_view outside_id,
                                                            std::string recovered_body,
                                                            std::string outside_note,
                                                            std::uint64_t now_ms) {
    return apply_sprint_claim(inbox, outside_id, std::move(recovered_body), std::move(outside_note), now_ms, true);
}

Status OutsideBridge::resolve_sprint_claim_released(std::string_view inbox,
                                                    std::string_view outside_id,
                                                    std::uint64_t now_ms) {
    if (inbox.empty() || outside_id.empty()) {
        return Status::Refused("missing_outside_id", "a sprint claim needs an inbox and outside id",
                               "pass the claim's inbox and outside id");
    }
    const std::string key = inbound_key(inbox, outside_id);
    std::lock_guard<std::mutex> lock(mu_);
    claiming_deals_.erase(key);
    transient_claims_.erase(key);
    return mutate(now_ms, [&](BridgeState& s, bool& changed) {
        if (s.sprint_claims.erase(key) != 0) changed = true;
        return Status::Ok();
    });
}

bool OutsideBridge::claiming_sprint_deal(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mu_);
    return claiming_deals_.count(key) != 0;
}

}  // namespace nexus::app::bus
