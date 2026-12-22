// Swap row 3.1, part 3: the bus's prune bound to its model. A seeded random walk of the real BusEngine (send,
// dispatch_all, confirm_vendor_turn, archive_session, schedule, tick over a keyed MemoryStoreBackend), written as
// AppBusPruneTraceData.tla for TLC to check against app/bus/models/AppBusPrune.tla through AppBusPruneTrace.tla.
//
//   app_bus_prune_walk <seed> <steps> <out.tla> [--faulty-prunelive | --faulty-prunecurrent]
//
// prunelive: BusFault::PruneLive (a prune also takes the taken mail of an archived session). prunecurrent:
// BusFault::PruneCurrent (a prune drops the fired mark a waiting wake holds, so it fires again). Each faulty walk
// must be rejected (Matches is violated: the code's state leaves the model's).
//
// How the code's state reads as the model's. Two AIs, "a" and "b", open three sessions each: model sessions 1 to 3
// are a's, 4 to 6 b's, in opening order. Mail goes from a live session to the other AI by name (its continuing
// session). A message is the model's 1..MaxMsgs in sending order; its stage is its stored stage, "pruned" once the
// store no longer holds it. Each wake is a one-shot an AI sets for itself five minutes out; every tick moves the
// clock five minutes first, so every set wake is due. A wake reads "none" before it is set, "gone" once the store no
// longer holds it, "set" while no occurrence of it is stored, else its occurrence's stage (queued: "waiting",
// TakenPending: "pending", Delivered: "given"); its mark is whether fired_occurrences holds "<id>@...". The sink
// leaves every delivery waiting for confirmation, so taking and delivering are separate steps.
//
// An unfaulted walk that never prunes a message or a mark proves nothing; it exits 3.
#include "bus.h"
#include "walk.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

constexpr int kSessions = 6;
constexpr std::size_t kMaxMsgs = 40;
constexpr int kWakes = 4;
constexpr std::uint64_t kFiveMinutes = 5ull * 60 * 1000;

struct Attempt {
    std::uint64_t session = 0;
    std::uint64_t attempt = 0;
};

class PendingSink final : public WakeSink {
public:
    std::vector<Attempt> open;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        open.push_back({req.session_id, req.expected_attempt});
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::StillPending;
    }
};

const char* stage_name(MessageStage st) {
    switch (st) {
        case MessageStage::Queued: return "queued";
        case MessageStage::Held: return "held";
        case MessageStage::TakenPending: return "pending";
        case MessageStage::Delivered: return "delivered";
        case MessageStage::WakeFailed: return "wake_failed";
        case MessageStage::Unknown: return "unknown";
        case MessageStage::Returned: return "returned";
        case MessageStage::Refused: return "refused";
    }
    return "unknown";
}

const char* wake_name(MessageStage st) {
    switch (st) {
        case MessageStage::Queued: return "waiting";
        case MessageStage::TakenPending: return "pending";
        case MessageStage::Delivered: return "given";
        case MessageStage::Held:
        case MessageStage::WakeFailed:
        case MessageStage::Unknown:
        case MessageStage::Returned:
        case MessageStage::Refused:
            return stage_name(st);
    }
    return "unknown";
}

std::string quoted(const std::string& s) { return "\"" + s + "\""; }

template <typename T, typename F>
std::string tuple(const std::vector<T>& v, F fmt) {
    std::string out = "<<";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + fmt(v[i]);
    return out + ">>";
}

std::string int_set(const std::set<int>& s) {
    std::string out = "{";
    for (int v : s) out += (out.size() > 1 ? ", " : "") + std::to_string(v);
    return out + "}";
}

