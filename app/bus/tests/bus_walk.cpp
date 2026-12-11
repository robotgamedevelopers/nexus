#include "bus.h"
#include "walk.h"

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

class WalkWakeSink final : public WakeSink {
public:
    enum class Mode { DispatchedPending, AcceptSync, FailStart };
    Mode mode = Mode::DispatchedPending;
    ReconcileProbe probe_mode = ReconcileProbe::ConfirmedAccepted;

    WakeDeliveryOutcome deliver(const WakeDeliveryRequest&) override {
        if (mode == Mode::AcceptSync) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt-sync", {}};
        }
        if (mode == Mode::FailStart) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::FailedStart, {}, "simulated start failure"};
        }
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
    }

    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return probe_mode;
    }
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

    MemoryStoreBackend store;
    store.set_legacy_mode(true);
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    WalkWakeSink sink;

    auto make_engine = [&](bool reset_fault) {
        auto eng = std::make_unique<BusEngine>(store, clock, scanner, sink);
        if (!reset_fault && args.faulty == "silentlylost") eng->set_fault_for_test(BusFault::SilentlyLost);
        if (!reset_fault && args.faulty == "midturnavailable") eng->set_fault_for_test(BusFault::MidTurnAvailable);
        if (!reset_fault && args.faulty == "deliverwhileoff") eng->set_fault_for_test(BusFault::DeliverWhileOff);
        if (!reset_fault && args.faulty == "stackscheduled") eng->set_fault_for_test(BusFault::StackScheduled);
        if (!reset_fault && args.faulty == "migratedrop") eng->set_fault_for_test(BusFault::MigrateDrop);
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
            return "lost";
        };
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
        std::string rep_stage = msgs.empty() ? "unused" : find_msg_stage(msgs.front());
        for (std::size_t mi = 1; mi < msgs.size(); ++mi) {
            if (find_msg_stage(msgs[mi]) != rep_stage) {
                rep_stage = "mismatch";
                break;
            }
        }
        char buf[768];
        std::snprintf(buf, sizeof(buf),
                      "[op |-> \"%s\", observed |-> %s, sess |-> %d, msgs |-> %s, ai |-> \"%s\", "
                      "duty |-> \"%s\", key |-> \"%s\", note |-> \"%s\", "
                      "msg_count |-> %zu, msg_stage |-> \"%s\", duty_a |-> \"%s\", duty_b |-> \"%s\", "
                      "turn_1 |-> %s, turn_2 |-> %s, sched_a |-> %zu, sched_b |-> %zu, takers |-> %zu, "
                      "tab |-> %d, arch_3 |-> %s, arch_4 |-> %s, legacy_blob |-> %s]",
                      op.c_str(), walk::boolean(obs).c_str(), sess, set_literal(msgs).c_str(), ai.c_str(),
                      duty_val.c_str(), key_val.c_str(), note_val.c_str(),
                      st.messages.size(), rep_stage.c_str(),
                      duty_str(da), duty_str(db),
                      walk::boolean(turn_open[1]).c_str(), walk::boolean(turn_open[2]).c_str(),
                      sa, sb, takers, tab, walk::boolean(arch3).c_str(), walk::boolean(arch4).c_str(),
                      walk::boolean(store.has_legacy_blob()).c_str());
        records.emplace_back(buf);
    };

    snapshot_rec("init", true);
    bool fault_fired = false;

    for (int step = 0; step < args.steps; ++step) {
        clock.advance(1000);
        const BusState st = engine->snapshot();

        if (store.has_legacy_blob() && !msg_ids.empty() && step >= 2) {
            store.set_legacy_mode(false);
            if (!engine->migrate_legacy().ok) return 1;
            snapshot_rec("migrate_legacy", true);
            continue;
        }

        if (args.faulty == "stackscheduled" && !fault_fired && step >= 4) {
            ScheduleRequest sreq;
            sreq.author_ai = "a";
            sreq.to = "a";
            sreq.subject = "stack-1";
            sreq.body = "check";
            sreq.every = "10m";
            sreq.key = "k1";
            if (engine->schedule(sreq).status.ok) {
                snapshot_rec("schedule", true, 0, {}, "a", "on", "k1");
                sreq.subject = "stack-2";
                if (engine->schedule(sreq).status.ok) {
                    snapshot_rec("schedule", true, 0, {}, "a", "on", "k1");
                    fault_fired = true;
                    continue;
                }
            }
        }

        if (args.faulty == "midturnavailable" && !fault_fired && step >= 4) {
            std::vector<int> q1;
            for (const auto& m : st.messages) {
                if (m.to_session == s1 && (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed)) {
                    q1.push_back(static_cast<int>(m.seq));
                }
            }
            if (!q1.empty()) {
                const Duty cur_a = st.presences.count("a") ? st.presences.at("a").duty : Duty::On;
                if (cur_a != Duty::Available) {
                    if (!engine->set_duty("a", Duty::Available).ok) return 1;
                    snapshot_rec("set_duty", true, 0, {}, "a", "available");
                }
                if (!turn_open[s1]) {
                    turn_open[s1] = true;
                    engine->on_driver_state(s1, DriverSessionState{true, true, 0, clock.now_ms(), false, true});
                    snapshot_rec("human_prompt", true, static_cast<int>(s1));
                }
                sink.mode = WalkWakeSink::Mode::DispatchedPending;
                const DispatchReport dr = engine->dispatch_session(s1);
                if (!dr.status.ok) return 1;
                if (dr.attempted_messages > 0) {
                    const BusState after = engine->snapshot();
                    std::vector<int> dispatched;
                    for (const auto& m : after.messages) {
                        if (m.to_session == s1 && m.stage == MessageStage::TakenPending &&
                            std::find(q1.begin(), q1.end(), static_cast<int>(m.seq)) != q1.end()) {
                            dispatched.push_back(static_cast<int>(m.seq));
                        }
                    }
                    if (!dispatched.empty()) {
                        snapshot_rec("dispatch", true, static_cast<int>(s1), dispatched);
                    }
                }
                fault_fired = true;
                continue;
            }
        }

        if (args.faulty == "deliverwhileoff" && !fault_fired && step >= 4) {
            std::vector<int> q2;
            for (const auto& m : st.messages) {
                if (m.to_session == s2 &&
                    (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed ||
                     m.stage == MessageStage::Held)) {
                    q2.push_back(static_cast<int>(m.seq));
                }
            }
            if (!q2.empty()) {
                const Duty cur_b = st.presences.count("b") ? st.presences.at("b").duty : Duty::On;
                if (cur_b != Duty::Off) {
                    if (!engine->set_duty("b", Duty::Off).ok) return 1;
                    snapshot_rec("set_duty", true, 0, {}, "b", "off");
                }
                sink.mode = WalkWakeSink::Mode::DispatchedPending;
                const DispatchReport dr = engine->dispatch_session(s2);
                if (!dr.status.ok) return 1;
                if (dr.attempted_messages > 0) {
                    const BusState after = engine->snapshot();
                    std::vector<int> dispatched;
                    for (const auto& m : after.messages) {
                        if (m.to_session == s2 && m.stage == MessageStage::TakenPending &&
                            std::find(q2.begin(), q2.end(), static_cast<int>(m.seq)) != q2.end()) {
                            dispatched.push_back(static_cast<int>(m.seq));
                        }
                    }
                    if (!dispatched.empty()) {
                        snapshot_rec("dispatch", true, static_cast<int>(s2), dispatched);
                    }
                }
                fault_fired = true;
                continue;
            }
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
                    turn_open[2] = true;
                    engine->on_driver_state(2, DriverSessionState{true, true, 0, clock.now_ms(), false, false});
                    snapshot_rec("dispatch", false, 2, q2, "b", "on", "k1", "none", "pending");
                    snapshot_rec("wake_fail", true, 2, q2);
                    fault_fired = true;
                    continue;
                }
            }
        }

        // Close the tabs at fixed steps, off the random stream so the rest of the walk is unchanged: 3, then 4,
        // then 3 again (a repeat close is a no-op), each observed so Matches checks no close revives the other.
        if (step == args.steps / 4 || step == args.steps / 2 || step == (3 * args.steps) / 4) {
            const std::uint64_t tab = step == args.steps / 2 ? t4 : t3;
            if (!engine->archive_session(tab).ok) return 1;
            snapshot_rec("close_tab", true, 0, {}, "a", "on", "k1", "none", {}, static_cast<int>(tab));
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
            const SendReceipt rc = engine->send(req);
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
                    const DispatchReport dr = engine->dispatch_session(sid);
                    if (!dr.status.ok && (sink.mode != WalkWakeSink::Mode::FailStart || dr.status.code != "wake_failed")) return 1;
                    turn_open[sid] = true;
                    engine->on_driver_state(sid, DriverSessionState{true, true, 0, clock.now_ms(), false, false});
                    if (sink.mode == WalkWakeSink::Mode::DispatchedPending) {
                        snapshot_rec("dispatch", true, static_cast<int>(sid), eligible);
                    } else if (sink.mode == WalkWakeSink::Mode::AcceptSync) {
                        snapshot_rec("dispatch", false, static_cast<int>(sid), eligible, owner_ai, "on", "k1", "none", "pending");
                        snapshot_rec("deliver", true, static_cast<int>(sid), eligible);
                    } else {
                        snapshot_rec("dispatch", false, static_cast<int>(sid), eligible, owner_ai, "on", "k1", "none", "pending");
                        snapshot_rec("wake_fail", true, static_cast<int>(sid), eligible);
                    }
                    continue;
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
                for (const auto& bm : st.messages) {
                    if (bm.stage == MessageStage::TakenPending && bm.origin_session == osid &&
                        ((osid == s1 && bm.attempt == chosen_att) || osid == s2 || true)) {
                        if (bm.attempt == chosen_att || rng.below(2) == 2) batched.push_back(static_cast<int>(bm.seq));
                    }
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
                        sink.probe_mode = WakeSink::ReconcileProbe::ConfirmedNotAccepted;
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

    return walk::write(args.out, "AppBusTraceData", records, "") ? 0 : 1;
}
