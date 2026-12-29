#include "bus.h"
#include "walk.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

// The walk's store: MemoryStoreBackend (final, so wrapped), which refuses its next commit once armed. Row 3.8: the
// sink arms it inside deliver(), so the commit refused is the delivery's finish (AppBus.tla FinishFailsSet).
class WalkStore final : public StoreBackend {
public:
    MemoryStoreBackend data;
    bool fail_next = false;

    Status load(StoredState& out) override { return data.load(out); }
    Status commit(std::uint64_t expected_version, const StoredState& next) override {
        if (take_fault()) return Status::Refused("write_failed", "walk: the store refused this commit");
        return data.commit(expected_version, next);
    }
    bool supports_keyed() const override { return data.supports_keyed(); }
    bool peek_keyed_version(std::uint64_t& out_version) const override { return data.peek_keyed_version(out_version); }
    Status load_keyed(KeyedSnapshot& out) override { return data.load_keyed(out); }
    Status commit_keyed(std::uint64_t expected_meta_version, const KeyedDelta& delta) override {
        if (take_fault()) return Status::Refused("write_failed", "walk: the store refused this commit");
        return data.commit_keyed(expected_meta_version, delta);
    }
    // As the engine's backend: the version a commit made is told, so the bus keeps what it wrote decoded (row 3.1).
    std::uint64_t outside_generation() const override { return data.outside_generation(); }
    Status commit_keyed_versioned(std::uint64_t expected_meta_version, const KeyedDelta& delta,
                                  std::uint64_t& new_meta_version) override {
        new_meta_version = 0;
        if (take_fault()) return Status::Refused("write_failed", "walk: the store refused this commit");
        return data.commit_keyed_versioned(expected_meta_version, delta, new_meta_version);
    }

private:
    bool take_fault() {
        if (!fail_next) return false;
        fail_next = false;
        return true;
    }
};

// The walk's driver. Row 3.8 (BUS-1 restart half): the turn it takes is on its record with the bus attempt (as
// app/drivers/bus_given.h stores it with the session record), and the record outlives a restart of the bus; the probe
// answers from that record, as app/engine/bus_wake_sink.cpp does. by_liveness is the probe of before (the driver is
// down after a restart, so it never had it), for --faulty-probebyliveness.
class WalkWakeSink final : public WakeSink {
public:
    enum class Mode { DispatchedPending, AcceptSync, FailStart };
    Mode mode = Mode::DispatchedPending;
    bool by_liveness = false;
    bool as_proof = false;  // --faulty-evidenceisproof: the record's naming the attempt taken as proof it was given
    std::map<std::uint64_t, std::uint64_t> record;  // bus session -> the attempt the driver's record holds
    WalkStore* refuse_finish = nullptr;  // armed: the finish commit after this delivery is refused

    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        if (mode == Mode::AcceptSync) {
            record[req.session_id] = req.expected_attempt;
            if (refuse_finish != nullptr) refuse_finish->fail_next = true;
            refuse_finish = nullptr;
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt-sync", {}};
        }
        if (mode == Mode::FailStart) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::FailedStart, {}, "simulated start failure"};
        }
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
    }

    ReconcileProbe probe_attempt(std::uint64_t session_id, std::uint64_t attempt, const std::string&) override {
        if (by_liveness) return ReconcileProbe::ConfirmedNotAccepted;
        const auto it = record.find(session_id);
        if (it == record.end() || it->second != attempt) return ReconcileProbe::ConfirmedNotAccepted;
        return as_proof ? ReconcileProbe::ConfirmedAccepted : ReconcileProbe::MayHaveAccepted;
    }
};

// Row 3.8 (BUS-9): a backend over the walk's store whose armed commit lands and then answers store_uncertain, as
// A2StoreBusBackend does when the store's final directory sync fails (the batch is durable, the outcome unknown).
class UncertainBackend final : public StoreBackend {
public:
    explicit UncertainBackend(StoreBackend& inner) : inner_(inner) {}
    bool uncertain_next = false;

    Status load(StoredState& out) override { return inner_.load(out); }
    Status commit(std::uint64_t expected_version, const StoredState& next) override {
        return landed(inner_.commit(expected_version, next));
    }
    bool supports_keyed() const override { return inner_.supports_keyed(); }
    bool peek_keyed_version(std::uint64_t& out_version) const override { return inner_.peek_keyed_version(out_version); }
    Status load_keyed(KeyedSnapshot& out) override { return inner_.load_keyed(out); }
    Status commit_keyed(std::uint64_t expected_meta_version, const KeyedDelta& delta) override {
        return landed(inner_.commit_keyed(expected_meta_version, delta));
    }
    std::uint64_t outside_generation() const override { return inner_.outside_generation(); }
    Status commit_keyed_versioned(std::uint64_t expected_meta_version, const KeyedDelta& delta,
                                  std::uint64_t& new_meta_version) override {
        return landed(inner_.commit_keyed_versioned(expected_meta_version, delta, new_meta_version));
    }

private:
    Status landed(Status st) {
        if (!st.ok || !uncertain_next) return st;
        uncertain_next = false;
        return Status::Refused(kStoreUncertain, "walk: commit landed, outcome reported uncertain");
    }
    StoreBackend& inner_;
};

