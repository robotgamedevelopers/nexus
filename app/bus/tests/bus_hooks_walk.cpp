// The hook supervisor bound to its model: a seeded random walk of the real BusHooks (app/bus/bus_hooks.h), its
// deliveries applied through the real OutsideBridge::receive into the real BusEngine::receive_bridge on a memory store
// the walk can make refuse its next commit, written as BusHooksTraceData.tla for TLC to check against
// models/BusHooks.tla through models/BusHooksTrace.tla.
//
// The walk is the supervisor's world: a fake runner that keeps the hook processes the supervisor starts (one alive per
// Start action; an older one still alive when a newer starts is stale), the hooks' status lines and deliveries, the
// outside bus's acknowledgements, time, the server's mark, configure's address changes, release, and crashes (which
// drop the objects and every hook process, open them again on the same store and configure every inbox afresh).
//
// After each step the walk writes the model's state: the supervisor's from BusHooks::view, what v2 applied from the
// bus's store, the rest its own. Only a step that changes the state is recorded.
//
// --faulty-KIND sets a HookFault (ackwithoutcommit, restartatonce, rehookwhilerefused, startwhilerunning,
// releasenokill): each walk must then leave the model, which TLC reports as a deadlock.
#include "bridge.h"
#include "bus.h"
#include "bus_hooks.h"
#include "walk.h"

#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

constexpr int kInboxes = 2;
constexpr int kMsgs = 8;
constexpr int kMaxCrashes = 40;
constexpr int kMaxStoreFails = 60;
constexpr int kMaxReaddress = 40;
constexpr int kMaxTooOld = 20;
constexpr int kMaxMarkFlips = 40;
constexpr std::uint64_t kMaxTime = 1000000;
constexpr int kDrainBound = 100000;
const HookTiming kTiming{2, 1, 4, 2};  // retry, refused first, refused cap, release wait: the model's numbers
const char* const kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";

std::string name_of(int i) { return i == 1 ? "a" : "b"; }
int inbox_of(int m) { return (m % 2 == 1) ? 1 : 2; }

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

std::string phase_name(HookPhase p) {
    switch (p) {
        case HookPhase::Waiting: return "waiting";
        case HookPhase::Running: return "running";
        case HookPhase::Releasing: return "releasing";
        case HookPhase::Killing: return "killing";
        case HookPhase::Parked: return "parked";
    }
    return "?";
}

// The bus's store, which the walk can make refuse its next commit (the store could not take a delivery now).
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

struct Proc {
    std::uint64_t generation = 0;
    bool alive = false;
};

class World {
public:
    explicit World(HookFault fault) : fault_(fault) {
        bus_ = std::make_unique<BusEngine>(bus_store_, clock_, scanner_, sink_);
        ok_ = bus_->init_home(kGuid).ok && bus_->add_ai("a").ok && bus_->add_ai("b").ok;
        addr_[1] = "127.0.0.1:6379";
        addr_[2] = "127.0.0.1:6380";
        open();
    }

    bool ok() const { return ok_; }

    void open() {
        hooks_.reset();
        bridge_.reset();
        bus_.reset();
        bus_ = std::make_unique<BusEngine>(bus_store_, clock_, scanner_, sink_);
        bridge_ = std::make_unique<OutsideBridge>(bridge_store_,
                                                  [this](const BridgeReceiveRequest& r) { return bus_->receive_bridge(r); });
        hooks_ = std::make_unique<BusHooks>(kTiming);
        hooks_->set_fault_for_test(fault_);
        hooks_->set_mark_problem(mark_ok_ ? std::string() : std::string("the walk's mark is missing"));
        take(hooks_->configure(addresses(), now_));
    }