// What the model sees of the code after a step.
struct View {
    std::vector<bool> arch = std::vector<bool>(kSessions, false);
    std::vector<int> msg_to = std::vector<int>(kMaxMsgs, 0);
    std::vector<std::string> stage = std::vector<std::string>(kMaxMsgs, "unused");
    std::vector<std::string> wake = std::vector<std::string>(kWakes, "none");
    std::vector<bool> mark = std::vector<bool>(kWakes, false);
};

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "prunelive" && args.faulty != "prunecurrent") {
        std::fprintf(stderr, "unknown fault %s (prunelive, prunecurrent)\n", args.faulty.c_str());
        return 2;
    }

    MemoryStoreBackend store;
    ManualClock clock(1'796'300'000'000ull);
    BuiltinSecretScanner scanner;
    PendingSink sink;
    BusEngine bus(store, clock, scanner, sink);
    if (args.faulty == "prunelive") bus.set_fault_for_test(BusFault::PruneLive);
    if (args.faulty == "prunecurrent") bus.set_fault_for_test(BusFault::PruneCurrent);
    if (!bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok || !bus.add_ai("a").ok || !bus.add_ai("b").ok) {
        return 1;
    }
    std::vector<std::uint64_t> real(kSessions + 1, 0);  // model session -> bus session id
    std::map<std::uint64_t, int> model_of;
    for (int s = 1; s <= kSessions; ++s) {
        if (!bus.open_session(s <= kSessions / 2 ? "a" : "b", real[s], "s" + std::to_string(s), "local", true).ok) {
            return 1;
        }
        model_of[real[s]] = s;
    }
    const auto owner = [](int s) { return s <= kSessions / 2 ? std::string("a") : std::string("b"); };

    std::vector<std::string> msg_ids;   // model message - 1 -> message id
    std::vector<int> last_to;           // the recipient last seen, kept once the message is pruned
    std::vector<std::string> wake_ids;  // model wake - 1 -> wake id
    std::size_t msgs_pruned = 0, marks_pruned = 0;

    const auto observe = [&]() {
        View v;
        const BusState st = bus.snapshot();
        for (const auto& s : st.sessions) {
            if (model_of.count(s.id)) v.arch[static_cast<std::size_t>(model_of.at(s.id) - 1)] = s.archived;
        }
        std::map<std::string, const BusMessage*> by_id;
        for (const auto& m : st.messages) by_id[m.id] = &m;
        for (std::size_t i = 0; i < msg_ids.size(); ++i) {
            const auto it = by_id.find(msg_ids[i]);
            if (it == by_id.end()) {
                v.stage[i] = "pruned";
                v.msg_to[i] = last_to[i];
                continue;
            }
            v.stage[i] = stage_name(it->second->stage);
            const auto to = model_of.find(it->second->to_session);
            last_to[i] = to == model_of.end() ? 0 : to->second;
            v.msg_to[i] = last_to[i];
        }
        for (std::size_t w = 0; w < wake_ids.size(); ++w) {
            const std::string prefix = wake_ids[w] + "@";
            bool stored = false;
            for (const auto& wk : st.wakes) stored = stored || wk.id == wake_ids[w];
            for (const auto& occ : st.fired_occurrences) {
                if (occ.compare(0, prefix.size(), prefix) == 0) v.mark[w] = true;
            }
            if (!stored) {
                v.wake[w] = "gone";
                continue;
            }
            v.wake[w] = "set";
            for (const auto& m : st.messages) {
                if (m.from_timer && m.id.compare(0, prefix.size(), prefix) == 0) v.wake[w] = wake_name(m.stage);
            }
        }
        return v;
    };

    std::vector<std::string> records;
    const auto record = [&](const std::string& head, const View& v, std::size_t fired) {
        records.push_back(
            "[" + head + (head.empty() ? "" : ", ") +
            "arch |-> " + tuple(v.arch, [](bool b) { return walk::boolean(b); }) +
            ", msg_count |-> " + std::to_string(msg_ids.size()) +
            ", msg_to |-> " + tuple(v.msg_to, [](int t) { return std::to_string(t); }) +
            ", stage |-> " + tuple(v.stage, quoted) +
            ", wake |-> " + tuple(v.wake, quoted) +
            ", mark |-> " + tuple(v.mark, [](bool b) { return walk::boolean(b); }) +
            ", fired |-> " + std::to_string(fired) + "]");
    };
    // The sets a dispatch or a confirmation moved from one stage to the next.
    const auto moved = [&](const View& before, const View& after, const char* from, const char* to,
                           const char* wfrom, const char* wto, std::set<int>& msgs, std::set<int>& wakes) {
        for (std::size_t i = 0; i < kMaxMsgs; ++i) {
            if (before.stage[i] == from && after.stage[i] == to) msgs.insert(static_cast<int>(i + 1));
        }
        for (std::size_t w = 0; w < static_cast<std::size_t>(kWakes); ++w) {
            if (before.wake[w] == wfrom && after.wake[w] == wto) wakes.insert(static_cast<int>(w + 1));
        }
    };

    View now = observe();
    record("op |-> \"none\"", now, 0);
    walk::Random rng(args.seed);
    for (int step = 0; step < args.steps; ++step) {
        const unsigned pick = rng.below(20);
        const View before = now;
        std::vector<int> live;
        for (int s = 1; s <= kSessions; ++s) {
            if (!before.arch[static_cast<std::size_t>(s - 1)]) live.push_back(s);
        }
        std::string head = "op |-> \"none\"";
        std::size_t fired = 0;
        if (pick < 6 && msg_ids.size() < kMaxMsgs) {
            const int f = live[rng.below(static_cast<unsigned>(live.size()))];
            SendRequest req;
            req.from_session = real[static_cast<std::size_t>(f)];
            req.to = owner(f) == "a" ? "b" : "a";
            req.subject = "walk " + std::to_string(step);
            req.body = "mail";
            const SendReceipt rc = bus.send(req);
            if (rc.status.ok) {
                msg_ids.push_back(rc.message_id);
                last_to.push_back(0);
                now = observe();
                head = "op |-> \"send\", from |-> " + std::to_string(f) +
                       ", to |-> " + std::to_string(now.msg_to[msg_ids.size() - 1]);
            }
        } else if (pick < 10) {
            (void)bus.dispatch_all();
            now = observe();
            std::set<int> msgs, wakes;
            moved(before, now, "queued", "pending", "waiting", "pending", msgs, wakes);
            if (!msgs.empty() || !wakes.empty()) {
                head = "op |-> \"take\", msgs |-> " + int_set(msgs) + ", wakes |-> " + int_set(wakes);
            }
        } else if (pick < 13 && !sink.open.empty()) {
            const std::size_t k = rng.below(static_cast<unsigned>(sink.open.size()));
            const Attempt a = sink.open[k];
            sink.open.erase(sink.open.begin() + static_cast<std::ptrdiff_t>(k));
            (void)bus.confirm_vendor_turn(a.session, a.attempt, "vt-walk");
            now = observe();
            std::set<int> msgs, wakes;
            moved(before, now, "pending", "delivered", "pending", "given", msgs, wakes);
            if (!msgs.empty() || !wakes.empty()) {
                head = "op |-> \"deliver\", msgs |-> " + int_set(msgs) + ", wakes |-> " + int_set(wakes);
            }
        } else if (pick < 15) {
            // Archive a live session whose AI keeps another; first one holding taken mail, where the prune's rule
            // matters most, else (late in the walk) any.
            std::vector<int> any, holding;
            for (int s : live) {
                int same = 0;
                for (int o : live) same += owner(o) == owner(s) ? 1 : 0;
                if (same < 2) continue;
                any.push_back(s);
                for (std::size_t i = 0; i < msg_ids.size(); ++i) {
                    if (before.stage[i] == "pending" && before.msg_to[i] == s) {
                        holding.push_back(s);
                        break;
                    }
                }
            }
            const std::vector<int>& from = !holding.empty() ? holding : any;
            if (!from.empty() && (!holding.empty() || step > args.steps / 2)) {
                const int s = from[rng.below(static_cast<unsigned>(from.size()))];
                if (bus.archive_session(real[static_cast<std::size_t>(s)]).ok) {
                    now = observe();
                    const BusState st = bus.snapshot();
                    int cont = 0;
                    for (const auto& ai : st.ais) {
                        if (ai.name != owner(s)) continue;
                        if (const auto it = st.continuing_sessions.find(ai.ai_uid); it != st.continuing_sessions.end()) {
                            cont = model_of.count(it->second) ? model_of.at(it->second) : 0;
                        }
                    }
                    head = "op |-> \"archive\", sess |-> " + std::to_string(s) + ", cont |-> " + std::to_string(cont);
                }
            }
        } else if (pick < 16 && wake_ids.size() < static_cast<std::size_t>(kWakes)) {
            const int f = live[rng.below(static_cast<unsigned>(live.size()))];
            ScheduleRequest req;
            req.from_session = real[static_cast<std::size_t>(f)];
            req.author_ai = owner(f);
            req.to = owner(f);
            req.subject = "wake";
            req.body = "self";
            req.in = "5m";
            const ScheduleReceipt rc = bus.schedule(req);
            if (rc.status.ok) {
                wake_ids.push_back(rc.id);
                head = "op |-> \"schedule\", wake |-> " + std::to_string(wake_ids.size());
            }
        } else if (pick >= 16) {
            clock.advance(kFiveMinutes);
            const BusState pre = bus.snapshot();
            fired = bus.tick();
            const BusState post = bus.snapshot();
            std::set<std::string> post_ids;
            for (const auto& m : post.messages) post_ids.insert(m.id);
            for (const auto& m : pre.messages) msgs_pruned += post_ids.count(m.id) ? 0 : 1;
            for (const auto& occ : pre.fired_occurrences) marks_pruned += post.fired_occurrences.count(occ) ? 0 : 1;
            head = "op |-> \"tick\"";
        }
        now = observe();
        record(head, now, fired);
    }
    std::printf("pruned %zu messages and %zu fired marks over %d steps\n", msgs_pruned, marks_pruned, args.steps);
    if (!walk::write(args.out, "AppBusPruneTraceData", records, "")) return 1;
    if (args.faulty.empty() && (msgs_pruned == 0 || marks_pruned == 0)) {
        std::fprintf(stderr, "the walk never pruned a message or a mark: it binds nothing\n");
        return 3;
    }
    return 0;
}