const char* stage_str(MessageStage st) {
    switch (st) {
        case MessageStage::Queued: return "queued";
        case MessageStage::Held: return "held";
        case MessageStage::TakenPending: return "pending";
        case MessageStage::Delivered: return "delivered";
        case MessageStage::WakeFailed: return "wake_failed";
        case MessageStage::Unknown: return "unknown";
        case MessageStage::Returned: return "returned";
        case MessageStage::Refused: return "refused";
        default: return "lost";
    }
}

const char* duty_str(Duty d) {
    switch (d) {
        case Duty::On: return "on";
        case Duty::Available: return "available";
        case Duty::Off: return "off";
    }
    return "on";
}

std::string set_literal(const std::vector<int>& vals) {
    std::string out = "{";
    for (std::size_t i = 0; i < vals.size(); ++i) {
        if (i > 0) out += ", ";
        out += std::to_string(vals[i]);
    }
    out += "}";
    return out;
}

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 1;

    WalkStore store;
    store.data.set_legacy_mode(true);
    UncertainBackend backend(store);
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    WalkWakeSink sink;
    sink.by_liveness = args.faulty == "probebyliveness";
    sink.as_proof = args.faulty == "evidenceisproof";

    auto make_engine = [&](bool reset_fault) {
        auto eng = std::make_unique<BusEngine>(backend, clock, scanner, sink);
        if (!reset_fault && args.faulty == "silentlylost") eng->set_fault_for_test(BusFault::SilentlyLost);
        if (!reset_fault && args.faulty == "midturnavailable") eng->set_fault_for_test(BusFault::MidTurnAvailable);
        if (!reset_fault && args.faulty == "deliverwhileoff") eng->set_fault_for_test(BusFault::DeliverWhileOff);
        if (!reset_fault && args.faulty == "stackscheduled") eng->set_fault_for_test(BusFault::StackScheduled);
        if (!reset_fault && args.faulty == "migratedrop") eng->set_fault_for_test(BusFault::MigrateDrop);
        if (!reset_fault && args.faulty == "finishforget") eng->set_fault_for_test(BusFault::FinishForget);
        if (!reset_fault && args.faulty == "dispatchbehind") eng->set_fault_for_test(BusFault::DispatchBehind);
        if (!reset_fault && args.faulty == "skipnotice") eng->set_fault_for_test(BusFault::SkipAsideNotice);
        return eng;
    };

    auto engine = make_engine(false);
    if (!engine->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4", "0000000000000001").ok) return 1;
    if (!engine->add_ai("a").ok) return 1;
    if (!engine->add_ai("b").ok) return 1;
    std::uint64_t s1 = 0, s2 = 0;
    if (!engine->open_session("a", s1, {}, "local", true).ok) return 1;
    if (!engine->open_session("b", s2, {}, "local", false).ok) return 1;
    // Tabs {3, 4}: two more sessions of a, without mail, that the walk closes (AppBus CloseTab).
    std::uint64_t t3 = 0, t4 = 0;
    if (!engine->open_session("a", t3, "tab3").ok || t3 != 3) return 1;
    if (!engine->open_session("a", t4, {}).ok || t4 != 4) return 1;

    walk::Random rng(args.seed);
    std::vector<std::string> msg_ids;
    bool turn_open[3]{false, false, false};
    std::vector<std::string> note_names = {"n1", "n2", "n3", "n4", "n5", "n6", "n7", "n8"};
    std::map<std::string, std::string> real_note_id;

    // Set aside (AppBus SetAside, NoticeAside, Revive): the message whose record is set aside now, its own bytes
    // (what a build that can read it restores), and the ids whose move the engine's notice step was told of.
    std::string aside_id;
    std::string aside_bytes;
    int aside_index = 0;
    int asides_done = 0;
    int revives_done = 0;
    std::set<std::string> told_ids;

    std::vector<std::string> records;
    auto snapshot_rec = [&](std::string op, bool obs, int sess = 0, std::vector<int> msgs = {},
                            std::string ai = "a", std::string duty_val = "on",
                            std::string key_val = "k1", std::string note_val = "none",
                            std::string override_stage = {}, int tab = 0) {
        const BusState st = engine->snapshot();
        auto find_msg_stage = [&](int m_index) -> std::string {
            if (!override_stage.empty()) return override_stage;
            if (m_index <= 0 || static_cast<std::size_t>(m_index) > msg_ids.size()) return "unused";
            const std::string& mid = msg_ids[static_cast<std::size_t>(m_index) - 1];
            for (const auto& m : st.messages) {
                if (m.id == mid) return stage_str(m.stage);
            }
            for (const auto& q : st.quarantined) {
                if (q.kind == "msg" && q.key == mid) return "set_aside";
            }
            return "lost";
        };
        // Set-aside messages are still sent messages (AppBus msgCount counts them), kept under bus.quarantine.
        std::size_t aside = 0, told = 0;
        for (const auto& q : st.quarantined) {
            if (q.kind != "msg") continue;
            ++aside;
            if (told_ids.count(q.key) != 0) ++told;
        }
        const Duty da = st.presences.count("a") ? st.presences.at("a").duty : Duty::On;
        const Duty db = st.presences.count("b") ? st.presences.at("b").duty : Duty::On;
        std::size_t sa = 0, sb = 0;
        for (const auto& w : st.wakes) {
            if (w.author_ai == "a" && w.key == "k1") ++sa;
            if (w.author_ai == "b" && w.key == "k1") ++sb;
        }
        bool arch3 = false, arch4 = false;
        for (const auto& se : st.sessions) {
            if (se.id == t3) arch3 = se.archived;
            if (se.id == t4) arch4 = se.archived;
        }
        std::size_t takers = 0;
        if (note_val != "none" && real_note_id.count(note_val)) {
            const std::string& rid = real_note_id.at(note_val);
            for (const auto& bn : st.board) {
                if (bn.id == rid && !bn.taken_by.empty()) takers = 1;
            }
        }
        const std::string rep_stage = msgs.empty() ? "unused" : find_msg_stage(msgs.front());
        char buf[2048];
        std::snprintf(buf, sizeof(buf),
                      "[op |-> \"%s\", observed |-> %s, sess |-> %d, msgs |-> %s, ai |-> \"%s\", "
                      "duty |-> \"%s\", key |-> \"%s\", note |-> \"%s\", "
                      "msg_count |-> %zu, msg_stage |-> \"%s\", duty_a |-> \"%s\", duty_b |-> \"%s\", "
                      "turn_1 |-> %s, turn_2 |-> %s, sched_a |-> %zu, sched_b |-> %zu, takers |-> %zu, "
                      "tab |-> %d, arch_3 |-> %s, arch_4 |-> %s, legacy_blob |-> %s, aside |-> %zu, told |-> %zu]",
                      op.c_str(), walk::boolean(obs).c_str(), sess, set_literal(msgs).c_str(), ai.c_str(),
                      duty_val.c_str(), key_val.c_str(), note_val.c_str(),
                      st.messages.size() + aside, rep_stage.c_str(),
                      duty_str(da), duty_str(db),
                      walk::boolean(turn_open[1]).c_str(), walk::boolean(turn_open[2]).c_str(),
                      sa, sb, takers, tab, walk::boolean(arch3).c_str(), walk::boolean(arch4).c_str(),
                      walk::boolean(store.data.has_legacy_blob()).c_str(), aside, told);
        records.emplace_back(buf);
    };

    // A dispatch that answers ok and takes nothing is right for one reason only: the session still holds a batch
    // taken and not yet confirmed, and the engine keeps the next batch behind it (dispatch_session: "Keep each
    // session's next batch behind its unconfirmed batch"; bus_test's "FIFO newer batch waits behind pending
    // delivery"). The engine then asks the sink nothing, so there is no dispatch, delivery or wake failure to
    // record. Any other dispatch that takes nothing, or takes another number of messages than the walk is about to
    // name (a hold, a skipped timer, a dispatch that has stopped taking), ends the walk here, by name: Matches
    // reads only the stages of the messages a record names, so a walk that silently recorded no dispatch would
    // still pass. `before` is the snapshot the step chose its messages from.
    enum class Took { Batch, NothingBehindUnconfirmed, Wrong };
    auto dispatch_took = [&](const BusState& before, std::uint64_t sid, const DispatchReport& dr,
                             std::size_t named) -> Took {
        if (dr.attempted_messages == named) return Took::Batch;
        std::size_t queued = 0, failed = 0, pending = 0, held = 0;
        for (const auto& m : before.messages) {
            if (m.to_session != sid) continue;
            if (m.stage == MessageStage::Queued) ++queued;
            if (m.stage == MessageStage::WakeFailed) ++failed;
            if (m.stage == MessageStage::TakenPending) ++pending;
            if (m.stage == MessageStage::Held) ++held;
        }
        if (dr.attempted_messages == 0 && dr.status.ok && pending > 0) return Took::NothingBehindUnconfirmed;
        const std::string owner = (sid == s1) ? "a" : "b";
        const Duty d = before.presences.count(owner) ? before.presences.at(owner).duty : Duty::On;
        std::fprintf(stderr,
                     "app_bus_walk: seed %u: dispatch of session %llu took %zu of the %zu messages the walk named "
                     "(status %s %s), and no unconfirmed batch explains it: the session held %zu queued, %zu "
                     "wake_failed, %zu pending, %zu held; duty %s, turn %s\n",
                     static_cast<unsigned>(args.seed), static_cast<unsigned long long>(sid), dr.attempted_messages,
                     named, dr.status.ok ? "ok" : "refused", dr.status.code.c_str(), queued, failed, pending, held,
                     duty_str(d), turn_open[sid] ? "open" : "closed");
        return Took::Wrong;
    };

    snapshot_rec("init", true);
    bool fault_fired = false;   // silentlylost: its failed start was made, so the step is not tried again
    bool fault_reached = false; // any faulty walk: the fault it is named for happened
    // Row 3.8: every second accepted delivery has its finish commit refused (off the random stream). The batch is
    // then kept by the bus, and the step after records it through the tab's next dispatch.
    unsigned accepted_deliveries = 0;
    std::uint64_t kept_sid = 0;
    std::vector<int> kept;
    // Row 3.8 (BUS-1 restart half): the first, third, ... refused finish is followed by a restart (off the random
    // stream) when the kept batch is the only one taken: the kept answer is lost with the engine, and recovery asks
    // the probe, which answers from the driver's record that the driver may have had it (tab 1, authoritative; tab 2 is
    // never probed): mark_unknown on both. At odd seeds the delivery before such a restart stands for a line never written
    // (give_cut: the driver's record names the attempt, and nothing was sent), which the bus cannot tell from the other,
    // so it must answer the same. The others are recorded by the tab's next dispatch, as before.
    unsigned refused_finishes = 0;
    unsigned kept_restarts[3]{0, 0, 0};  // by tab
    unsigned gives_cut = 0;
    // No message but these is taken and unconfirmed.
    const auto only_taken = [](const BusState& s, const std::vector<int>& these) {
        return std::none_of(s.messages.begin(), s.messages.end(), [&](const BusMessage& m) {
            return m.stage == MessageStage::TakenPending &&
                   std::find(these.begin(), these.end(), static_cast<int>(m.seq)) == these.end();
        });
    };

    for (int step = 0; step < args.steps; ++step) {
        clock.advance(1000);
        const BusState st = engine->snapshot();

        // The step after a refused finish: the store writes again, and the tab's next dispatch first records the
        // kept answer (RecordFinishSet), then takes what waits for the tab as any dispatch does. Under
        // --faulty-finishforget the answer was forgotten: the batch stays pending and Matches refuses the record.
        // (Not under --faulty-finishforget, whose fault is in the recording path below.)
        if (!kept.empty() && refused_finishes % 2 == 1 && args.faulty != "finishforget") {
            if (only_taken(st, kept)) {
                const std::uint64_t sid = kept_sid;
                engine = make_engine(false);
                turn_open[1] = false;
                turn_open[2] = false;
                if (!engine->simulate_restart_recovery().ok) return 1;
                // Crash and the reconcile are one call here; the crash's own stages are the model's, not observed.
                snapshot_rec("crash", false);
                snapshot_rec("mark_unknown", true, static_cast<int>(sid), kept);
                if (sid == s1 && (args.faulty == "probebyliveness" || args.faulty == "evidenceisproof")) {
                    fault_reached = true;
                }
                ++kept_restarts[sid];
                kept.clear();
                continue;
            }
        }
        if (!kept.empty()) {
            const std::uint64_t sid = kept_sid;
            const std::string owner_ai = (sid == s1) ? "a" : "b";
            const Duty d = st.presences.count(owner_ai) ? st.presences.at(owner_ai).duty : Duty::On;
            std::vector<int> eligible;
            if (d != Duty::Off && !(d == Duty::Available && turn_open[sid])) {
                for (const auto& m : st.messages) {
                    if (m.to_session == sid &&
                        (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed)) {
                        eligible.push_back(static_cast<int>(m.seq));
                    }
                }
            }
            sink.mode = WalkWakeSink::Mode::AcceptSync;
            const DispatchReport dr = engine->dispatch_session(sid);
            if (!dr.status.ok) return 1;
            snapshot_rec("record_finish", true, static_cast<int>(sid), kept);
            if (args.faulty == "finishforget") fault_reached = true;
            if (dr.attempted_messages != 0) {
                if (dr.attempted_messages != eligible.size()) {
                    std::fprintf(stderr, "app_bus_walk: seed %u: the dispatch after a recorded finish took %zu of %zu\n",
                                 static_cast<unsigned>(args.seed), dr.attempted_messages, eligible.size());
                    return 1;
                }
                turn_open[sid] = true;
                engine->on_driver_state(sid, DriverSessionState{true, true, 0, clock.now_ms(), false, false});
                snapshot_rec("dispatch", false, static_cast<int>(sid), eligible, owner_ai, "on", "k1", "none", "pending");
                snapshot_rec("deliver", true, static_cast<int>(sid), eligible);
            } else if (!eligible.empty() && args.faulty != "finishforget") {
                std::fprintf(stderr, "app_bus_walk: seed %u: the tab was held after its finish was recorded\n",
                             static_cast<unsigned>(args.seed));
                return 1;
            }
            kept.clear();
            continue;
        }

        if (store.data.has_legacy_blob() && !msg_ids.empty() && step >= 2) {
            store.data.set_legacy_mode(false);
            if (!engine->migrate_legacy().ok) return 1;
            // migratedrop's fault is the migration itself, dropping a message: reached when one is gone after it.
            if (args.faulty == "migratedrop" && engine->snapshot().messages.size() < st.messages.size()) {
                fault_reached = true;
            }
            snapshot_rec("migrate_legacy", true);
            continue;
        }

        if (args.faulty == "silentlylost" && !fault_fired && step >= 4) {
            std::vector<int> q2;
            for (std::size_t i = 0; i < st.messages.size(); ++i) {
                if (st.messages[i].to_session == 2 && st.messages[i].stage == MessageStage::Queued) {
                    q2.push_back(static_cast<int>(st.messages[i].seq));
                }
            }
            if (!q2.empty()) {
                const Duty db = st.presences.count("b") ? st.presences.at("b").duty : Duty::On;
                if (db != Duty::Off && !(db == Duty::Available && turn_open[2])) {
                    sink.mode = WalkWakeSink::Mode::FailStart;
                    const DispatchReport dr = engine->dispatch_session(2);
                    if (!dr.status.ok && dr.status.code != "wake_failed") return 1;
                    const Took took = dispatch_took(st, 2, dr, q2.size());
                    if (took == Took::Wrong) return 1;
                    if (took == Took::Batch) {
                        turn_open[2] = true;
                        engine->on_driver_state(2, DriverSessionState{true, true, 0, clock.now_ms(), false, false});
                        snapshot_rec("dispatch", false, 2, q2, "b", "on", "k1", "none", "pending");
                        snapshot_rec("wake_fail", true, 2, q2);
                        fault_fired = true;
                        fault_reached = true;
                        continue;
                    }
                    // Behind an unconfirmed batch: no failed start happened, so the fault waits for a later step.
                }
            }
        }

        // Close the tabs at fixed steps, off the random stream so the rest of the walk is unchanged: 3, then 4,
        // then 3 again (a repeat close is a no-op), each observed so Matches checks no close revives the other.
        if (step == args.steps / 4 || step == args.steps / 2 || step == (3 * args.steps) / 4) {
            const std::uint64_t tab = step == args.steps / 2 ? t4 : t3;
            if (!engine->archive_session(tab).ok) return 1;
            snapshot_rec("close_tab", true, 0, {}, "a", "on", "k1", "none", {}, static_cast<int>(tab));
            // Between the closes of 3: loaded again, so that its next close is a real one.
            if (step == args.steps / 2) {
                if (!engine->restore_session(t3, "a").ok) return 1;
                snapshot_rec("restore_tab", true, 0, {}, "a", "on", "k1", "none", {}, static_cast<int>(t3));
            }
            continue;
        }

        // Set aside, off the random stream as the closes are: at steps/8 and 5*steps/8 (or the first step after
        // with a message to pick, once the store is per record) one message's record is rewritten as a newer
        // build's (its bytes with the header's version raised), settle_set_aside makes the commit that moves it
        // into bus.quarantine, and the engine's notice step takes the move (announce_bus_set_aside). At
        // 3*steps/8 and 7*steps/8 a build that can read it puts its own bytes back as the quarantine copy and
        // settle_set_aside revives it, in the stage its record holds. Held and pending messages are not picked:
        // their stage moves on by other paths (a release, a confirmed turn) the model does not take for one set aside.
        if (aside_id.empty() && asides_done < 2 && !store.data.has_legacy_blob() &&
            step >= (asides_done == 0 ? args.steps / 8 : (5 * args.steps) / 8)) {
            const BusMessage* pick = nullptr;
            for (const MessageStage want : {MessageStage::Queued, MessageStage::WakeFailed, MessageStage::Unknown,
                                            MessageStage::Delivered}) {
                for (const auto& m : st.messages) {
                    if (m.stage == want) {
                        pick = &m;
                        break;
                    }
                }
                if (pick != nullptr) break;
            }
            if (pick != nullptr) {
                KeyedSnapshot snap;
                if (!store.load_keyed(snap).ok) return 1;
                const auto it = snap.messages.find(pick->id);
                if (it == snap.messages.end() || it->second.rfind("NXBUS\t2\n", 0) != 0) return 1;
                aside_bytes = it->second;
                std::string newer = aside_bytes;
                newer.replace(6, 1, "3");
                KeyedDelta plant;
                plant.meta_bytes = snap.meta_bytes;
                plant.msg_puts[pick->id] = newer;
                if (!store.commit_keyed(snap.meta_version, plant).ok) return 1;
                aside_id = pick->id;
                aside_index = static_cast<int>(pick->seq);
                if (!engine->settle_set_aside().ok) return 1;
                snapshot_rec("set_aside", true, 0, {aside_index});
                // The second time, the server restarts between the move and the notice (AppBus Crash keeps the
                // owed notice: it is in the store, bus.aside_owed), as op 9 restarts, when nothing is pending.
                if (asides_done == 1) {
                    const BusState now = engine->snapshot();
                    if (std::none_of(now.messages.begin(), now.messages.end(), [](const BusMessage& m) {
                            return m.stage == MessageStage::TakenPending;
                        })) {
                        engine = make_engine(false);
                        turn_open[1] = false;
                        turn_open[2] = false;
                        if (!engine->simulate_restart_recovery().ok) return 1;
                        snapshot_rec("crash", true);
                    }
                }
                // The engine's notice step: what is owed is told, then marked told.
                const std::vector<SetAsideMove> owed = engine->owed_set_aside_notices();
                for (const auto& mv : owed) {
                    if (mv.kind == "msg") told_ids.insert(mv.key);
                }
                if (!engine->told_set_aside(owed).ok) return 1;
                // skipnotice's fault is a move no one is told of.
                if (args.faulty == "skipnotice" && owed.empty()) fault_reached = true;
                snapshot_rec("notice_aside", true);
                ++asides_done;
                continue;
            }
        }
        if (!aside_id.empty() && step >= (revives_done == 0 ? (3 * args.steps) / 8 : (7 * args.steps) / 8)) {
            KeyedSnapshot snap;
            if (!store.load_keyed(snap).ok || snap.quarantine.count("msg/" + aside_id) == 0) return 1;
            KeyedDelta readable;
            readable.meta_bytes = snap.meta_bytes;
            readable.quarantine_puts["msg/" + aside_id] = aside_bytes;
            if (!store.commit_keyed(snap.meta_version, readable).ok) return 1;
            if (!engine->settle_set_aside().ok) return 1;
            told_ids.erase(aside_id);
            snapshot_rec("revive", true, 0, {aside_index});
            aside_id.clear();
            ++revives_done;
            continue;
        }

        const unsigned op = rng.below(10);
        if (op == 0 && msg_ids.size() < 150) {
            const std::uint64_t dst = rng.below(2) == 0 ? s1 : s2;
            const std::uint64_t src = (dst == s1) ? s2 : s1;
            SendRequest req;
            req.from_session = src;
            req.to = (dst == s1) ? "a" : "b";
            req.subject = "step-" + std::to_string(step);
            req.body = "hello from walk";
            // Every seventh send's commit lands and answers uncertain (off the random stream, so the rest of the walk
            // is unchanged), when no message is taken and unconfirmed (the restart below must leave every stage as
            // AppBus Crash does). The receipt must say so with the message's id: op send_uncertain, or
            // send_uncertain_refused when it does not, which AppBusTrace refuses.
            bool any_pending = false;
            for (const auto& m : st.messages) {
                if (m.stage == MessageStage::TakenPending) any_pending = true;
            }
            const bool uncertain = msg_ids.size() % 7 == 3 && !any_pending;
            backend.uncertain_next = uncertain;
            const SendReceipt rc = engine->send(req);
            backend.uncertain_next = false;
            if (uncertain) {
                msg_ids.push_back(rc.message_id);
                const bool told_uncertain = !rc.status.ok && rc.status.code == kStoreUncertain &&
                                            rc.stage == MessageStage::Unknown && !rc.message_id.empty();
                snapshot_rec(told_uncertain ? "send_uncertain" : "send_uncertain_refused", true,
                             static_cast<int>(dst), {static_cast<int>(msg_ids.size())});
                // Fail stop (row 3.8): nothing more runs on this engine; it is restarted at once, as core does.
                engine = make_engine(false);
                turn_open[1] = false;
                turn_open[2] = false;
                if (!engine->simulate_restart_recovery().ok) return 1;
                snapshot_rec("crash", true);
                continue;
            }
            if (rc.status.ok) {
                msg_ids.push_back(rc.message_id);
                snapshot_rec("send_clean", true, static_cast<int>(dst), {static_cast<int>(msg_ids.size())});
                continue;
            }
        } else if (op == 1) {
            const std::uint64_t sid = rng.below(2) == 0 ? s1 : s2;
            const std::string owner_ai = (sid == s1) ? "a" : "b";
            const Duty d = st.presences.count(owner_ai) ? st.presences.at(owner_ai).duty : Duty::On;
            if (d != Duty::Off && !(d == Duty::Available && turn_open[sid])) {
                std::vector<int> eligible;
                for (const auto& m : st.messages) {
                    if (m.to_session == sid &&
                        (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed)) {
                        eligible.push_back(static_cast<int>(m.seq));
                    }
                }
                if (!eligible.empty()) {
                    const unsigned mode_pick = rng.below(3);
                    sink.mode = (mode_pick == 0) ? WalkWakeSink::Mode::AcceptSync
                              : (mode_pick == 1) ? WalkWakeSink::Mode::FailStart
                                                 : WalkWakeSink::Mode::DispatchedPending;
                    const bool refuse_finish =
                        sink.mode == WalkWakeSink::Mode::AcceptSync && ++accepted_deliveries % 2 == 0;
                    sink.refuse_finish = refuse_finish ? &store : nullptr;
                    const DispatchReport dr = engine->dispatch_session(sid);
                    sink.refuse_finish = nullptr;
                    store.fail_next = false;  // armed only by a delivery; a dispatch that took nothing made none
                    const bool finish_refused = refuse_finish && dr.status.code == "write_failed";
                    if (!dr.status.ok && !finish_refused &&
                        (sink.mode != WalkWakeSink::Mode::FailStart || dr.status.code != "wake_failed")) return 1;
                    const Took took = dispatch_took(st, sid, dr, eligible.size());
                    if (took == Took::Wrong) return 1;
                    // Behind an unconfirmed batch there is nothing to record, and the step is a filler.
                    if (took == Took::Batch) {
                        // dispatchbehind's fault is a batch taken while the session still holds an unconfirmed one.
                        if (args.faulty == "dispatchbehind" &&
                            std::any_of(st.messages.begin(), st.messages.end(), [&](const BusMessage& m) {
                                return m.to_session == sid && m.stage == MessageStage::TakenPending;
                            })) {
                            // The dispatch record below is the trace's next; the trace check must stop just before it.
                            if (!fault_reached)
                                std::fprintf(stderr, "app_bus_walk: fault at record %zu\n", records.size() + 1);
                            fault_reached = true;
                        }
                        turn_open[sid] = true;
                        engine->on_driver_state(sid, DriverSessionState{true, true, 0, clock.now_ms(), false, false});
                        if (finish_refused) {
                            snapshot_rec("dispatch", false, static_cast<int>(sid), eligible, owner_ai, "on", "k1", "none", "pending");
                            kept_sid = sid;
                            kept = eligible;
                            ++refused_finishes;
                            const bool restarts = refused_finishes % 2 == 1 && args.faulty != "finishforget" &&
                                                  only_taken(engine->snapshot(), kept);
                            const bool cut = restarts && args.seed % 2 == 1;
                            if (cut) ++gives_cut;
                            snapshot_rec(cut ? "give_cut" : "finish_fails", true, static_cast<int>(sid), eligible);
                        } else if (sink.mode == WalkWakeSink::Mode::DispatchedPending) {
                            snapshot_rec("dispatch", true, static_cast<int>(sid), eligible);
                        } else if (sink.mode == WalkWakeSink::Mode::AcceptSync) {
                            snapshot_rec("dispatch", false, static_cast<int>(sid), eligible, owner_ai, "on", "k1", "none", "pending");
                            snapshot_rec("deliver", true, static_cast<int>(sid), eligible);
                        } else {
                            snapshot_rec("dispatch", false, static_cast<int>(sid), eligible, owner_ai, "on", "k1", "none", "pending");
                            snapshot_rec("wake_fail", true, static_cast<int>(sid), eligible);
                            // Under silentlylost every failed start loses its batch, this one too.
                            if (args.faulty == "silentlylost") fault_reached = true;
                        }
                        continue;
                    }
                }
            }
        } else if (op == 2) {
            std::vector<std::uint64_t> attempts;
            std::map<std::uint64_t, std::uint64_t> att_sess;
            for (const auto& m : st.messages) {
                if (m.stage == MessageStage::TakenPending) {
                    if (std::find(attempts.begin(), attempts.end(), m.attempt) == attempts.end()) {
                        attempts.push_back(m.attempt);
                        att_sess[m.attempt] = m.origin_session;
                    }
                }
            }
            if (!attempts.empty()) {
                const std::uint64_t chosen_att = attempts[rng.below(static_cast<unsigned>(attempts.size()))];
                const std::uint64_t osid = att_sess[chosen_att];
                std::vector<int> batched;
                // A confirmation delivers exactly the chosen attempt's messages, so the record names those alone: a
                // message of another attempt (only a --faulty-dispatchbehind walk has two at once) stays pending.
                for (const auto& bm : st.messages) {
                    if (bm.stage == MessageStage::TakenPending && bm.origin_session == osid && bm.attempt == chosen_att)
                        batched.push_back(static_cast<int>(bm.seq));
                }
                if (rng.below(2) == 0 && !batched.empty()) {
                    if (!engine->confirm_vendor_turn(osid, chosen_att, "vt-" + std::to_string(step)).ok) return 1;
                    snapshot_rec("deliver", true, static_cast<int>(osid), batched);
                    continue;
                } else {
                    std::vector<int> all_sess_pending;
                    for (const auto& bm : st.messages) {
                        if (bm.stage == MessageStage::TakenPending && bm.origin_session == osid) {
                            all_sess_pending.push_back(static_cast<int>(bm.seq));
                        }
                    }
                    if (!all_sess_pending.empty()) {
                        if (turn_open[osid]) {
                            turn_open[osid] = false;
                            engine->on_driver_state(osid, DriverSessionState{true, false, 0, clock.now_ms(), false, false});
                            snapshot_rec("end_turn", false, static_cast<int>(osid));
                        }
                        // Taken pending confirmation, never given (DispatchedPending): the record does not hold it.
                        if (!engine->reconcile_pending(osid).ok) return 1;
                        snapshot_rec(osid == s1 ? "reconcile_neg" : "mark_unknown", true,
                                     static_cast<int>(osid), all_sess_pending);
                        continue;
                    }
                }
            }
        } else if (op == 3) {
            const std::string ai = rng.below(2) == 0 ? "a" : "b";
            const Duty cur = st.presences.count(ai) ? st.presences.at(ai).duty : Duty::On;
            const Duty next = (cur == Duty::On) ? Duty::Available : (cur == Duty::Available ? Duty::Off : Duty::On);
            if (!engine->set_duty(ai, next).ok) return 1;
            snapshot_rec("set_duty", true, 0, {}, ai, duty_str(next));
            continue;
        } else if (op == 4) {
            const std::uint64_t sid = rng.below(2) == 0 ? s1 : s2;
            if (!turn_open[sid]) {
                turn_open[sid] = true;
                engine->on_driver_state(sid, DriverSessionState{true, true, 0, clock.now_ms(), false, true});
                snapshot_rec("human_prompt", true, static_cast<int>(sid));
            } else {
                turn_open[sid] = false;
                engine->on_driver_state(sid, DriverSessionState{true, false, 0, clock.now_ms(), false, false});
                snapshot_rec("end_turn", true, static_cast<int>(sid));
            }
            continue;
        } else if (op == 5) {
            const std::string ai = rng.below(2) == 0 ? "a" : "b";
            ScheduleRequest sreq;
            sreq.author_ai = ai;
            sreq.to = ai;
            sreq.subject = "timer-" + std::to_string(step);
            sreq.body = "check progress";
            sreq.every = "10m";
            sreq.key = "k1";
            if (engine->schedule(sreq).status.ok) {
                // stackscheduled's fault is a second timer under one key: reached when the AI holds two.
                if (args.faulty == "stackscheduled") {
                    std::size_t stacked = 0;
                    for (const auto& w : engine->snapshot().wakes) {
                        if (w.author_ai == ai && w.key == "k1") ++stacked;
                    }
                    if (stacked > 1) fault_reached = true;
                }
                snapshot_rec("schedule", true, 0, {}, ai, "on", "k1");
                continue;
            }
        } else if (op == 6) {
            const std::string ai = rng.below(2) == 0 ? "a" : "b";
            std::string found_id;
            for (const auto& w : st.wakes) {
                if (w.author_ai == ai && w.key == "k1") { found_id = w.id; break; }
            }
            if (!found_id.empty() && engine->cancel_wake(ai, found_id).ok) {
                snapshot_rec("cancel_sched", true, 0, {}, ai, "on", "k1");
                continue;
            }
        } else if (op == 7) {
            bool posted = false;
            for (const auto& nname : note_names) {
                if (!real_note_id.count(nname)) {
                    const BoardPostReceipt rc = engine->board_post(BoardPostRequest{"a", {}, "task " + nname, {}});
                    if (rc.status.ok) {
                        real_note_id[nname] = rc.id;
                        snapshot_rec("board_post", true, 0, {}, "a", "on", "k1", nname);
                        posted = true;
                    }
                    break;
                }
            }
            if (posted) continue;
        } else if (op == 8) {
            const std::string taker = rng.below(2) == 0 ? "a" : "b";
            bool did = false;
            for (const auto& nname : note_names) {
                if (!real_note_id.count(nname)) continue;
                const std::string& rid = real_note_id[nname];
                bool is_open = false;
                for (const auto& bn : st.board) {
                    if (bn.id == rid && bn.taken_by.empty()) is_open = true;
                }
                if (is_open) {
                    if (engine->board_take(taker, rid).status.ok) {
                        snapshot_rec("board_take", true, 0, {}, taker, "on", "k1", nname);
                        did = true;
                    }
                    break;
                }
            }
            if (did) continue;
        } else if (op == 9) {
            bool any_pend = false;
            for (const auto& m : st.messages) {
                if (m.stage == MessageStage::TakenPending) any_pend = true;
            }
            if (!any_pend) {
                engine = make_engine(false);
                turn_open[1] = false;
                turn_open[2] = false;
                if (!engine->simulate_restart_recovery().ok) return 1;
                snapshot_rec("crash", true);
                continue;
            }
        }

        const std::uint64_t sid = rng.below(2) == 0 ? s1 : s2;
        if (!turn_open[sid]) {
            turn_open[sid] = true;
            engine->on_driver_state(sid, DriverSessionState{true, true, 0, clock.now_ms(), false, true});
            snapshot_rec("human_prompt", true, static_cast<int>(sid));
        } else {
            turn_open[sid] = false;
            engine->on_driver_state(sid, DriverSessionState{true, false, 0, clock.now_ms(), false, false});
            snapshot_rec("end_turn", true, static_cast<int>(sid));
        }
    }

    // A faulty walk that never reached its fault proves nothing, whatever TLC then says of its trace. The walk
    // never dispatches to an AI off duty, or available with its turn open, so --faulty-deliverwhileoff and
    // --faulty-midturnavailable (no check runs them) always end here.
    // A walk long enough to restart with a kept answer must have done so, or it checked nothing of the restart half.
    std::fprintf(stderr, "app_bus_walk: seed %u: restarts with a kept finish: %u of tab 1, %u of tab 2; %u of them of a line never written\n",
                 static_cast<unsigned>(args.seed), kept_restarts[1], kept_restarts[2], gives_cut);
    if (args.faulty.empty() && args.steps >= 300 && kept_restarts[1] + kept_restarts[2] == 0) {
        std::fprintf(stderr, "app_bus_walk: seed %u: no restart with a kept finish in %zu records\n",
                     static_cast<unsigned>(args.seed), records.size());
        return 1;
    }
    // A walk that never set a record aside and revived it has not bound those steps to the model.
    if (args.faulty.empty() && (asides_done == 0 || revives_done == 0)) {
        std::fprintf(stderr, "app_bus_walk: seed %u: %d set-asides and %d revivals in %zu records; each needs one\n",
                     static_cast<unsigned>(args.seed), asides_done, revives_done, records.size());
        return 1;
    }
    if (!args.faulty.empty() && !fault_reached) {
        std::fprintf(stderr, "app_bus_walk: --faulty-%s: the fault was never reached in %zu records\n",
                     args.faulty.c_str(), records.size());
        return 1;
    }
    return walk::write(args.out, "AppBusTraceData", records, "") ? 0 : 1;
}