    std::string record() const {
        std::set<int> applied;
        for (const auto& msg : bus_->snapshot().messages) {
            if (msg.subject.rfind("in-", 0) == 0) applied.insert(std::stoi(msg.subject.substr(3)));
        }
        auto hook = [&](int i) {
            const std::optional<HookView> v = hooks_->view(name_of(i));
            if (!v) {
                return std::string("[phase |-> \"off\", wanted |-> FALSE, refused |-> FALSE, refusals |-> 0, held |-> "
                                   "FALSE, retryAt |-> 0, deadline |-> 0, exitAt |-> 0, lastRefused |-> FALSE, tooOld "
                                   "|-> FALSE]");
            }
            return "[phase |-> " + quoted(phase_name(v->phase)) + ", wanted |-> " + walk::boolean(v->wanted) +
                   ", refused |-> " + walk::boolean(v->refused) + ", refusals |-> " + std::to_string(v->refusals) +
                   ", held |-> " + walk::boolean(v->held) + ", retryAt |-> " + std::to_string(v->retry_at_ms) +
                   ", deadline |-> " + std::to_string(v->deadline_ms) + ", exitAt |-> " +
                   std::to_string(v->exited_at_ms) + ", lastRefused |-> " + walk::boolean(v->last_exit_refused) +
                   ", tooOld |-> " + walk::boolean(v->too_old) + "]";
        };
        std::string r = "[h |-> " + tuple_lit(kInboxes, hook);
        r += ", cur |-> " + tuple_lit(kInboxes, [&](int i) { return walk::boolean(cur_.at(i).alive); });
        r += ", stale |-> " + tuple_lit(kInboxes, [&](int i) { return std::to_string(stale_.at(i).size()); });
        r += ", claimed |-> " + tuple_lit(kInboxes, [&](int i) { return walk::boolean(claimed_.at(i)); });
        r += ", markOk |-> " + walk::boolean(mark_ok_);
        r += ", published |-> " + set_lit(published_);
        r += ", handling |-> " + set_lit(handling_);
        r += ", acked |-> " + set_lit(acked_);
        r += ", applied |-> " + set_lit(applied);
        r += ", now |-> " + std::to_string(now_);
        r += ", released |-> " + walk::boolean(released_);
        r += ", wasted |-> " + walk::boolean(wasted_);
        r += ", crashes |-> " + std::to_string(crashes_);
        r += ", storeFails |-> " + std::to_string(store_fails_);
        r += ", readdresses |-> " + std::to_string(readdresses_);
        r += ", tooOlds |-> " + std::to_string(too_olds_);
        r += ", markFlips |-> " + std::to_string(mark_flips_) + "]";
        return r;
    }

    // Each step: true when taken.
    bool advance() {
        if (now_ >= kMaxTime) return false;
        ++now_;
        return true;
    }

    bool tick() {
        const std::string before = record();
        take(hooks_->tick(now_));
        return record() != before;
    }

    bool cur_exit(int i) {
        Proc& p = cur_[i];
        if (!p.alive) return false;
        p.alive = false;
        take(hooks_->exited(name_of(i), p.generation, true, now_));
        return true;
    }

    bool stale_exit(int i) {
        auto& s = stale_[i];
        if (s.empty()) return false;
        const std::uint64_t g = s.back();
        s.pop_back();
        take(hooks_->exited(name_of(i), g, true, now_));
        return true;
    }

    bool claim(int i) {
        const std::optional<HookView> v = hooks_->view(name_of(i));
        if (!cur_[i].alive || !v || v->phase != HookPhase::Running || claimed_[i]) return false;
        claimed_[i] = true;
        const HookEvents ev = hooks_->status_line(name_of(i), cur_[i].generation, "HOOK OK name=" + name_of(i), now_);
        for (const std::string& r : ev.rehooks) {
            if (r == name_of(i) && v->refusals > 0) wasted_ = true;
        }
        take(ev);
        return true;
    }

    bool too_old(int i) {
        const std::optional<HookView> v = hooks_->view(name_of(i));
        if (!cur_[i].alive || !v || v->phase != HookPhase::Running || v->too_old || too_olds_ >= kMaxTooOld) {
            return false;
        }
        ++too_olds_;
        take(hooks_->status_line(name_of(i), cur_[i].generation, "nova-bus hook: unknown flag --nexus-server", now_));
        const std::optional<HookView> after = hooks_->view(name_of(i));
        if (!after || !after->too_old) return fail("the too-old line was not taken");
        return true;
    }

    bool publish(int m) {
        if (published_.count(m) != 0) return false;
        published_.insert(m);
        return true;
    }

