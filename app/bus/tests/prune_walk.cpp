// Swap row 3.1, part 3: the bus's prune bound to its model. A seeded random walk of the real BusEngine (send,
// dispatch_all, confirm_vendor_turn, archive_session, restore_session, schedule, tick over a keyed MemoryStoreBackend), written as
// AppBusPruneTraceData.tla for TLC to check against app/bus/models/AppBusPrune.tla through AppBusPruneTrace.tla.
//
//   app_bus_prune_walk <seed> <steps> <out.tla> [--faulty-prunelive | --faulty-prunecurrent |
//                                              --faulty-pruneaside | --faulty-strandunknown]
//
// prunelive: BusFault::PruneLive (a prune also takes the taken mail of an archived session). prunecurrent:
// BusFault::PruneCurrent (a prune drops the fired mark a waiting wake holds, so it fires again). pruneaside:
// BusFault::PruneAsideMark (a prune drops the mark of a wake set aside). strandunknown: BusFault::StrandUnknown (mail a
// closed session may have had stays with it, and no AI is told). Each faulty walk
// must be rejected (Matches is violated: the code's state leaves the model's).
//
// How the code's state reads as the model's. Two AIs, "a" and "b", open three sessions each: model sessions 1 to 3
// are a's, 4 to 6 b's, in opening order. Mail goes to the other AI by name (its continuing session), from a live
// session or, one send in four, from no session (from_ai only, as nexus or a bridge sends): model sender 0. A message
// is the model's 1..MaxMsgs in sending order; its stage is its stored stage, "pruned" once the store no longer holds
// it. Each wake is a one-shot an AI sets for itself five minutes out, and each timer one it sets every five minutes;
// every tick moves the clock five minutes first, so every set wake and every timer is due. A wake reads "none" before
// it is set, "gone" once the store no longer holds it, "set" while no occurrence of it is stored, else its
// occurrence's stage (queued: "waiting", TakenPending: "pending", Delivered: "given"); its mark is whether
// fired_occurrences holds "<id>@...". A timer's occurrence index is 1 for its first due time and one more per period:
// tdue is its wake's due time as an index, tmark the indexes of its marks, tout_idx the last occurrence it fired and
// tout that occurrence's stage while it waits ("none" once given or pruned). The sink leaves every delivery waiting
// for confirmation, so taking and delivering are separate steps. At every second close of a session with taken mail the
// sink says its driver may have had it, which makes that mail unknown; an AI is told of it by a notice, or beside its
// next mail, by turns (`told`).
//
// Twice, a fired wake's record is rewritten as a newer build's (the header's version raised), and the bus's next load
// sets it aside; some ticks later its own bytes are put back and it is revived. A wake set aside reads as before it,
// its record found in bus.quarantine instead (the model's `aside`).
//
// An unfaulted walk that never sets a fired wake aside across a tick, never prunes a message or a mark, never gives a timer occurrence, or never loads a closed session with mail pruned, proves nothing; it
// exits 3.
#include "bus.h"
#include "walk.h"

#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

