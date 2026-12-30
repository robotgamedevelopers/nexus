// Seeded trace walk of how a session carries on by itself: the real DriverSessionManager over an in-memory store and a
// fake process host, one session on the Mock harness. Each step is the person's prompt, another AI's message, a turn's
// good end or its error, the driver's death, background work starting or ending, the person's /stop, the server killed
// or stopped and started again, or a poll some time after the last whose start may be refused; the code's own state is
// recorded after each, and TLC checks the trace against models/AppOwedWork.tla through models/AppOwedWorkTrace.tla.
//
// Usage: app_drivers_owed_work_walk SEED STEPS OUT.tla [--faulty-KIND]
//   KIND: neverstarts, toldtwice, forgetschildren, startsstopped, startsforever, norecovery, atonce, recoversforever,
//   forgetsgoon, idledown, hungstop, strands (DriverFaultToggles); the un-faulted model must refuse each.
// A walk of kFullWalk steps or more with no fault must reach every state it is for, or it fails (exit 3) and names the
// one it missed. A step the manager refuses fails it too (exit 1), named.
#include "owed_work_rig.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <utility>

using namespace nexus::app::drivers;

namespace {

const char* tb(bool b) { return b ? "TRUE" : "FALSE"; }
constexpr std::uint64_t kUnitMs = 5000;  // the trace's unit of time
constexpr std::uint64_t kFullWalk = 1600;

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-KIND]\n", argv[0]);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::uint64_t steps = std::strtoull(argv[2], nullptr, 10);
    DriverFaultToggles faults;
    if (argc >= 5) {
        const std::string kind = std::strncmp(argv[4], "--faulty-", 9) == 0 ? argv[4] + 9 : "";
        if (kind == "neverstarts") faults.owed_never_starts = true;
        else if (kind == "toldtwice") faults.go_on_twice = true;
        else if (kind == "forgetschildren") faults.forget_children = true;
        else if (kind == "startsstopped") faults.owed_starts_stopped = true;
        else if (kind == "startsforever") faults.starts_never_held = true;
        else if (kind == "norecovery") faults.no_recovery = true;
        else if (kind == "atonce") faults.recover_at_once = true;
        else if (kind == "recoversforever") faults.recover_forever = true;
        else if (kind == "strands") faults.strand_failed_start = true;
        else if (kind == "forgetsgoon") faults.forget_go_on = true;
        else if (kind == "idledown") faults.idle_down = true;
        else if (kind == "hungstop") faults.hung_stop = true;
        else {
            std::fprintf(stderr, "owed_work_walk: unknown argument %s\n", argv[4]);
            return 2;
        }
    }
    auto next_rand = [&seed]() -> std::uint32_t {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((seed >> 32) & 0xFFFFFFFFu);
    };
    constexpr std::size_t kMaxQueue = 3;
    test::ServerRig r(Harness::Mock, faults);
    if (!r.ok) return 1;
    std::uint64_t now = 1'000'000;  // moves only with a poll, by whole units
    bool refused = false;           // the last poll's starts were refused
    bool stopping = false;          // the open turn was told to stop
    std::vector<std::string> trace;
    std::map<std::string, int> kinds;
    std::map<std::string, int> reached{{"stopped-owed", 0}, {"held", 0},       {"hung-stop", 0}, {"idle-restart", 0},
                                       {"same-driver", 0},  {"fresh-driver", 0}, {"spent", 0},      {"refused", 0},     {"refused-landed", 0},
                                       {"prompt-after-hold", 0}};
    // The stand-in the person stopped ends with its input, whenever that comes; any other takes its seconds.
    std::int64_t stopped_driver = 0;
    const auto stop = [&] {
        stopped_driver = r.mgr->driver_pid("s");
        r.host.ends_on_eof = stopped_driver > 0 && !r.mgr->driver_not_ready("s");
        return r.mgr->blank_slate("s");
    };
    const auto record = [&](const std::string& op, std::uint32_t n = 0) {
        const SessionSnapshot& s = r.snap();
        if (r.mgr->driver_pid("s") != stopped_driver) r.host.ends_on_eof = false;
        std::string q;
        for (const auto& p : s.queue) {
            q += (q.empty() ? "" : ", ") + std::string(p.is_wake ? "\"w\"" : p.is_peer ? "\"m\"" : "\"p\"");
        }
        const char* turn = s.open_turn == 0 ? "none" : s.open_turn_is_wake ? "w" : s.open_turn_is_peer ? "m" : "p";
        trace.push_back("[op |-> \"" + op + "\", n |-> " + std::to_string(n) + ", alive |-> " + tb(s.driver_alive) +
                        ", drivers |-> " + std::to_string(r.host.running()) + ", turn |-> \"" + turn + "\", kids |-> " +
                        tb(s.child_count > 0) + ", stoppedKids |-> " + tb(s.stopped_children) +
                        ", queue |-> <<" + q + ">>, stopped |-> " + tb(s.stopped_by_person) +
                        ", fails |-> " + std::to_string(s.failed_starts) + ", held |-> " + tb(s.starts_held) +
                        ", err |-> " + tb(s.last_turn_errored) + ", down |-> " + tb(s.driver_down) + ", refused |-> " + tb(r.mgr->start_is_refused("s")) + "]");
        ++kinds[op];
    };
    const auto refused_step = [&](const char* op) {
        std::fprintf(stderr, "owed_work_walk: the manager refused step %zu, %s\n", trace.size() + 1, op);
        return 1;
    };
    if (argc < 5 && steps >= kFullWalk) {
        // Exercise the least frequent recovery paths before the seeded walk. TLC checks these steps too.
        const auto missing_start = [&] {
            r.refusing.missing = true;
            record("lacks");
            if (!r.mgr->submit_prompt("s", "person", nullptr, false, now).is_ok() || !r.mgr->start_is_refused("s") ||
                r.snap().queue.size() != 1) return false;
            ++reached["refused"];
            record("personrefused");
            r.refusing.missing = false;
            return true;
        };
        if (!missing_start()) return refused_step("personrefused");
        (void)r.mgr->clear_account_sign_in_hold("acct", now);
        if (r.mgr->start_is_refused("s") || r.snap().open_turn == 0) return refused_step("landed");
        ++reached["refused-landed"];
        record("landed");

        proto::Done done;
        done.turn = r.snap().open_turn;
        done.outcome = proto::Outcome::Ok;
        if (!r.say(done, now) || !r.snap().driver_alive || r.snap().open_turn != 0 || r.snap().child_count != 0)
            return refused_step("end");
        record("end");
        r.mgr->shutdown();
        if (!r.start_server(now) || r.snap().driver_alive) return refused_step("shutdown");
        ++reached["idle-restart"];
        record("shutdown");

        // A child is at work when the stop comes, in the turn or after it. TraceMatches checks that the driver ends with the
        // stopped turn, or at once, and the child with it.
        const auto tick = [&] {
            now += kUnitMs;
            if (!r.mgr->poll_session("s", 0, now).is_ok()) return false;
            record("poll", 1);
            return true;
        };
        for (const bool child_only : {false, true}) {
            if (!r.mgr->submit_prompt("s", "start child", nullptr, false, now).is_ok()) return refused_step("person");
            record("person");
            if (!r.say(proto::ChildAgents{1, {"slow"}, false, {}, {}}, now)) return refused_step("kids");
            record("kids");
            done.turn = r.snap().open_turn;
            if (child_only) {
                if (!r.say(done, now)) return refused_step("end");
                record("end");
            }
            if (!stop().is_ok()) return refused_step("stop");
            record("stop");
            if (!tick()) return refused_step("poll");
            if (!child_only) {
                done.outcome = proto::Outcome::Stopped;
                if (!r.say(done, now)) return refused_step("end");
                record("end");
                done.outcome = proto::Outcome::Ok;
            } else {
                // A second stop finds nothing to end.
                if (!stop().is_ok()) return refused_step("stop");
                record("stop");
            }
            if (!r.mgr->end_stop_by_person("s", now).is_ok()) return refused_step("stopover");
            record("stopover");
            if (!tick()) return refused_step("poll");
        }

        // The person types before the stopped turn has ended: it goes on a fresh driver, whose child is its own.
        if (!r.mgr->submit_prompt("s", "old", nullptr, false, now).is_ok()) return refused_step("person");
        record("person");
        if (!r.say(proto::ChildAgents{1, {"old"}, false, {}, {}}, now)) return refused_step("kids");
        record("kids");
        if (!stop().is_ok()) return refused_step("stop");
        record("stop");
        done.turn = r.snap().open_turn;
        done.outcome = proto::Outcome::Stopped;
        if (!r.mgr->submit_prompt("s", "fresh", nullptr, false, now).is_ok()) return refused_step("person");
        record("person");
        if (!r.say(done, now)) return refused_step("end");
        record("end");
        if (!r.say(proto::ChildAgents{1, {"old"}, false, {}, {}}, now)) return refused_step("kids");
        record("kids");
        // This driver belongs to a fresh turn. The old deadline cannot end it.
        if (!tick() || !tick()) return refused_step("poll");
        done.turn = r.snap().open_turn;
        done.outcome = proto::Outcome::Ok;
        if (!r.say(done, now)) return refused_step("end");
        record("end");
        if (!r.start_server(now)) return refused_step("restart");
        record("restart");
        for (int pass = 0; pass < 2; ++pass) {
            if (!r.mgr->poll_session("s", 0, now).is_ok()) return refused_step("poll");
            record("poll");
        }
        done.turn = r.snap().open_turn;
        if (!r.say(done, now)) return refused_step("end");
        record("end");
        r.mgr->shutdown();
        if (!r.start_server(now)) return refused_step("shutdown");
        record("shutdown");

        // A failed turn that leaves a child at work is gone on with on the same driver. A stop now ends such a driver, so the
        // random walk alone meets this too seldom.
        if (!r.mgr->submit_prompt("s", "at work", nullptr, false, now).is_ok()) return refused_step("person");
        record("person");
        if (!r.say(proto::ChildAgents{1, {"at work"}, false, {}, {}}, now)) return refused_step("kids");
        record("kids");
        proto::Error failed;
        failed.turn = r.snap().open_turn;
        failed.code = proto::ErrorCode::Harness;
        failed.cause = "failed";
        const auto kept = r.mgr->driver_pid("s");
        if (!r.say(failed, now)) return refused_step("fail");
        record("fail");
        if (!tick() || !r.snap().open_turn_is_wake || r.mgr->driver_pid("s") != kept) return refused_step("poll");
        ++reached["same-driver"];
        done.turn = r.snap().open_turn;
        if (!r.say(done, now)) return refused_step("end");
        record("end");
        r.mgr->shutdown();
        if (!r.start_server(now)) return refused_step("shutdown");
        record("shutdown");     // the child was cut: the next server tells the AI to go on
        for (int pass = 0; pass < 2; ++pass) {
            if (!r.mgr->poll_session("s", 0, now).is_ok()) return refused_step("poll");
            record("poll");
        }
        done.turn = r.snap().open_turn;
        if (!r.say(done, now)) return refused_step("end");
        record("end");
        r.mgr->shutdown();
        if (!r.start_server(now)) return refused_step("shutdown");
        record("shutdown");

        if (!missing_start()) return refused_step("personrefused");
        record("found");
        r.refusing.refuse = true;
        if (!r.mgr->submit_prompt("s", "second", nullptr, false, now).is_ok() || r.snap().failed_starts != 1)
            return refused_step("personfail");
        record("personfail");
        for (std::uint32_t failed = 2; failed <= 3; ++failed) {
            (void)r.mgr->poll_session("s", 0, now);
            if (r.snap().failed_starts != failed) return refused_step("pollfail");
            record("pollfail");
        }
        if (!r.snap().starts_held) return refused_step("pollfail");
        ++reached["held"];
        (void)r.mgr->poll_session("s", 0, now);
        if (!r.snap().starts_held || r.snap().failed_starts != 3) return refused_step("pollfail");
        record("pollfail");
        if (!r.mgr->submit_prompt("s", "third", nullptr, false, now).is_ok() || r.snap().starts_held ||
            r.snap().failed_starts != 1 || r.snap().queue.size() != kMaxQueue) return refused_step("personfail");
        ++reached["prompt-after-hold"];
        record("personfail");
        r.refusing.refuse = false;

        // Finish the directed work so the random walk still begins with an idle, empty session.
        if (!r.mgr->poll_session("s", 0, now).is_ok()) return refused_step("poll");
        record("poll");
        for (std::size_t remaining = kMaxQueue; remaining != 0; --remaining) {
            if (r.snap().open_turn == 0 || r.snap().queue.size() != remaining - 1) return refused_step("end");
            done.turn = r.snap().open_turn;
            if (!r.say(done, now)) return refused_step("end");
            record("end");
        }
        if (r.snap().open_turn != 0 || !r.snap().queue.empty()) return refused_step("end");
        r.mgr->shutdown();
        if (!r.start_server(now) || r.snap().driver_alive || r.snap().driver_down || r.snap().last_turn_errored)
            return refused_step("shutdown");
        record("shutdown");
    }
    const auto total_steps = trace.size() + steps;
    bool polled = false;  // a poll has found the starts held, so nothing more is tried
    bool poll_next = false;  // what a step made due is run by the next poll, before anything else is said
    while (trace.size() < total_steps) {
        const SessionSnapshot& s = r.snap();
        const std::uint64_t turn = s.open_turn;
        const std::uint32_t roll = std::exchange(poll_next, false) ? 99 : next_rand() % 100;
        if (roll < 12) {
            if (s.queue.size() >= kMaxQueue) continue;
            if (r.refusing.missing && turn == 0 && !s.driver_alive) {
                if (!r.mgr->submit_prompt("s", "person", nullptr, false, now).is_ok()) return refused_step("personrefused");
                ++reached["refused"];
                record("personrefused");
                poll_next = true;
                continue;
            }
            if (roll < 6 && turn == 0 && !s.driver_alive && !s.stopped_by_person && !s.queue.empty()) {
                if (s.starts_held && polled) ++reached["prompt-after-hold"];
                r.refusing.refuse = true;  // no driver can start for it: it is kept
                const Status st = r.mgr->submit_prompt("s", "person", nullptr, false, now);
                r.refusing.refuse = false;
                if (!st.is_ok()) return refused_step("personfail");
                record("personfail");
                poll_next = true;
                continue;
            }
            if (!r.mgr->submit_prompt("s", "person", nullptr, false, now).is_ok()) return refused_step("person");
            record("person");
        } else if (roll < 20) {
            if (s.queue.size() + 1 >= kMaxQueue || (s.open_turn == 0 && !s.stopped_by_person)) continue;
            if (!r.mgr->submit_prompt("s", "peer", nullptr, true, now).is_ok()) return refused_step("peer");
            record("peer");
        } else if (roll < 26) {
            if (turn == 0) continue;
            proto::Done d;
            d.turn = turn;
            d.outcome = proto::Outcome::Ok;
            if (!r.say(d, now)) return refused_step("done");
            record("end");
        } else if (roll < 38) {
            if (turn == 0) continue;
            if (roll < 32) {
                proto::Error e;
                e.turn = turn;
                e.code = proto::ErrorCode::Harness;
                e.cause = "failed";
                if (!r.say(e, now)) return refused_step("fail");
            } else {
                proto::Done d;
                d.turn = turn;
                d.outcome = proto::Outcome::Error;
                if (!r.say(d, now)) return refused_step("done");
            }
            record("fail");
        } else if (roll < 46) {
            if (!s.driver_alive) continue;
            r.host.inject_crash_all(9);
            if (Status cs = r.mgr->poll_session("s", 0, now); !cs.is_ok()) {
                std::fprintf(stderr, "crash: %s; missing %d refuse %d eof %d\n", cs.message().c_str(), r.refusing.missing, r.refusing.refuse, r.host.ends_on_eof);
                for (std::size_t i = trace.size() - 12; i < trace.size(); ++i) std::fprintf(stderr, "%s\n", trace[i].c_str());
                record("crash"); std::fprintf(stderr, "%s\n", trace.back().c_str());
                return refused_step("crash");
            }
            record("crash");
        } else if (roll < 54) {
            // Not of a driver on its way out: what it says then changes how it is reaped, not what is owed.
            if (!s.driver_alive || r.mgr->driver_not_ready("s")) continue;
            proto::ChildAgents ca;
            ca.count = s.child_count > 0 ? 0 : 1;
            // A cancelled group reaching zero cannot wake this tab after a sibling lifted the stop.
            ca.wake_required = ca.count == 0 && s.stopped_children;
            if (ca.count > 0) ca.labels.push_back("agent");
            if (!r.say(ca, now)) return refused_step("kids");
            record("kids");
        } else if (roll < 58) {
            if (!stop().is_ok()) return refused_step("stop");
            record("stop");
            stopping = turn != 0;
        } else if (roll < 60) {
            if (!s.stopped_by_person) continue;
            if (!r.mgr->end_stop_by_person("s", now).is_ok()) return refused_step("stopover");
            record("stopover");
            poll_next = true;
        } else if (roll < 62) {
            if (s.driver_alive && turn == 0 && s.child_count == 0) ++reached["idle-restart"];
            const bool plain = roll < 61;
            if (plain) r.mgr->shutdown();
            if (!r.start_server(now)) return refused_step("restart");
            record(plain ? "shutdown" : "restart");
        } else if (roll < 66) {
            if (!r.refusing.missing) {
                if (roll != 62) continue;  // now and then
                r.refusing.missing = true;
                record("lacks");
            } else if (roll < 65 || turn != 0) {
                r.refusing.missing = false;
                record("found");
            } else {
                r.refusing.missing = false;
                if (r.mgr->start_is_refused("s")) ++reached["refused-landed"];
                (void)r.mgr->clear_account_sign_in_hold("acct", now);
                record("landed");
            }
        } else {
            static constexpr std::uint32_t kWaits[] = {0, 0, 1, 1, 1, 2, 6, 6, 24, 24, 24, 120};
            const std::uint32_t n = kWaits[next_rand() % std::size(kWaits)];
            now += n * kUnitMs;
            // Starts are refused in runs, so that three in a row come within a walk.
            refused = refused ? next_rand() % 4 != 0 : next_rand() % 6 == 0;
            r.refusing.refuse = refused;
            const bool alive = s.driver_alive;
            const bool held_before = s.starts_held;
            const bool kids = s.child_count > 0;
            const bool red = s.last_turn_errored && turn == 0 && !s.stopped_by_person && !s.starts_held;
            if (s.stopped_by_person && !alive && !s.queue.empty()) ++reached["stopped-owed"];
            (void)r.mgr->poll_session("s", 0, now);  // a start that fails is the poll's own answer
            r.refusing.refuse = false;
            const SessionSnapshot& t = r.snap();
            if (t.starts_held) ++reached["held"];
            if (turn != 0 && stopping && !t.driver_alive) ++reached["hung-stop"];
            if (red && alive && kids && t.open_turn_is_wake) ++reached["same-driver"];
            if (red && alive && !kids && !t.last_turn_errored && t.open_turn == 0) ++reached["fresh-driver"];
            if (red && n >= 24 && t.last_turn_errored && !t.starts_held) ++reached["spent"];
            record(refused ? "pollfail" : "poll", n);
            polled = t.starts_held && held_before;
        }
        if (r.snap().open_turn != turn) stopping = false;
    }
    std::ofstream f(argv[3]);
    f << "------------------------ MODULE AppOwedWorkTraceData ------------------------\n"
         "\\* Written by app/drivers/tests/owed_work_walk.cpp, for AppOwedWorkTrace.tla.\n"
         "EXTENDS TLC\nTraceMaxQueue == " << kMaxQueue << "\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) f << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    f << ">>\n=============================================================================\n";
    f.close();
    for (const auto& [k, v] : kinds) std::printf("%s %d, ", k.c_str(), v);
    std::printf("\nreached:");
    bool all = true;
    for (const auto& [k, v] : reached) {
        std::printf(" %s %d", k.c_str(), v);
        all = all && v > 0;
    }
    std::printf("\nrecords %zu\n", trace.size());
    if (!all && argc < 5 && steps >= kFullWalk) {
        std::fprintf(stderr, "owed_work_walk: a state this walk is for was never reached (the 0 above)\n");
        return 3;
    }
    return f ? 0 : 1;
}