    bool deliver(int m, bool store_ok) {
        const int i = inbox_of(m);
        const std::optional<HookView> v = hooks_->view(name_of(i));
        if (published_.count(m) == 0 || acked_.count(m) != 0 || handling_.count(m) != 0 || !cur_[i].alive || !v ||
            v->phase != HookPhase::Running || v->refused) {
            return false;
        }
        if (!store_ok) {
            if (store_fails_ >= kMaxStoreFails) return false;
            bus_store_.fail_next = true;
        }
        const HookDelivery d{"100-" + std::to_string(m), "x-code", {}, "in-" + std::to_string(m), "body"};
        const HookDeliverResult r = hooks_->deliver(
            name_of(i), cur_[i].generation, d, [this](const InboundMail& mail) { return bridge_->receive(mail); }, now_);
        if (!store_ok) {
            if (bus_store_.fail_next) {
                // Nothing was committed (a duplicate): the refusal never fired, so this was a stored delivery.
                bus_store_.fail_next = false;
            } else if (!r.applied || r.result.kind != InboundResult::Kind::Retry) {
                return fail("the store's refusal did not reach the bridge as a retry");
            } else {
                ++store_fails_;
            }
        }
        if (!r.applied) return fail("a running hook's delivery was not applied");
        if (r.result.kind == InboundResult::Kind::Refused) return fail("inbound refused: " + r.result.status.code);
        if (r.answer == HookAnswer::Acknowledge) handling_.insert(m);
        take(r.events);
        return true;
    }

    bool ack_in(int m) {
        if (handling_.erase(m) == 0) return false;
        acked_.insert(m);
        return true;
    }

    bool unpark(int i) {
        const std::optional<HookView> v = hooks_->view(name_of(i));
        if (!v || v->phase != HookPhase::Parked) return false;
        take(hooks_->unpark(name_of(i), now_));
        return true;
    }

    bool readdress(int i) {
        const std::optional<HookView> v = hooks_->view(name_of(i));
        if (released_ || readdresses_ >= kMaxReaddress || !v ||
            (v->phase != HookPhase::Running && v->phase != HookPhase::Waiting && v->phase != HookPhase::Parked)) {
            return false;
        }
        ++readdresses_;
        addr_[i] = "127.0.0.1:" + std::to_string(7000 + readdresses_);
        take(hooks_->configure(addresses(), now_));
        return true;
    }

    bool release() {
        if (released_) return false;
        released_ = true;
        take(hooks_->release(now_));
        return true;
    }

    bool mark_flip() {
        if (mark_flips_ >= kMaxMarkFlips) return false;
        ++mark_flips_;
        mark_ok_ = !mark_ok_;
        hooks_->set_mark_problem(mark_ok_ ? std::string() : std::string("the walk's mark is missing"));
        return true;
    }

    bool crash() {
        if (released_ || crashes_ >= kMaxCrashes) return false;
        ++crashes_;
        for (int i = 1; i <= kInboxes; ++i) {
            cur_[i] = Proc{};
            stale_[i].clear();
            claimed_[i] = false;
        }
        handling_.clear();
        open();
        return true;
    }

    bool drained() const {
        if (!released_ || published_ != acked_ || !hooks_->released()) return false;
        for (int i = 1; i <= kInboxes; ++i) {
            if (cur_.at(i).alive || !stale_.at(i).empty()) return false;
        }
        return true;
    }

    // One step towards drained; false when none is possible.
    bool drain_step() {
        for (int i = 1; i <= kInboxes; ++i) {
            if (stale_exit(i)) return true;
        }
        for (int m = 1; m <= kMsgs; ++m) {
            if (ack_in(m)) return true;
        }
        if (!released_) {
            if (!mark_ok_) return mark_flip();
            for (int m = 1; m <= kMsgs; ++m) {
                if (published_.count(m) == 0 || acked_.count(m) != 0) continue;
                const int i = inbox_of(m);
                const std::optional<HookView> v = hooks_->view(name_of(i));
                if (!v) return fail("an inbox with mail to take is not hooked");
                if (deliver(m, true)) return true;
                switch (v->phase) {
                    case HookPhase::Running:  // told to withhold: the hook ends
                    case HookPhase::Releasing:
                    case HookPhase::Killing: return cur_exit(i);
                    case HookPhase::Parked: return unpark(i);
                    case HookPhase::Waiting: return v->retry_at_ms <= now_ ? tick() : advance();
                }
            }
            return release();
        }
        // Released: wait out the release, let the tick kill what remains, and the hooks end.
        bool releasing = false;
        for (int i = 1; i <= kInboxes; ++i) {
            const std::optional<HookView> v = hooks_->view(name_of(i));
            releasing = releasing || (v && v->phase == HookPhase::Releasing);
        }
        if (releasing) {
            std::uint64_t at = 0;
            if (hooks_->next_due(at) && at <= now_) return tick();
            return advance();
        }
        for (int i = 1; i <= kInboxes; ++i) {
            if (cur_exit(i)) return true;
        }
        return false;
    }

