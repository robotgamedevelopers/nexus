// Seeded trace walk of what a server's restart leaves owed: the real DriverSessionManager over an in-memory store and a
// fake process host, one session on the Mock harness. Each step is the person's prompt, another AI's message, a turn's
// end, background work starting or ending, the person's /stop, the server ending and starting again, or a poll whose
// start may be refused; the code's own state is recorded after each, and TLC checks the trace against
// models/AppOwedWork.tla through models/AppOwedWorkTrace.tla.
//
// Usage: app_drivers_owed_work_walk SEED STEPS OUT.tla [--faulty-KIND]
//   KIND: neverstarts, toldtwice, forgetschildren, startsstopped, startsforever (DriverFaultToggles); the un-faulted model must refuse each.
#include "owed_work_rig.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>

using namespace nexus::app::drivers;

namespace {

const char* tb(bool b) { return b ? "TRUE" : "FALSE"; }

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
    std::uint64_t now = 2000;
    std::vector<std::string> trace;
    std::map<std::string, int> kinds;
    const auto record = [&](const std::string& op) {
        const SessionSnapshot& s = r.snap();
        std::string q;
        for (const auto& p : s.queue) {
            q += (q.empty() ? "" : ", ") + std::string(p.is_wake ? "\"w\"" : p.is_peer ? "\"m\"" : "\"p\"");
        }
        const char* turn = s.open_turn == 0 ? "none" : s.open_turn_is_wake ? "w" : s.open_turn_is_peer ? "m" : "p";
        trace.push_back("[op |-> \"" + op + "\", alive |-> " + tb(s.driver_alive) + ", turn |-> \"" + turn +
                        "\", kids |-> " + tb(s.child_count > 0) + ", queue |-> <<" + q + ">>, stopped |-> " +
                        tb(s.stopped_by_person) + ", fails |-> " + std::to_string(s.failed_starts) + ", held |-> " +
                        tb(s.starts_held) + "]");
        ++kinds[op];
    };
    // The states the walk is for: a poll that finds something owed on a stopped AI, and starts held after three failed.
    int stopped_owed = 0;
    int held = 0;
    while (trace.size() < steps) {
        ++now;
        const SessionSnapshot& s = r.snap();
        const std::uint32_t roll = next_rand() % 100;
        if (roll < 30) {
            if (s.queue.size() >= kMaxQueue) continue;
            if (!r.mgr->submit_prompt("s", "person", nullptr, false, now).is_ok()) return 1;
            record("person");
        } else if (roll < 40) {
            if (s.queue.size() + 1 >= kMaxQueue || (s.open_turn == 0 && !s.stopped_by_person)) continue;
            if (!r.mgr->submit_prompt("s", "peer", nullptr, true, now).is_ok()) return 1;
            record("peer");
        } else if (roll < 58) {
            if (s.open_turn == 0) continue;
            proto::Done d;
            d.turn = s.open_turn;
            d.outcome = proto::Outcome::Ok;
            if (!r.say(d, now)) return 1;
            record("end");
        } else if (roll < 78) {
            if (!s.driver_alive) continue;
            proto::ChildAgents ca;
            ca.count = s.child_count > 0 ? 0 : 1;
            if (ca.count > 0) ca.labels.push_back("agent");
            if (!r.say(ca, now)) return 1;
            record("kids");
        } else if (roll < 81) {
            if (!r.mgr->blank_slate("s").is_ok()) return 1;
            record("stop");
        } else if (roll < 90) {
            if (!r.start_server(now)) return 1;
            record("restart");
        } else {
            // A start is refused two times in three, so that three in a row come within a walk.
            r.refusing.refuse = next_rand() % 3 != 0;
            if (s.stopped_by_person && !s.driver_alive && !s.queue.empty()) ++stopped_owed;
            const bool refused = r.refusing.refuse;
            (void)r.mgr->poll_session("s", 0, now);  // a start that fails is the poll's own answer
            r.refusing.refuse = false;
            record(refused ? "pollfail" : "poll");
            if (r.snap().starts_held) ++held;
        }
    }
    std::ofstream f(argv[3]);
    f << "------------------------ MODULE AppOwedWorkTraceData ------------------------\n"
         "\\* Written by app/drivers/tests/owed_work_walk.cpp, for AppOwedWorkTrace.tla.\n"
         "EXTENDS TLC\nTraceMaxQueue == " << kMaxQueue << "\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) f << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    f << ">>\n=============================================================================\n";
    f.close();
    for (const auto& [k, v] : kinds) std::printf("%s %d, ", k.c_str(), v);
    std::printf("\nrecords %zu, polls of a stopped AI with something owed %d, with starts held %d\n", trace.size(), stopped_owed, held);
    return f ? 0 : 1;
}
