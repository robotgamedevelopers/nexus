// The bridge bound to its model: a seeded random walk of the real OutsideBridge and BusEngine (app/bus/bridge.h,
// bus.h) on memory stores that outlive each crash, written as BusBridgeTraceData.tla for TLC to check against
// models/BusBridge.tla through models/BusBridgeTrace.tla.
//
// Out: a send to an outside name goes through BusEngine::send, whose relay hook is the bridge's enqueue; take_due
// marks them sending and starts attempts; a fake transport appends each to a fake outside bus that applies every
// append (as nova-bus does: no idempotency key), and the walk ends each attempt through finish (Relayed, NotSent,
// Unknown). In: a fake outside bus delivers each message on its inbox through OutsideBridge::receive into the real
// BusEngine::receive_bridge until it is acknowledged. A crash drops both objects (their memory) and opens them
// again on the same stores; the new bridge recovers (messages left sending become unknown). After each step the
// bridge tells the senders of unknown messages (OutsideBridge::tell, into BusEngine::notice): not a model step.
//
// After each step the walk writes the model's state as it reads it back from the real objects: the outbox from the
// bridge's store, the attempts v2 watches from the bridge's memory, what v2 applied from the bus's store; the
// transport, the outside bus, and the outage and crash counts are the walk's own (the environment).
//
// --faulty-KIND sets a BridgeFault (recordbeforerelay, resend, nodedupe, keywithoutinbox): each walk must then
// leave the model, which TLC reports as a deadlock.
#include "bridge.h"
#include "bus.h"
#include "walk.h"

#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

constexpr int kOut = 8;
constexpr int kIn = 8;
constexpr int kDeals = 4;
constexpr int kMaxCrashes = 60;
constexpr int kMaxOutages = 60;
constexpr int kDrainBound = 100000;
const char* const kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";

std::string inbox_of(int m) { return (m % 2 == 1) ? "a" : "b"; }
int id_of(int m) { return (m + 1) / 2; }
std::string out_key(int o) { return "up-" + std::to_string(o); }
std::string deal_inbox(int d) { return (d % 2 == 1) ? "a" : "b"; }
std::string deal_outside_id(int d) { return "900-" + std::to_string(d); }
std::string deal_subject(int d) { return "deal-" + std::to_string(d); }
std::string deal_card(int d) { return "CARD-" + std::to_string(d); }
std::string deal_key(int d) { return OutsideBridge::inbound_key(deal_inbox(d), deal_outside_id(d)); }

enum class CardOwner { Sprint, Taken, Released };

std::string set_lit(const std::set<int>& s) {
    std::string out = "{";
    bool first = true;
    for (int v : s) {
        if (!first) out += ", ";
        out += std::to_string(v);
        first = false;
    }
    return out + "}";
}

template <typename F>
std::string tuple_lit(int n, F f) {
    std::string out = "<<";
    for (int i = 1; i <= n; ++i) {
        if (i > 1) out += ", ";
        out += f(i);
    }
    return out + ">>";
}

std::string quoted(const std::string& s) { return "\"" + s + "\""; }

enum class Attempt { Idle, Started, Appended };

// The bridge's store, which the walk can make refuse its next commit (a finish whose save fails).
class FlakyStore final : public StoreBackend {
public:
    bool fail_next = false;
    Status load(StoredState& out) override { return inner_.load(out); }
    Status commit(std::uint64_t expected_version, const StoredState& next) override {
        if (fail_next) {
            fail_next = false;
            return Status::Refused("store_io", "the walk's store refused this commit", "none");
        }
        return inner_.commit(expected_version, next);
    }

private:
    MemoryStoreBackend inner_;
};

class World {
public:
    explicit World(BridgeFault fault) : fault_(fault) {
        open();
        ok_ = bus_->init_home(kGuid).ok && bus_->add_ai("a", "local", {"a-code"}).ok && bus_->add_ai("b").ok;
    }

    bool ok() const { return ok_; }

