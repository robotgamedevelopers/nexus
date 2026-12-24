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
constexpr int kMaxCrashes = 60;
constexpr int kMaxOutages = 60;
constexpr int kDrainBound = 100000;
const char* const kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";

std::string inbox_of(int m) { return (m % 2 == 1) ? "a" : "b"; }
int id_of(int m) { return (m + 1) / 2; }
std::string out_key(int o) { return "up-" + std::to_string(o); }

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
class FlakyStore final : public MemoryOutboxStore {
public:
    bool fail_next = false;
    Status put(const std::string& key, const std::string& bytes) override {
        if (fail_next) {
            fail_next = false;
            return Status::Refused("store_io", "the walk's store refused this write", "none");
        }
        return MemoryOutboxStore::put(key, bytes);
    }
};

// Who sends a message (BusBridge.tla Sender): every third is another AI's.
std::string sender_of(int o) { return o % 3 == 0 ? "b" : "a"; }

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
        for (const auto& msg : bus_->snapshot().messages) {
            if (msg.subject.rfind("in-", 0) == 0) ++applied_in[std::stoi(msg.subject.substr(3))];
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
        r += ", up |-> " + walk::boolean(up_);
        r += ", crashes |-> " + std::to_string(crashes_);
        r += ", outages |-> " + std::to_string(outages_) + "]";
        return r;
    }

    // Each step: true when taken (and so recorded).
    bool accept(int o) {
        if (accepted_.count(o) != 0) return false;
        const SendReceipt rc =
            bus_->send(SendRequest{0, sender_of(o), "a-code", "out-" + std::to_string(o), "body", {}, out_key(o)});
        if (!rc.status.ok) return fail("accept refused: " + rc.status.code);
        accepted_.insert(o);
        return true;
    }

    bool accept_again(int o) {
        if (accepted_.count(o) == 0) return false;
        const SendReceipt rc =
            bus_->send(SendRequest{0, sender_of(o), "a-code", "out-" + std::to_string(o), "body", {}, out_key(o)});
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

    bool crash() {
        if (crashes_ >= kMaxCrashes) return false;
        ++crashes_;
        for (const auto& kv : attempt_) {
            if (kv.second == Attempt::Started) strays_.insert(kv.first);
        }
        attempt_.clear();
        handling_.clear();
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

    // The end: everything accepted settled (relayed or unknown), everything published applied and acknowledged.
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
    else if (args.faulty == "allatonce") fault = BridgeFault::AllAtOnce;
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
               step(w.start(), "start 5") && step(w.accept(7), "accept 7") &&
               (fault == BridgeFault::AllAtOnce ? step(w.start(), "start 7 beside 5") : true) &&
               step(w.refuse(5, RelayOutcome::Refused), "refuse 5"));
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
        bool took = false;
        switch (rnd.below(17)) {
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
                       "\nTraceInboxOf == " + tuple_lit(kIn, [](int m) { return quoted(inbox_of(m)); }) +
                       "\nTraceIdOf == " + tuple_lit(kIn, [](int m) { return std::to_string(id_of(m)); }) +
                       "\nTraceMaxCrashes == " + std::to_string(kMaxCrashes) +
                       "\nTraceMaxOutages == " + std::to_string(kMaxOutages) + "\n";
    return walk::write(args.out, "BusBridgeTraceData", records, defs) ? 0 : 1;
}