    bool failed() const { return !error_.empty(); }
    const std::string& error() const { return error_; }

private:
    std::map<std::string, std::string> addresses() const { return {{"a", addr_.at(1)}, {"b", addr_.at(2)}}; }

    // What the supervisor asks of the runner: a Start is a new process (an older one still alive is stale).
    void take(const HookEvents& ev) {
        for (const HookAction& a : ev.actions) {
            const int i = a.inbox == "a" ? 1 : 2;
            if (a.kind != HookAction::Kind::Start) continue;
            if (cur_[i].alive) stale_[i].push_back(cur_[i].generation);
            cur_[i] = Proc{a.generation, true};
            claimed_[i] = false;
        }
    }

    bool fail(const std::string& why) {
        if (error_.empty()) error_ = why;
        return false;
    }

    HookFault fault_;
    FlakyStore bus_store_;
    MemoryStoreBackend bridge_store_;
    ManualClock clock_{1'796'000'000'000ull};
    BuiltinSecretScanner scanner_;
    NullWakeSink sink_;
    std::unique_ptr<BusEngine> bus_;
    std::unique_ptr<OutsideBridge> bridge_;
    std::unique_ptr<BusHooks> hooks_;
    bool ok_ = false;

    std::map<int, std::string> addr_;
    std::map<int, Proc> cur_{{1, {}}, {2, {}}};
    std::map<int, std::vector<std::uint64_t>> stale_{{1, {}}, {2, {}}};
    std::map<int, bool> claimed_{{1, false}, {2, false}};
    bool mark_ok_ = true;
    std::set<int> published_, handling_, acked_;
    std::uint64_t now_ = 0;
    bool released_ = false;
    bool wasted_ = false;
    int crashes_ = 0;
    int store_fails_ = 0;
    int readdresses_ = 0;
    int too_olds_ = 0;
    int mark_flips_ = 0;
    std::string error_;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 1;
    HookFault fault = HookFault::None;
    if (args.faulty == "ackwithoutcommit") fault = HookFault::AckWithoutCommit;
    else if (args.faulty == "restartatonce") fault = HookFault::RestartAtOnce;
    else if (args.faulty == "rehookwhilerefused") fault = HookFault::RehookWhileRefused;
    else if (args.faulty == "startwhilerunning") fault = HookFault::StartWhileRunning;
    else if (args.faulty == "releasenokill") fault = HookFault::ReleaseNoKill;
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

    // An opening every walk takes, so that each hazard the reversed witnesses name is met on every seed: a delivery
    // the store refuses (ack without commit, start while running), the hook's end after it (restart at once), its
    // claim on the next hook (rehook while refused), and, at the end (the drain), a release waited out to the kill
    // (release no kill). Also a crash between a commit and its acknowledgement, a parked hook, a mark missing and an
    // address change. A faulty walk may leave the model inside the opening and then go on at random.
    auto step = [&](bool took, const char* what) {
        if (!took || w.failed()) {
            if (!args.faulty.empty() && !w.failed()) return false;
            std::fprintf(stderr, "walk: the opening step %s was not taken (%s)\n", what, w.error().c_str());
            std::exit(1);
        }
        records.push_back(w.record());
        return true;
    };
    [&] {
        if (!step(w.tick(), "start a and b") || !step(w.claim(1), "claim a") || !step(w.publish(1), "publish 1") ||
            !step(w.deliver(1, true), "deliver 1") || !step(w.crash(), "crash before its ack") ||
            !step(w.tick(), "start again") || !step(w.deliver(1, true), "deliver 1 again") ||
            !step(w.ack_in(1), "ack 1")) {
            return;
        }
        if (!step(w.publish(3), "publish 3") || !step(w.deliver(3, false), "deliver 3, the store refuses") ||
            !step(w.cur_exit(1), "a ends after the refusal") || !step(w.advance(), "wait 1") ||
            !step(w.tick(), "start a again") || !step(w.claim(1), "claim a, held") ||
            !step(w.deliver(3, true), "deliver 3") || !step(w.ack_in(3), "ack 3")) {
            return;
        }
        (void)(step(w.too_old(2), "b too old") && step(w.cur_exit(2), "b ends, parked") &&
               step(w.unpark(2), "unpark b") && step(w.tick(), "start b") && step(w.mark_flip(), "mark missing") &&
               step(w.readdress(2), "b's address changes") && step(w.cur_exit(2), "b released") &&
               step(w.tick(), "b not started without the mark") && step(w.mark_flip(), "mark back") &&
               step(w.advance(), "wait") && step(w.advance(), "wait") && step(w.tick(), "start b"));
    }();