    void open() {
        bridge_.reset();
        bus_.reset();
        bus_ = std::make_unique<BusEngine>(bus_store_, clock_, scanner_, sink_);
        bus_->set_outside_relay_fn([this](const std::string& endpoint, const SendRequest& req) {
            return bridge_->enqueue(
                OutboundMail{req.upstream_id, endpoint, req.from_ai, req.subject, req.body, req.reply_to},
                clock_.now_ms());
        });
        bridge_ = std::make_unique<OutsideBridge>(
            bridge_store_, [this](const BridgeReceiveRequest& r) { return bus_->receive_bridge(r); },
            [this](const std::string& ai, const std::string& subject, const std::string& body) {
                return bus_->notice(ai, subject, body);
            });
        bridge_->set_fault_for_test(fault_);
        if (!bridge_->recover(clock_.now_ms(), RecoverCause::Restart).ok) fail("recover refused");
    }

    // The model's variables, read back.
    std::string record() const {
        BridgeState bs;
        (void)bridge_->load(bs);
        std::map<int, int> applied_in;
        std::map<int, int> applied_deal;
        for (const auto& msg : bus_->snapshot().messages) {
            if (msg.subject.rfind("in-", 0) == 0) ++applied_in[std::stoi(msg.subject.substr(3))];
            if (msg.subject.rfind("deal-", 0) == 0) ++applied_deal[std::stoi(msg.subject.substr(5))];
        }
        std::set<int> claiming_now;
        for (int d = 1; d <= kDeals; ++d) {
            if (bridge_->claiming_sprint_deal(deal_key(d))) claiming_now.insert(d);
        }
        auto outbox = [&](int o) {
            const std::string k = out_key(o);
            const auto it = bs.entries.find(k);
            if (it == bs.entries.end()) return quoted("none");
            switch (it->second.stage) {
                case OutboxStage::Pending: return quoted("pending");
                case OutboxStage::Sending: return quoted("sending");
                case OutboxStage::Relayed: return quoted("relayed");
                case OutboxStage::Unknown: return quoted("unknown");
                case OutboxStage::NotSent: return quoted("not_sent");
            }
            return quoted("?");
        };
        auto attempt = [&](int o) {
            const bool watched = bridge_->in_flight(out_key(o));
            const Attempt a = attempt_.count(o) != 0 ? attempt_.at(o) : Attempt::Idle;
            if (!watched) return quoted(a == Attempt::Idle ? "idle" : "unwatched");
            switch (a) {
                case Attempt::Idle: return quoted("watched_idle");
                case Attempt::Started: return quoted("started");
                case Attempt::Appended: return quoted("appended");
            }
            return quoted("?");
        };
        std::string r = "[accepted |-> " + set_lit(accepted_);
        r += ", refused |-> " + set_lit(refused_);
        r += ", outbox |-> " + tuple_lit(kOut, outbox);
        r += ", attempt |-> " + tuple_lit(kOut, attempt);
        r += ", strays |-> " + set_lit(strays_);
        r += ", outApplied |-> " + tuple_lit(kOut, [&](int o) {
            return std::to_string(out_applied_.count(o) != 0 ? out_applied_.at(o) : 0);
        });
        r += ", published |-> " + set_lit(published_);
        r += ", handling |-> " + set_lit(handling_);
        r += ", acked |-> " + set_lit(acked_);
        r += ", inApplied |-> " + tuple_lit(kIn, [&](int m) {
            return std::to_string(applied_in.count(m) != 0 ? applied_in.at(m) : 0);
        });
        r += ", claimIntent |-> " + tuple_lit(kDeals, [&](int d) {
            return quoted(bs.sprint_claims.count(deal_key(d)) != 0 ? "claiming" : "none");
        });
        r += ", claimingNow |-> " + set_lit(claiming_now);
        r += ", cardOwner |-> " + tuple_lit(kDeals, [&](int d) {
            switch (card_owner_of(d)) {
                case CardOwner::Sprint: return quoted("sprint");
                case CardOwner::Taken: return quoted("taken");
                case CardOwner::Released: return quoted("released");
            }
            return quoted("?");
        });
        r += ", dealTurn |-> " + tuple_lit(kDeals, [&](int d) {
            return std::to_string(applied_deal.count(d) != 0 ? applied_deal.at(d) : 0);
        });
        r += ", dealAcked |-> " + set_lit(deal_acked_);
        r += ", up |-> " + walk::boolean(up_);
        r += ", crashes |-> " + std::to_string(crashes_);
        r += ", outages |-> " + std::to_string(outages_) + "]";
        return r;
    }

