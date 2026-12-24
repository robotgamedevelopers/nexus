#include "bridge.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace nexus::app::bus {

namespace {

constexpr std::string_view kMagic = "NXOUTBOX1";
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

std::string encode_outbox_entry(const OutboxEntry& e) {
    std::string out(kMagic);
    put_str(out, e.mail.key);
    put_str(out, e.mail.endpoint);
    put_str(out, e.mail.from_ai);
    put_str(out, e.mail.subject);
    put_str(out, e.mail.body);
    put_str(out, e.mail.reply_to);
    put_str(out, e.detail);
    put_u64(out, static_cast<std::uint64_t>(e.stage));
    put_u64(out, e.accepted_at_ms);
    put_u64(out, e.next_attempt_ms);
    put_u64(out, e.settled_at_ms);
    put_u64(out, e.order);
    put_u64(out, e.told ? 1u : 0u);
    return out;
}

Status decode_outbox_entry(std::string_view bytes, OutboxEntry& out) {
    out = OutboxEntry{};
    const auto bad = [](const std::string& why) {
        return Status::Refused("corrupt_store", "outbox record unreadable: " + why, "restore the store from backup");
    };
    Reader r(bytes);
    if (!r.literal(kMagic)) return bad("not an outbox record");
    OutboxEntry e;
    std::uint64_t stage = 0, told = 0;
    if (!r.str(e.mail.key) || !r.str(e.mail.endpoint) || !r.str(e.mail.from_ai) || !r.str(e.mail.subject) ||
        !r.str(e.mail.body) || !r.str(e.mail.reply_to) || !r.str(e.detail) || !r.u64(stage) ||
        !r.u64(e.accepted_at_ms) || !r.u64(e.next_attempt_ms) || !r.u64(e.settled_at_ms) || !r.u64(e.order) ||
        !r.u64(told)) {
        return bad("truncated");
    }
    if (!r.done()) return bad("trailing bytes");
    if (e.mail.key.empty()) return bad("no key");
    if (stage > static_cast<std::uint64_t>(OutboxStage::NotSent)) return bad("unknown stage");
    if (told > 1) return bad("told is not a flag");
    e.stage = static_cast<OutboxStage>(stage);
    e.told = told == 1;
    out = std::move(e);
    return Status::Ok();
}

bool never_deliverable(std::string_view code) {
    for (const std::string_view final : {"bad_bridge_stream", "missing_upstream_id", "missing_outside_id", "bad_sender",
                                         "retired_address", "bad_utf8", "bad_subject", "body_too_long",
                                         "secret_detected"}) {
        if (code == final) return true;
    }
    return false;
}

OutsideBridge::OutsideBridge(OutboxStore& store, Apply apply, Tell tell, BridgeOptions opts)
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
    out = BridgeState{};
    std::vector<std::string> keys;
    if (const Status ks = store_.keys(keys); !ks.ok) return ks;
    for (const std::string& key : keys) {
        std::string bytes;
        bool found = false;
        if (const Status gs = store_.get(key, bytes, found); !gs.ok) return gs;
        OutboxEntry e;
        if (const Status ds = decode_outbox_entry(bytes, e); !ds.ok) return ds;
        out.entries.emplace(key, std::move(e));
    }
    return Status::Ok();
}

void OutsideBridge::open_locked() {
    if (opened_) return;
    std::vector<std::string> keys;
    if (!store_.keys(keys).ok) return;  // asked again at the next call
    opened_ = true;
    for (const std::string& key : keys) {
        OutboxEntry e;
        if (!read_locked(key, e).ok) {
            ++unreadable_;  // left as it is: it holds up no other
            continue;
        }
        place_locked(key, e);
        if (e.order >= next_order_) next_order_ = e.order + 1;
    }
}

Status OutsideBridge::read_locked(const std::string& key, OutboxEntry& out) const {
    std::string bytes;
    bool found = false;
    if (const Status gs = store_.get(key, bytes, found); !gs.ok) return gs;
    if (!found) return Status::Refused("corrupt_store", "outbox record missing: " + key, "restore the store");
    return decode_outbox_entry(bytes, out);
}

void OutsideBridge::unplace_locked(const std::string& key) {
    const auto p = places_.find(key);
    if (p == places_.end()) return;
    if (const auto line = pending_.find(p->second.from_ai); line != pending_.end()) {
        line->second.erase(p->second.order);
        if (line->second.empty()) pending_.erase(line);
    }
    sending_.erase(key);
    untold_.erase(key);
    places_.erase(p);
}