    // Each step picks a kind of action, then an instance of it; a pick not enabled now is tried again.
    int guard = 0;
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        if (++guard > args.steps * 1000) {
            std::fprintf(stderr, "the walk found no enabled step\n");
            return 1;
        }
        const int i = 1 + static_cast<int>(rnd.below(kInboxes));
        const int m = 1 + static_cast<int>(rnd.below(kMsgs));
        bool took = false;
        switch (rnd.below(14)) {
            case 0: took = w.advance(); break;
            case 1:
            case 2: took = w.tick(); break;
            case 3: took = rnd.below(3) == 0 && w.cur_exit(i); break;
            case 4: took = w.stale_exit(i); break;
            case 5: took = w.claim(i); break;
            case 6: took = rnd.below(8) == 0 && w.too_old(i); break;
            case 7: took = rnd.below(3) == 0 && w.publish(m); break;
            case 8:
            case 9: took = w.deliver(m, rnd.below(4) != 0); break;
            case 10: took = w.ack_in(m); break;
            case 11: took = w.unpark(i); break;
            case 12: {
                switch (rnd.below(3)) {
                    case 0: took = rnd.below(4) == 0 && w.readdress(i); break;
                    case 1: took = rnd.below(4) == 0 && w.mark_flip(); break;
                    default: took = rnd.below(6) == 0 && w.crash(); break;
                }
                break;
            }
            default: took = w.deliver(m, true); break;
        }
        if (w.failed()) {
            std::fprintf(stderr, "walk: %s\n", w.error().c_str());
            return 1;
        }
        if (took) records.push_back(w.record());
    }
    for (int n = 0; !w.drained(); ++n) {
        const bool took = n <= kDrainBound && w.drain_step();
        if (w.failed()) {
            std::fprintf(stderr, "walk: %s\n", w.error().c_str());
            return 1;
        }
        if (!took) {
            // A faulty supervisor may never drain (a hook it forgot); its records have left the model already.
            if (!args.faulty.empty()) break;
            std::fprintf(stderr, "walk: could not drain\n");
            return 1;
        }
        records.push_back(w.record());
    }

    std::string defs = "TraceInboxes == 1.." + std::to_string(kInboxes) + "\nTraceMsgs == 1.." +
                       std::to_string(kMsgs) +
                       "\nTraceInboxOf == " + tuple_lit(kMsgs, [](int m) { return std::to_string(inbox_of(m)); }) +
                       "\nTraceMaxTime == " + std::to_string(kMaxTime) +
                       "\nTraceRetry == " + std::to_string(kTiming.retry_ms) +
                       "\nTraceFirst == " + std::to_string(kTiming.refused_first_ms) +
                       "\nTraceCap == " + std::to_string(kTiming.refused_cap_ms) +
                       "\nTraceReleaseWait == " + std::to_string(kTiming.release_wait_ms) +
                       "\nTraceMaxCrashes == " + std::to_string(kMaxCrashes) +
                       "\nTraceMaxStoreFails == " + std::to_string(kMaxStoreFails) +
                       "\nTraceMaxReaddress == " + std::to_string(kMaxReaddress) +
                       "\nTraceMaxTooOld == " + std::to_string(kMaxTooOld) +
                       "\nTraceMaxMarkFlips == " + std::to_string(kMaxMarkFlips) + "\n";
    return walk::write(args.out, "BusHooksTraceData", records, defs) ? 0 : 1;
}