    // Each step: true when taken (and so recorded).
    bool accept(int o) {
        if (accepted_.count(o) != 0) return false;
        const SendReceipt rc =
            bus_->send(SendRequest{0, "a", "a-code", "out-" + std::to_string(o), "body", {}, out_key(o)});
        if (!rc.status.ok) return fail("accept refused: " + rc.status.code);
        accepted_.insert(o);
        return true;
    }

    bool accept_again(int o) {
        if (accepted_.count(o) == 0) return false;
        const SendReceipt rc =
            bus_->send(SendRequest{0, "a", "a-code", "out-" + std::to_string(o), "body", {}, out_key(o)});
        if (!rc.status.ok && rc.status.code != "duplicate_upstream") return fail("again refused: " + rc.status.code);
        return true;
    }

    bool start() {
        const auto due = bridge_->take_due(clock_.now_ms());
        for (const auto& mail : due) {
            const int o = std::stoi(mail.subject.substr(4));
            attempt_[o] = Attempt::Started;
        }
        return !due.empty();
    }

    bool wire(int o) {
        if (!up_ || attempt_of(o) != Attempt::Started) return false;
        attempt_[o] = Attempt::Appended;
        ++out_applied_[o];
        return true;
    }

    bool finish(int o, RelayOutcome outcome) {
        const Attempt a = attempt_of(o);
        const bool allowed = (outcome == RelayOutcome::Relayed && a == Attempt::Appended) ||
                             (outcome == RelayOutcome::Unknown && a != Attempt::Idle);
        if (!allowed) return false;
        if (!bridge_->finish(out_key(o), outcome, clock_.now_ms()).ok) return fail("finish refused");
        if (outcome == RelayOutcome::Unknown && a == Attempt::Started) strays_.insert(o);
        attempt_[o] = Attempt::Idle;
        return true;
    }

    // finish(Refused), nova-bus refused it, or finish(NotStarted), the send could not be started: not sent.
    bool refuse(int o, RelayOutcome outcome) {
        if (attempt_of(o) != Attempt::Started) return false;
        if (!bridge_->finish(out_key(o), outcome, clock_.now_ms(), "nova-bus: walk refusal").ok) {
            return fail("refuse refused");
        }
        refused_.insert(o);
        attempt_[o] = Attempt::Idle;
        return true;
    }

    // The attempt ends, but finish cannot save its answer: the store still says sending.
    bool lose_answer(int o) {
        const Attempt a = attempt_of(o);
        if (a == Attempt::Idle) return false;
        bridge_store_.fail_next = true;
        const RelayOutcome outcome = a == Attempt::Appended ? RelayOutcome::Relayed : RelayOutcome::Unknown;
        // What the store then says is recorded and checked against the model (a finish that saved anyway, or that
        // never tried, as under a fault, shows there).
        (void)bridge_->finish(out_key(o), outcome, clock_.now_ms());
        bridge_store_.fail_next = false;
        if (a == Attempt::Started) strays_.insert(o);
        attempt_[o] = Attempt::Idle;
        return true;
    }

    // The tick's recover: a message sending that no attempt runs is unknown.
    bool recover() {
        BridgeState bs;
        if (!bridge_->load(bs).ok) return fail("load refused");
        bool orphan = false;
        for (const auto& kv : bs.entries) {
            orphan = orphan || (kv.second.stage == OutboxStage::Sending && !bridge_->in_flight(kv.first));
        }
        if (!orphan) return false;
        if (!bridge_->recover(clock_.now_ms(), RecoverCause::AnswerNotSaved).ok) return fail("recover refused");
        return true;
    }

    bool stray_wire(int o) {
        if (!up_ || strays_.count(o) == 0) return false;
        ++out_applied_[o];
        strays_.erase(o);
        return true;
    }

    bool stray_end(int o) { return strays_.erase(o) != 0; }

    bool publish(int m) {
        if (!up_ || published_.count(m) != 0) return false;
        published_.insert(m);
        return true;
    }

    bool deliver(int m) {
        if (!up_ || published_.count(m) == 0 || acked_.count(m) != 0 || handling_.count(m) != 0) return false;
        const InboundResult r = bridge_->receive(InboundMail{"nexus/" + inbox_of(m), "100-" + std::to_string(id_of(m)),
                                                             "x-code", "in-" + std::to_string(m), "body", {}});
        if (!r.acknowledge() || r.kind == InboundResult::Kind::Refused) {
            return fail("inbound not taken: " + r.status.code + " " + r.status.message);
        }
        handling_.insert(m);
        return true;
    }