void OutsideBridge::place_locked(const std::string& key, const OutboxEntry& e) {
    unplace_locked(key);
    places_[key] = Place{e.mail.from_ai, e.stage, e.next_attempt_ms, e.order, e.told};
    if (e.stage == OutboxStage::Pending) pending_[e.mail.from_ai][e.order] = key;
    if (e.stage == OutboxStage::Sending) sending_.insert(key);
    if (to_tell(e)) untold_.insert(key);
    if (settled(e)) settled_.insert({e.settled_at_ms, key});
}

Status OutsideBridge::write_locked(const std::string& key, const OutboxEntry& e) {
    if (const Status ps = store_.put(key, encode_outbox_entry(e)); !ps.ok) return ps;
    place_locked(key, e);
    return Status::Ok();
}

void OutsideBridge::settle(OutboxEntry& e, OutboxStage stage, std::uint64_t now_ms, std::string detail) {
    e.stage = stage;
    e.settled_at_ms = now_ms;
    e.told = false;
    e.detail = std::move(detail);
}

void OutsideBridge::forget_old_locked(std::uint64_t now_ms) {
    std::vector<std::string> old;
    auto it = settled_.begin();
    for (; it != settled_.end() && now_ms > it->first && now_ms - it->first > opts_.settled_kept_ms; ++it) {
        old.push_back(it->second);
    }
    if (old.empty() || !store_.erase(old).ok) return;
    settled_.erase(settled_.begin(), it);
    for (const std::string& key : old) unplace_locked(key);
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
    open_locked();
    if (!opened_) return Status::Refused("store_io", "the outbox could not be read", "try again");
    forget_old_locked(now_ms);
    if (places_.count(mail.key) != 0) {
        if (duplicate != nullptr) *duplicate = true;
        return Status::Ok();
    }
    OutboxEntry e;
    e.mail = mail;
    e.accepted_at_ms = now_ms;
    e.next_attempt_ms = now_ms;
    e.order = next_order_;
    if (const Status ws = write_locked(mail.key, e); !ws.ok) return ws;
    ++next_order_;
    return Status::Ok();
}

std::vector<OutboundMail> OutsideBridge::take_due(std::uint64_t now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    open_locked();
    std::set<std::string> busy;
    for (const std::string& key : in_flight_) {
        if (const auto p = places_.find(key); p != places_.end()) busy.insert(p->second.from_ai);
    }
    std::vector<std::string> keys;
    for (const auto& [ai, line] : pending_) {
        if (fault_ != BridgeFault::AllAtOnce && busy.count(ai) != 0) continue;
        for (const auto& [order, key] : line) {
            (void)order;
            if (places_.at(key).next_attempt_ms <= now_ms) keys.push_back(key);
            if (fault_ != BridgeFault::AllAtOnce) break;  // its oldest alone
        }
    }
    std::vector<OutboundMail> due;
    for (const std::string& key : keys) {
        OutboxEntry e;
        if (!read_locked(key, e).ok) continue;
        if (fault_ == BridgeFault::RecordBeforeRelay) {
            // The reversed witness: the key recorded relayed before the transport has said anything.
            e.stage = OutboxStage::Relayed;
            e.settled_at_ms = now_ms;
        } else {
            // Marked sending in the store before the transport is handed it (v1 notes a nonce before its send).
            e.stage = OutboxStage::Sending;
        }
        if (!write_locked(key, e).ok) continue;
        in_flight_.insert(key);
        due.push_back(std::move(e.mail));
    }
    return due;
}

Status OutsideBridge::finish(const std::string& key, RelayOutcome outcome, std::uint64_t now_ms, std::string how) {
    std::lock_guard<std::mutex> lock(mu_);
    if (in_flight_.erase(key) == 0) {
        return Status::Refused("not_in_flight", "no attempt of this bridge relays '" + key + "'",
                               "an answer for an attempt this image did not start is not taken");
    }
    const auto place = places_.find(key);
    if (place == places_.end() || place->second.stage != OutboxStage::Sending) return Status::Ok();
    OutboxEntry e;
    if (const Status rs = read_locked(key, e); !rs.ok) return rs;
    const auto again = [&] {
        // A reversed witness: a message that was not sent, or may have been, made pending, and so sent again.
        e.stage = OutboxStage::Pending;
        e.next_attempt_ms = now_ms;
    };
    switch (outcome) {
        case RelayOutcome::Relayed:
            // Only now, after the transport took it, is the key recorded as relayed.
            settle(e, OutboxStage::Relayed, now_ms, std::move(how));
            drop_text(e);
            break;
        case RelayOutcome::Refused:
        case RelayOutcome::NotStarted:
            if (fault_ == BridgeFault::RefusedRequeued) {
                again();
                break;
            }
            // Not sent, by nova-bus's refusal or because the send could not start: never tried again (v1 never
            // retries a send), and its sender is told why (tell).
            settle(e, OutboxStage::NotSent, now_ms,
                   outcome == RelayOutcome::NotStarted ? std::string(kNotStartedWords) : refused_words(std::move(how)));
            break;
        case RelayOutcome::Unknown:
            if (fault_ == BridgeFault::ResendUnknown) {
                again();
                break;
            }
            // It may or may not have been appended: never sent again, and its sender is told (tell).
            settle(e, OutboxStage::Unknown, now_ms, how.empty() ? std::string(kCutHow) : std::move(how));
            break;
    }
    return write_locked(key, e);
}