constexpr int kSessions = 6;
constexpr std::size_t kMaxMsgs = 40;
constexpr int kWakes = 4;
constexpr int kTimers = 2;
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
    // Whether a closing session's driver may have had its mail. An occurrence ("<wake>@<due>") waits on, as it did.
    bool unsure = false;
    unsigned asked = 0;
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string& id) override {
        return unsure && id.find('@') == std::string::npos ? ReconcileProbe::MayHaveAccepted : ReconcileProbe::StillPending;
    }
    bool tell(std::uint64_t, const std::string&, const std::string&) override { return ++asked % 2 == 1; }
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
    std::set<int> aside;
    std::set<int> told;
    std::vector<bool> tset = std::vector<bool>(kTimers, false);
    std::vector<int> tdue = std::vector<int>(kTimers, 1);
    std::vector<std::string> tout = std::vector<std::string>(kTimers, "none");
    std::vector<int> tout_idx = std::vector<int>(kTimers, 0);
    std::vector<std::set<int>> tmark = std::vector<std::set<int>>(kTimers);
};

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "prunelive" && args.faulty != "prunecurrent" &&
        args.faulty != "pruneaside" && args.faulty != "strandunknown") {
        std::fprintf(stderr, "unknown fault %s (prunelive, prunecurrent, pruneaside, strandunknown)\n", args.faulty.c_str());
        return 2;
    }

    MemoryStoreBackend store;
    ManualClock clock(1'796'300'000'000ull);
    BuiltinSecretScanner scanner;
    PendingSink sink;
    BusEngine bus(store, clock, scanner, sink);
    if (args.faulty == "prunelive") bus.set_fault_for_test(BusFault::PruneLive);
    if (args.faulty == "prunecurrent") bus.set_fault_for_test(BusFault::PruneCurrent);
    if (args.faulty == "pruneaside") bus.set_fault_for_test(BusFault::PruneAsideMark);
    if (args.faulty == "strandunknown") bus.set_fault_for_test(BusFault::StrandUnknown);
    if (!bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok || !bus.add_ai("a").ok || !bus.add_ai("b").ok) {
        return 1;
    }
    std::vector<std::uint64_t> real(kSessions + 1, 0);  // model session -> bus session id
    std::map<std::uint64_t, int> model_of;
    for (int s = 1; s <= kSessions; ++s) {
        if (!bus.open_session(s <= kSessions / 2 ? "a" : "b", real[s], {}, "local", true).ok) {
            return 1;
        }
        model_of[real[s]] = s;
    }
    const auto owner = [](int s) { return s <= kSessions / 2 ? std::string("a") : std::string("b"); };

    std::vector<std::string> msg_ids;   // model message - 1 -> message id
    std::vector<int> last_to;           // the recipient last seen, kept once the message is pruned
    std::vector<int> msg_from;          // the model's sender: a session, or 0 for none
    std::vector<std::string> wake_ids;  // model wake - 1 -> wake id
    // Each wake's last state, for one whose occurrence was given and then pruned with its closed conversation while the
    // wake itself was set aside (and so not swept).
    std::vector<std::string> last_wake(kWakes, "none");
    struct Timer {
        std::string id;
        std::uint64_t start = 0;
        std::uint64_t every = 0;
        int last_idx = 0;  // the last occurrence it fired (the model's toutIdx), kept once its message is pruned
    };
    std::vector<Timer> timers;
    // An occurrence's model index: 1 for the timer's first due time, then one per period.
    const auto occ_index = [](const Timer& t, std::uint64_t due_ms) {
        return due_ms < t.start ? 0 : static_cast<int>((due_ms - t.start) / t.every) + 1;
    };
    std::size_t unknown_moved = 0;
    unsigned closes_with_taken = 0;
    std::size_t msgs_pruned = 0, marks_pruned = 0, timers_given = 0;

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
            if (it->second->stage == MessageStage::Unknown && it->second->unknown_told_to_ai) v.told.insert(static_cast<int>(i + 1));
            const auto to = model_of.find(it->second->to_session);
            last_to[i] = to == model_of.end() ? 0 : to->second;
            v.msg_to[i] = last_to[i];
        }
        for (std::size_t w = 0; w < wake_ids.size(); ++w) {
            const std::string prefix = wake_ids[w] + "@";
            bool stored = false;
            for (const auto& wk : st.wakes) stored = stored || wk.id == wake_ids[w];
            for (const auto& q : st.quarantined) {
                if (q.kind != "wake" || q.key != wake_ids[w]) continue;
                stored = true;
                v.aside.insert(static_cast<int>(w + 1));
            }
            for (const auto& occ : st.fired_occurrences) {
                if (occ.compare(0, prefix.size(), prefix) == 0) v.mark[w] = true;
            }
            if (!stored) {
                v.wake[w] = "gone";
                continue;
            }
            v.wake[w] = v.mark[w] ? last_wake[w] : "set";
            for (const auto& m : st.messages) {
                if (m.from_timer && m.id.compare(0, prefix.size(), prefix) == 0) v.wake[w] = wake_name(m.stage);
            }
            last_wake[w] = v.wake[w];
        }
        for (std::size_t t = 0; t < timers.size(); ++t) {
            Timer& tm = timers[t];
            const std::string prefix = tm.id + "@";
            for (const auto& wk : st.wakes) {
                if (wk.id != tm.id) continue;
                v.tset[t] = true;
                v.tdue[t] = occ_index(tm, wk.due_at_ms);
            }
            for (const auto& occ : st.fired_occurrences) {
                if (occ.compare(0, prefix.size(), prefix) == 0) {
                    v.tmark[t].insert(occ_index(tm, std::strtoull(occ.c_str() + prefix.size(), nullptr, 10)));
                }
            }
            const BusMessage* last = nullptr;
            for (const auto& m : st.messages) {
                if (!m.from_timer || m.id.compare(0, prefix.size(), prefix) != 0) continue;
                const int idx = occ_index(tm, std::strtoull(m.id.c_str() + prefix.size(), nullptr, 10));
                if (idx > tm.last_idx) tm.last_idx = idx;
                if (idx == tm.last_idx) last = &m;
            }
            v.tout_idx[t] = tm.last_idx;
            if (last != nullptr) {
                switch (last->stage) {
                    case MessageStage::Queued: v.tout[t] = "waiting"; break;
                    case MessageStage::TakenPending: v.tout[t] = "pending"; break;
                    case MessageStage::Delivered: v.tout[t] = "none"; break;
                    case MessageStage::Held:
                    case MessageStage::WakeFailed:
                    case MessageStage::Unknown:
                    case MessageStage::Returned:
                    case MessageStage::Refused:
                        v.tout[t] = stage_name(last->stage);
                        break;
                }
            }
        }
        return v;
    };

    std::vector<std::string> records;
    const auto record = [&](const std::string& head, const View& v, std::size_t fired) {
        std::vector<int> from_tuple(kMaxMsgs, 0);
        for (std::size_t i = 0; i < msg_from.size(); ++i) from_tuple[i] = msg_from[i];
        records.push_back(
            "[" + head + (head.empty() ? "" : ", ") +
            "arch |-> " + tuple(v.arch, [](bool b) { return walk::boolean(b); }) +
            ", msg_count |-> " + std::to_string(msg_ids.size()) +
            ", msg_to |-> " + tuple(v.msg_to, [](int t) { return std::to_string(t); }) +
            ", msg_from |-> " + tuple(from_tuple, [](int t) { return std::to_string(t); }) +
            ", stage |-> " + tuple(v.stage, quoted) +
            ", told |-> " + int_set(v.told) +
            ", wake |-> " + tuple(v.wake, quoted) +
            ", mark |-> " + tuple(v.mark, [](bool b) { return walk::boolean(b); }) +
            ", aside |-> " + int_set(v.aside) +
            ", fired |-> " + std::to_string(fired) +
            ", tset |-> " + tuple(v.tset, [](bool b) { return walk::boolean(b); }) +
            ", tdue |-> " + tuple(v.tdue, [](int d) { return std::to_string(d); }) +
            ", tout |-> " + tuple(v.tout, quoted) +
            ", tout_idx |-> " + tuple(v.tout_idx, [](int d) { return std::to_string(d); }) +
            ", tmark |-> " + tuple(v.tmark, int_set) + "]");
    };
    // The sets a dispatch or a confirmation moved from one stage to the next.
    const auto moved = [&](const View& before, const View& after, const char* from, const char* to,
                           const char* wfrom, const char* wto, const char* tfrom, const char* tto,
                           std::set<int>& msgs, std::set<int>& wakes, std::set<int>& tms) {
        for (std::size_t t = 0; t < static_cast<std::size_t>(kTimers); ++t) {
            if (before.tout[t] == tfrom && after.tout[t] == tto && before.tout_idx[t] == after.tout_idx[t]) {
                tms.insert(static_cast<int>(t + 1));
            }
        }
        for (std::size_t i = 0; i < kMaxMsgs; ++i) {
            if (before.stage[i] == from && after.stage[i] == to) msgs.insert(static_cast<int>(i + 1));
        }
        for (std::size_t w = 0; w < static_cast<std::size_t>(kWakes); ++w) {
            if (before.wake[w] == wfrom && after.wake[w] == wto) wakes.insert(static_cast<int>(w + 1));
        }
    };

    // The wake set aside now (model number, its own bytes, ticks since), and how many were.
    int aside_num = 0;
    std::string aside_bytes;
    int aside_ticks = 0;
    int asides_done = 0;
    int restores = 0;
    View now = observe();
    record("op |-> \"none\"", now, 0);
    walk::Random rng(args.seed);
    for (int step = 0; step < args.steps; ++step) {
        const unsigned pick = rng.below(22);
        const View before = now;
        // Twice, the person loads a closed session: once some of its mail has been pruned.
        if (restores < 2 && msgs_pruned != 0 && step % 40 == 39) {
            int s = 0;
            for (std::size_t i = 0; i < msg_ids.size() && s == 0; ++i) {
                const int to = before.msg_to[i];
                if (before.stage[i] == "pruned" && to != 0 && before.arch[static_cast<std::size_t>(to - 1)]) s = to;
            }
            if (s != 0) {
                if (!bus.restore_session(real[static_cast<std::size_t>(s)], owner(s)).ok) return 1;
                ++restores;
                now = observe();
                record("op |-> \"restore\", sess |-> " + std::to_string(s), now, 0);
                continue;
            }
        }
        std::vector<int> live;
        for (int s = 1; s <= kSessions; ++s) {
            if (!before.arch[static_cast<std::size_t>(s - 1)]) live.push_back(s);
        }
        std::string head = "op |-> \"none\"";
        std::size_t fired = 0;
        if (aside_num == 0 && asides_done < 2) {
            for (int w = 1; w <= static_cast<int>(wake_ids.size()) && aside_num == 0; ++w) {
                const std::string& at = before.wake[static_cast<std::size_t>(w - 1)];
                if (at == "waiting" || at == "pending" || at == "given") aside_num = w;
            }
            if (aside_num != 0) {
                const std::string& id = wake_ids[static_cast<std::size_t>(aside_num - 1)];
                KeyedSnapshot snap;
                if (!store.load_keyed(snap).ok || snap.wakes.count(id) == 0) return 1;
                aside_bytes = snap.wakes.at(id);
                if (aside_bytes.rfind("NXBUS\t2\n", 0) != 0) return 1;
                std::string newer = aside_bytes;
                newer.replace(6, 1, "3");
                KeyedDelta plant;
                plant.meta_bytes = snap.meta_bytes;
                plant.wake_puts[id] = newer;
                if (!store.commit_keyed(snap.meta_version, plant).ok || !bus.settle_set_aside().ok) return 1;
                aside_ticks = 0;
                now = observe();
                record("op |-> \"aside\", wnum |-> " + std::to_string(aside_num), now, 0);
                continue;
            }
        } else if (aside_num != 0 && aside_ticks >= 2) {
            const std::string key = "wake/" + wake_ids[static_cast<std::size_t>(aside_num - 1)];
            KeyedSnapshot snap;
            if (!store.load_keyed(snap).ok || snap.quarantine.count(key) == 0) return 1;
            KeyedDelta readable;
            readable.meta_bytes = snap.meta_bytes;
            readable.quarantine_puts[key] = aside_bytes;
            if (!store.commit_keyed(snap.meta_version, readable).ok || !bus.settle_set_aside().ok) return 1;
            now = observe();
            record("op |-> \"revive\", wnum |-> " + std::to_string(aside_num), now, 0);
            aside_num = 0;
            ++asides_done;
            continue;
        }
        if (pick < 6 && msg_ids.size() < kMaxMsgs) {
            // One send in four comes from no session (nexus or a bridge names only its AI): model sender 0.
            const bool from_none = rng.below(4) == 0;
            const int pick_live = live[rng.below(static_cast<unsigned>(live.size()))];
            const int f = from_none ? 0 : pick_live;
            SendRequest req;
            req.from_session = from_none ? 0 : real[static_cast<std::size_t>(f)];
            if (from_none) req.from_ai = owner(pick_live);
            req.to = owner(pick_live) == "a" ? "b" : "a";
            req.subject = "walk " + std::to_string(step);
            req.body = "mail";
            const SendReceipt rc = bus.send(req);
            if (rc.status.ok) {
                msg_ids.push_back(rc.message_id);
                last_to.push_back(0);
                msg_from.push_back(f);
                now = observe();
                head = "op |-> \"send\", from |-> " + std::to_string(f) +
                       ", to |-> " + std::to_string(now.msg_to[msg_ids.size() - 1]);
            }
        } else if (pick < 10) {
            (void)bus.dispatch_all();
            now = observe();
            std::set<int> msgs, wakes, tms;
            moved(before, now, "queued", "pending", "waiting", "pending", "waiting", "pending", msgs, wakes, tms);
            std::set<int> tells;
            for (const int m : now.told) {
                if (before.told.count(m) == 0) tells.insert(m);
            }
            if (!msgs.empty() || !wakes.empty() || !tms.empty() || !tells.empty()) {
                head = "op |-> \"take\", msgs |-> " + int_set(msgs) + ", wakes |-> " + int_set(wakes) +
                       ", timers |-> " + int_set(tms) + ", tells |-> " + int_set(tells);
            }
        } else if (pick < 13 && !sink.open.empty()) {
            const std::size_t k = rng.below(static_cast<unsigned>(sink.open.size()));
            const Attempt a = sink.open[k];
            sink.open.erase(sink.open.begin() + static_cast<std::ptrdiff_t>(k));
            (void)bus.confirm_vendor_turn(a.session, a.attempt, "vt-walk");
            now = observe();
            std::set<int> msgs, wakes, tms;
            moved(before, now, "pending", "delivered", "pending", "given", "pending", "none", msgs, wakes, tms);
            if (!msgs.empty() || !wakes.empty() || !tms.empty()) {
                head = "op |-> \"deliver\", msgs |-> " + int_set(msgs) + ", wakes |-> " + int_set(wakes) +
                       ", timers |-> " + int_set(tms);
                timers_given += tms.size();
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
                sink.unsure = !holding.empty() && ++closes_with_taken % 2 == 1;
                if (bus.archive_session(real[static_cast<std::size_t>(s)]).ok) {
                    now = observe();
                    std::set<int> unsure;
                    for (std::size_t i = 0; i < kMaxMsgs; ++i) {
                        if (now.stage[i] != "unknown") continue;
                        if (before.stage[i] == "pending") unsure.insert(static_cast<int>(i + 1));
                        if (before.msg_to[i] == s && now.msg_to[i] != s) ++unknown_moved;
                    }
                    const BusState st = bus.snapshot();
                    int cont = 0;
                    for (const auto& ai : st.ais) {
                        if (ai.name != owner(s)) continue;
                        if (const auto it = st.continuing_sessions.find(ai.ai_uid); it != st.continuing_sessions.end()) {
                            cont = model_of.count(it->second) ? model_of.at(it->second) : 0;
                        }
                    }
                    head = "op |-> \"archive\", sess |-> " + std::to_string(s) + ", cont |-> " + std::to_string(cont) +
                           ", unsure |-> " + int_set(unsure);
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
                head = "op |-> \"schedule\", wnum |-> " + std::to_string(wake_ids.size());
            }
        } else if (pick == 16 && timers.size() < static_cast<std::size_t>(kTimers)) {
            const int f = live[rng.below(static_cast<unsigned>(live.size()))];
            ScheduleRequest req;
            req.from_session = real[static_cast<std::size_t>(f)];
            req.author_ai = owner(f);
            req.to = owner(f);
            req.subject = "timer";
            req.body = "every";
            req.every = "5m";
            req.key = "r" + std::to_string(timers.size() + 1);
            const ScheduleReceipt rc = bus.schedule(req);
            if (rc.status.ok) {
                timers.push_back(Timer{rc.id, rc.due_at_ms, rc.every_ms, 0});
                head = "op |-> \"timer\", tnum |-> " + std::to_string(timers.size());
            }
        } else if (pick >= 17) {
            clock.advance(kFiveMinutes);
            const BusState pre = bus.snapshot();
            fired = bus.tick();
            const BusState post = bus.snapshot();
            std::set<std::string> post_ids;
            for (const auto& m : post.messages) post_ids.insert(m.id);
            for (const auto& m : pre.messages) msgs_pruned += post_ids.count(m.id) ? 0 : 1;
            for (const auto& occ : pre.fired_occurrences) marks_pruned += post.fired_occurrences.count(occ) ? 0 : 1;
            head = "op |-> \"tick\"";
            if (aside_num != 0) ++aside_ticks;
        }
        now = observe();
        record(head, now, fired);
    }
    std::printf("pruned %zu messages and %zu fired marks, gave %zu timer occurrences, over %d steps\n", msgs_pruned,
                marks_pruned, timers_given, args.steps);
    if (!walk::write(args.out, "AppBusPruneTraceData", records, "")) return 1;
    if (args.faulty.empty() && unknown_moved == 0) {
        std::fprintf(stderr, "the walk never closed a session with mail it may have had: it binds nothing\n");
        return 3;
    }
    if (args.faulty.empty() && (msgs_pruned == 0 || marks_pruned == 0 || timers_given == 0 || asides_done == 0 || restores == 0)) {
        std::fprintf(stderr, "the walk never pruned a message or a mark, gave a timer occurrence, set a wake aside or loaded a closed session: it binds "
                             "nothing\n");
        return 3;
    }
    return 0;
}