    bool ack_in(int m) {
        if (!up_ || handling_.erase(m) == 0) return false;
        acked_.insert(m);
        return true;
    }

    bool begin_sprint_claim(int d) {
        if (!up_ || card_owner_of(d) != CardOwner::Sprint || deal_acked_.count(d) != 0) return false;
        if (bridge_->claiming_sprint_deal(deal_key(d)) || deal_turns_applied(d) != 0) return false;
        BridgeState bs;
        if (!bridge_->load(bs).ok) return fail("load refused");
        if (bs.sprint_claims.count(deal_key(d)) != 0) return false;
        const Status st = bridge_->begin_sprint_claim(deal_inbox(d), deal_outside_id(d), {}, deal_subject(d),
                                                      "DEAL raw body", {deal_card(d)}, clock_.now_ms());
        if (!st.ok) return fail("begin_sprint_claim refused: " + st.code);
        return true;
    }

    bool claim_card_outside(int d) {
        if (!up_ || !bridge_->claiming_sprint_deal(deal_key(d)) || card_owner_of(d) != CardOwner::Sprint) return false;
        card_owner_[d] = CardOwner::Taken;
        return true;
    }

    bool finish_unclaimed_deal(int d) {
        if (!bridge_->claiming_sprint_deal(deal_key(d)) || card_owner_of(d) != CardOwner::Sprint) return false;
        const Status st = bridge_->resolve_sprint_claim_released(deal_inbox(d), deal_outside_id(d), clock_.now_ms());
        if (!st.ok) return fail("finish_unclaimed_deal refused: " + st.code);
        card_owner_[d] = CardOwner::Released;
        deal_acked_.insert(d);
        return true;
    }

    bool commit_claimed_deal(int d) {
        if (!bridge_->claiming_sprint_deal(deal_key(d)) || card_owner_of(d) != CardOwner::Taken) return false;
        const InboundResult r = bridge_->commit_sprint_claim(
            deal_inbox(d), deal_outside_id(d), "taken card brief", "[sprint deal]", clock_.now_ms());
        if (!r.acknowledge() || r.kind == InboundResult::Kind::Refused) {
            return fail("commit_claimed_deal not taken: " + r.status.code + " " + r.status.message);
        }
        deal_handling_.insert(d);
        return true;
    }

    bool ack_deal(int d) {
        if (!up_ || deal_acked_.count(d) != 0 || bridge_->claiming_sprint_deal(deal_key(d))) return false;
        if (card_owner_of(d) != CardOwner::Taken || deal_turns_applied(d) < 1) return false;
        BridgeState bs;
        if (!bridge_->load(bs).ok) return fail("load refused");
        if (bs.sprint_claims.count(deal_key(d)) != 0) return false;
        if (deal_handling_.erase(d) == 0) {
            // Crashed before acknowledging (or recovered after crash): the outside stream replays the DEAL message,
            // which BusEngine deduplicates via the committed (inbox, outside_id) key.
            const InboundResult r = bridge_->receive(
                InboundMail{deal_inbox(d), deal_outside_id(d), "sprint", deal_subject(d), "DEAL raw body", {}});
            if (!r.acknowledge() || r.kind == InboundResult::Kind::Refused) {
                return fail("replayed deal not taken: " + r.status.code + " " + r.status.message);
            }
        }
        deal_acked_.insert(d);
        return true;
    }

    bool recover_claimed_deal(int d) {
        if (!up_ || bridge_->claiming_sprint_deal(deal_key(d)) || card_owner_of(d) != CardOwner::Taken) return false;
        std::vector<SprintClaimIntent> pending;
        if (!bridge_->pending_sprint_claims(pending).ok) return fail("pending_sprint_claims refused");
        bool found = false;
        for (const auto& c : pending) {
            if (c.key == deal_key(d)) found = true;
        }
        if (!found) return false;
        const InboundResult r = bridge_->resolve_sprint_claim_recovered(
            deal_inbox(d), deal_outside_id(d), "recovered card brief", "[sprint deal recovered]", clock_.now_ms());
        if (!r.acknowledge() || r.kind == InboundResult::Kind::Refused) {
            return fail("recover_claimed_deal not taken: " + r.status.code + " " + r.status.message);
        }
        return true;
    }