Status OutsideBridge::recover(std::uint64_t now_ms, RecoverCause cause) {
    std::lock_guard<std::mutex> lock(mu_);
    open_locked();
    if (!opened_) return Status::Refused("store_io", "the outbox could not be read", "try again");
    Status first = Status::Ok();
    const std::vector<std::string> keys(sending_.begin(), sending_.end());
    for (const std::string& key : keys) {
        // A message an attempt of this image still runs is that attempt's (the RecoverInFlight witness takes it).
        if (fault_ != BridgeFault::RecoverInFlight && in_flight_.count(key) != 0) continue;
        OutboxEntry e;
        Status st = read_locked(key, e);
        if (st.ok) {
            if (fault_ == BridgeFault::ResendUnknown) {
                e.stage = OutboxStage::Pending;
                e.next_attempt_ms = now_ms;
            } else {
                settle(e, OutboxStage::Unknown, now_ms,
                       std::string(cause == RecoverCause::Restart ? kStoppedHow : kNotSavedHow));
            }
            st = write_locked(key, e);
        }
        if (!st.ok && first.ok) first = st;  // the others are settled all the same
    }
    return first;
}

std::size_t OutsideBridge::unreadable() const {
    std::lock_guard<std::mutex> lock(mu_);
    return unreadable_;
}

std::size_t OutsideBridge::tell(std::uint64_t now_ms) {
    std::vector<std::string> keys;
    {
        std::lock_guard<std::mutex> lock(mu_);
        open_locked();
        if (!tell_) return 0;
        keys.assign(untold_.begin(), untold_.end());
    }
    std::size_t told = 0;
    for (const std::string& key : keys) {
        OutboxEntry e;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!read_locked(key, e).ok || !to_tell(e)) continue;
        }
        // Told first, then marked: a crash between the two tells it again, never not at all. A sender the bus no
        // longer has is marked told: there is no one to tell, and the key must still age out.
        const bool unknown = e.stage == OutboxStage::Unknown;
        const Status ts = tell_(e.mail.from_ai, unknown ? unknown_subject(e.mail) : not_sent_subject(e.mail),
                                unknown ? unknown_body(e.mail, e.detail) : not_sent_body(e.mail, e.detail));
        if (!ts.ok && ts.code != "unknown_ai") continue;
        std::lock_guard<std::mutex> lock(mu_);
        e.told = true;
        drop_text(e);
        if (write_locked(key, e).ok) ++told;
    }
    std::lock_guard<std::mutex> lock(mu_);
    forget_old_locked(now_ms);
    return told;
}

bool OutsideBridge::next_due(std::uint64_t& at_ms) const {
    std::lock_guard<std::mutex> lock(mu_);
    bool any = false;
    for (const auto& line : pending_) {
        for (const auto& waiting : line.second) {
            const std::uint64_t at = places_.at(waiting.second).next_attempt_ms;
            if (!any || at < at_ms) at_ms = at;
            any = true;
        }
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
            case BridgeFault::RefusedRequeued:
            case BridgeFault::AllAtOnce: key = inbound_key(mail.inbox, mail.outside_id); break;
        }
    }
    if (!apply_) {
        res.status = Status::Refused("no_bus", "no bus to apply inbound bridge mail to", "wire the bridge to the bus");
        return res;
    }
    const SendReceipt rc =
        apply_(BridgeReceiveRequest{mail.inbox, key, mail.from, mail.subject, mail.body, mail.reply_to, mail.file,
                                    mail.file_bytes});
    if (rc.status.ok) {
        // receive_bridge answers a key it has already recorded with Ok and no message id.
        res.kind = rc.message_id.empty() ? InboundResult::Kind::Duplicate : InboundResult::Kind::Applied;
        res.message_id = rc.message_id;
        return res;
    }
    res.status = rc.status;
    if (rc.status.code == "duplicate_upstream") {
        res.kind = InboundResult::Kind::Duplicate;
    } else {
        res.kind = never_deliverable(rc.status.code) ? InboundResult::Kind::Refused : InboundResult::Kind::Retry;
    }
    return res;
}

}  // namespace nexus::app::bus