    bool recover_release_deal(int d) {
        if (!up_ || bridge_->claiming_sprint_deal(deal_key(d))) return false;
        std::vector<SprintClaimIntent> pending;
        if (!bridge_->pending_sprint_claims(pending).ok) return fail("pending_sprint_claims refused");
        bool found = false;
        for (const auto& c : pending) {
            if (c.key == deal_key(d)) found = true;
        }
        if (!found) return false;
        const Status st = bridge_->resolve_sprint_claim_released(deal_inbox(d), deal_outside_id(d), clock_.now_ms());
        if (!st.ok) return fail("recover_release_deal refused: " + st.code);
        card_owner_[d] = CardOwner::Released;
        deal_acked_.insert(d);
        return true;
    }

    bool crash() {
        if (crashes_ >= kMaxCrashes) return false;
        ++crashes_;
        for (const auto& kv : attempt_) {
            if (kv.second == Attempt::Started) strays_.insert(kv.first);
        }
        attempt_.clear();
        handling_.clear();
        deal_handling_.clear();
        open();
        return true;
    }

    bool down() {
        if (!up_ || outages_ >= kMaxOutages) return false;
        up_ = false;
        ++outages_;
        return true;
    }

    bool come_up() {
        if (up_) return false;
        up_ = true;
        return true;
    }

    void advance(std::uint64_t ms) { clock_.advance(ms); }

    // The bridge tells the senders of messages that ended unknown: not a step of the model (it changes none of its
    // variables), run after every step so that the real telling runs across crashes too.
    void tell() { (void)bridge_->tell(clock_.now_ms()); }

    // The end: everything accepted settled (relayed or unknown), everything published applied and acknowledged,
    // and every active or recoverable sprint claim resolved.
    bool drained() const {
        BridgeState bs;
        if (!bridge_->load(bs).ok) return false;
        for (int o : accepted_) {
            const auto it = bs.entries.find(out_key(o));
            if (it == bs.entries.end() ||
                (it->second.stage != OutboxStage::Relayed && it->second.stage != OutboxStage::Unknown &&
                 it->second.stage != OutboxStage::NotSent)) {
                return false;
            }
        }
        if (!bs.sprint_claims.empty()) return false;
        for (int d = 1; d <= kDeals; ++d) {
            if (bridge_->claiming_sprint_deal(deal_key(d))) return false;
            if (card_owner_of(d) == CardOwner::Taken && deal_turns_applied(d) >= 1 && deal_acked_.count(d) == 0) {
                return false;
            }
        }
        return strays_.empty() && published_ == acked_;
    }

    // One step towards drained; false when none is possible.
    bool drain_step() {
        if (!up_) return come_up();
        if (recover()) return true;
        for (int o = 1; o <= kOut; ++o) {
            if (wire(o) || finish(o, RelayOutcome::Relayed)) return true;
        }
        for (int o = 1; o <= kOut; ++o) {
            if (stray_end(o)) return true;
        }
        for (int m = 1; m <= kIn; ++m) {
            if (deliver(m) || ack_in(m)) return true;
        }
        for (int d = 1; d <= kDeals; ++d) {
            if (claim_card_outside(d) || commit_claimed_deal(d) || recover_claimed_deal(d) ||
                recover_release_deal(d) || ack_deal(d)) {
                return true;
            }
        }
        std::uint64_t at = 0;
        if (bridge_->next_due(at)) {
            if (at > clock_.now_ms()) clock_.advance(at - clock_.now_ms());
            return start();
        }
        return false;
    }

    bool failed() const { return !error_.empty(); }
    const std::string& error() const { return error_; }

private:
    Attempt attempt_of(int o) const { return attempt_.count(o) != 0 ? attempt_.at(o) : Attempt::Idle; }
    CardOwner card_owner_of(int d) const {
        return card_owner_.count(d) != 0 ? card_owner_.at(d) : CardOwner::Sprint;
    }
    int deal_turns_applied(int d) const {
        int count = 0;
        const std::string subj = deal_subject(d);
        for (const auto& msg : bus_->snapshot().messages) {
            if (msg.subject == subj) ++count;
        }
        return count;
    }


    bool fail(const std::string& why) {
        if (error_.empty()) error_ = why;
        return false;
    }

    BridgeFault fault_;
    MemoryStoreBackend bus_store_;
    FlakyStore bridge_store_;
    ManualClock clock_{1'796'000'000'000ull};
    BuiltinSecretScanner scanner_;
    NullWakeSink sink_;
    std::unique_ptr<BusEngine> bus_;
    std::unique_ptr<OutsideBridge> bridge_;
    bool ok_ = false;

    std::set<int> accepted_;
    std::set<int> refused_;  // the model's ghost: messages an attempt of which ended Refused or NotStarted
    std::map<int, Attempt> attempt_;
    std::set<int> strays_;
    std::map<int, int> out_applied_;
    std::set<int> published_, handling_, acked_;
    std::map<int, CardOwner> card_owner_;
    std::set<int> deal_handling_, deal_acked_;
    bool up_ = true;
    int crashes_ = 0;
    int outages_ = 0;
    std::string error_;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 1;
    BridgeFault fault = BridgeFault::None;
    if (args.faulty == "recordbeforerelay") fault = BridgeFault::RecordBeforeRelay;
    else if (args.faulty == "resend") fault = BridgeFault::ResendUnknown;
    else if (args.faulty == "nodedupe") fault = BridgeFault::NoDedupe;
    else if (args.faulty == "keywithoutinbox") fault = BridgeFault::KeyWithoutInbox;
    else if (args.faulty == "recoverinflight") fault = BridgeFault::RecoverInFlight;
    else if (args.faulty == "refusedrequeued") fault = BridgeFault::RefusedRequeued;
    else if (args.faulty == "nosprintclaimintent") fault = BridgeFault::NoSprintClaimIntent;
    else if (!args.faulty.empty()) {
        std::fprintf(stderr, "unknown fault %s\n", args.faulty.c_str());
        return 1;
    }

    World w(fault);
    if (!w.ok()) {
        std::fprintf(stderr, "could not set up the bus\n");
        return 1;
    }
    walk::Random rnd(args.seed);
    std::vector<std::string> records{w.record()};

    // An opening every walk takes, so that each hazard the reversed witnesses name is met on every seed: a relay cut
    // after it appended (resend), a crash while one is marked sending (resend), a message applied and then a crash
    // before its acknowledgement (no dedupe), the same outside id on the second inbox (key without inbox), a send
    // that could not start (record before relay). Each is a step of the model; the walk then goes on at random.
    // A faulty walk may leave the model inside the opening (its records already show it) and then go on at random.
    auto step = [&](bool took, const char* what) {
        if (!took || w.failed()) {
            if (!args.faulty.empty() && !w.failed()) return false;
            std::fprintf(stderr, "walk: the opening step %s was not taken (%s)\n", what, w.error().c_str());
            std::exit(1);
        }
        w.tell();
        records.push_back(w.record());
        return true;
    };
    [&] {
        if (!step(w.accept(1), "accept 1") || !step(w.start(), "start 1") || !step(w.wire(1), "wire 1") ||
            !step(w.finish(1, RelayOutcome::Unknown), "cut 1")) {
            return;
        }
        if (!step(w.accept(3), "accept 3") || !step(w.start(), "start 3") || !step(w.crash(), "crash sending 3")) {
            return;
        }
        if (!step(w.publish(1), "publish 1") || !step(w.deliver(1), "deliver 1") || !step(w.crash(), "crash") ||
            !step(w.deliver(1), "deliver 1 again") || !step(w.ack_in(1), "ack in 1")) {
            return;
        }
        if (!step(w.publish(2), "publish 2") || !step(w.deliver(2), "deliver 2") || !step(w.ack_in(2), "ack in 2")) {
            return;
        }
        if (!step(w.accept(2), "accept 2") || !step(w.start(), "start 2") ||
            !step(w.refuse(2, RelayOutcome::NotStarted), "2 not started")) {
            return;
        }
        w.advance(1000);
        // A lost answer recovered on the tick while another attempt still runs (recover in flight), then a
        // refusal (refused requeued).
        (void)(step(w.accept(4), "accept 4") && step(w.accept(6), "accept 6") && step(w.start(), "start 4 and 6") &&
               step(w.wire(4), "wire 4") && step(w.lose_answer(4), "lose 4's answer") &&
               step(w.recover(), "recover 4, not 6") && step(w.wire(6), "wire 6") &&
               step(w.finish(6, RelayOutcome::Relayed), "ack 6") && step(w.accept(5), "accept 5") &&
               step(w.start(), "start 5") && step(w.refuse(5, RelayOutcome::Refused), "refuse 5") &&
               step(w.begin_sprint_claim(1), "begin sprint claim 1") &&
               step(w.claim_card_outside(1), "claim card 1 outside") &&
               step(w.crash(), "crash with card 1 taken") &&
               step(w.recover_claimed_deal(1), "recover claimed deal 1") &&
               step(w.ack_deal(1), "replay and ack deal 1") &&
               step(w.begin_sprint_claim(2), "begin sprint claim 2") &&
               step(w.claim_card_outside(2), "claim card 2 outside") &&
               step(w.crash(), "crash with card 2 taken") &&
               step(w.recover_release_deal(2), "recover release deal 2"));
    }();

    // Each step picks a kind of action, then an instance of it; a pick that is not enabled now is tried again.
    // The kinds are weighted so that messages arrive across the whole walk, not all at its start.
    int guard = 0;
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        if (++guard > args.steps * 1000) {
            std::fprintf(stderr, "the walk found no enabled step\n");
            return 1;
        }
        w.advance(500ull * rnd.below(4));
        const int o = 1 + static_cast<int>(rnd.below(kOut));
        const int m = 1 + static_cast<int>(rnd.below(kIn));
        const int d = 1 + static_cast<int>(rnd.below(kDeals));
        bool took = false;
        switch (rnd.below(20)) {
            case 0: took = rnd.below(4) == 0 && w.accept(o); break;
            case 1: took = w.accept_again(o); break;
            case 2: took = w.start(); break;
            case 3: took = w.wire(o); break;
            case 4: took = w.finish(o, RelayOutcome::Relayed); break;
            case 5: took = w.refuse(o, RelayOutcome::NotStarted); break;
            case 6: took = w.finish(o, RelayOutcome::Unknown); break;
            case 7: took = w.stray_wire(o); break;
            case 8: took = w.stray_end(o); break;
            case 9: took = rnd.below(4) == 0 && w.publish(m); break;
            case 10: took = w.deliver(m); break;
            case 11: took = w.ack_in(m); break;
            case 12: took = rnd.below(2) == 0 && w.crash(); break;
            case 13: took = rnd.below(2) == 0 && w.down(); break;
            case 14: took = w.come_up(); break;
            case 15: {
                switch (rnd.below(3)) {
                    case 0: took = w.refuse(o, RelayOutcome::Refused); break;
                    case 1: took = rnd.below(2) == 0 && w.lose_answer(o); break;
                    default: took = w.recover(); break;
                }
                break;
            }
            case 17: took = rnd.below(2) == 0 ? w.begin_sprint_claim(d) : w.claim_card_outside(d); break;
            case 18: {
                switch (rnd.below(3)) {
                    case 0: took = w.commit_claimed_deal(d); break;
                    case 1: took = w.finish_unclaimed_deal(d); break;
                    default: took = w.ack_deal(d); break;
                }
                break;
            }
            case 19: took = rnd.below(2) == 0 ? w.recover_claimed_deal(d) : w.recover_release_deal(d); break;
            default: took = w.deliver(m) || w.wire(o); break;
        }
        if (w.failed()) {
            std::fprintf(stderr, "walk: %s\n", w.error().c_str());
            return 1;
        }
        if (took) {
            w.tell();
            records.push_back(w.record());
        }
    }
    for (int i = 0; !w.drained(); ++i) {
        if (i > kDrainBound || !w.drain_step()) {
            std::fprintf(stderr, "walk: could not drain (%s)\n", w.error().c_str());
            return 1;
        }
        if (w.failed()) {
            std::fprintf(stderr, "walk: %s\n", w.error().c_str());
            return 1;
        }
        w.tell();
        records.push_back(w.record());
    }

    std::string defs = "TraceOut == 1.." + std::to_string(kOut) + "\nTraceInMsgs == 1.." + std::to_string(kIn) +
                       "\nTraceDeals == 1.." + std::to_string(kDeals) +
                       "\nTraceInboxOf == " + tuple_lit(kIn, [](int m) { return quoted(inbox_of(m)); }) +
                       "\nTraceIdOf == " + tuple_lit(kIn, [](int m) { return std::to_string(id_of(m)); }) +
                       "\nTraceMaxCrashes == " + std::to_string(kMaxCrashes) +
                       "\nTraceMaxOutages == " + std::to_string(kMaxOutages) + "\n";
    return walk::write(args.out, "BusBridgeTraceData", records, defs) ? 0 : 1;
}
