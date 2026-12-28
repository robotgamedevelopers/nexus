// A seeded walk of the real FriendFacts (app/engine/friend_facts.h) for app/engine/models/EngineFriendFactsTrace.tla:
// one session whose turn opens, talks, is sent messages, goes quiet and ends, whose driver ends by itself or is ended
// by nexus and is started again; after each step what a friend reads of it is recorded. Time is a number: a tick is
// half of kTurnStallMs, and the walk stays inside one day, so the restarts are never counted afresh.
//
//   app_engine_friend_facts_walk <seed> <steps> <out.tla> [--faulty-deaf]
//
// --faulty-deaf: the driver's words never reach FriendFacts, so an answering turn reads as stalled.
#include "app/engine/friend_facts.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr int kShowsNothing = 1;

int walk(unsigned seed, std::size_t steps, const char* path, bool deaf) {
    using namespace nexus::app;
    std::mt19937 rng(seed);
    engine::FriendFacts facts{engine::FriendFactsConfig{}};
    drivers::SessionSnapshot snap;
    snap.config.ai_name = "ada";
    snap.config.session_id = "1";
    snap.driver_alive = true;
    snap.last_driver_pid = 100;
    std::uint64_t now = 86'400'000ULL * 20'000;
    const std::uint64_t last_tick = now + 86'400'000ULL - engine::kTurnStallMs;
    std::uint64_t steer = 0;
    std::vector<std::string> records;
    std::size_t stalls = 0;
    std::size_t held = 0;
    std::size_t restarts = 0;
    const auto look = [&](const std::string& op) {
        const bool working = snap.open_turn != 0 || snap.child_count != 0;
        facts.session_seen(snap, 1, true, working ? drivers::SessionActivity::Working : drivers::SessionActivity::Idle, now);
        const auto read = facts.read(now);
        const bool stalled = read.size() == 1 && read[0].state == "stalled";
        const bool shows = read.size() == 1 && (stalled || read[0].state == "working");
        if (stalled) ++stalls;
        if (stalled && read[0].stalled_held) ++held;
        restarts = read.size() == 1 ? read[0].restarts_today : 0;
        records.push_back("[op |-> \"" + op + ", working |-> " + (shows ? "TRUE" : "FALSE") + ", stalled |-> " +
                          (stalled ? "TRUE" : "FALSE") + ", restarts |-> " + std::to_string(restarts) + "]");
    };
    const auto heard = [&] { if (!deaf) ++snap.heard; };
    const auto end_turn = [&] {
        snap.open_turn = 0;
        snap.in_flight_steers.clear();
        snap.delivered_steers.clear();
    };
    look("init\"");
    while (records.size() <= steps) {
        const unsigned pick = rng() % 13;
        if (pick == 0 && snap.driver_alive && snap.open_turn == 0) {
            snap.open_turn = snap.next_turn++;
            look("open\"");
        } else if (pick == 1 && snap.open_turn != 0 && rng() % 2 == 0) {
            end_turn();
            heard();
            look("close\"");
        } else if (pick == 2 && snap.open_turn != 0) {
            heard();
            look("say\"");
        } else if (pick == 3 && snap.driver_alive && rng() % 2 == 0) {
            snap.child_count = snap.child_count == 0 ? 1 : 0;
            heard();
            look("kids\", n |-> " + std::to_string(snap.child_count));
        } else if (pick >= 4 && pick <= 6 && snap.open_turn != 0) {
            // Written into the turn, and taken in by its harness or not.
            const bool taken = pick != 6;
            (taken ? snap.delivered_steers : snap.in_flight_steers).push_back(++steer);
            look(taken ? "message\"" : "untaken\"");
        } else if (pick == 12 && !snap.in_flight_steers.empty()) {
            snap.delivered_steers.push_back(snap.in_flight_steers.front());
            snap.in_flight_steers.erase(snap.in_flight_steers.begin());
            look("take\"");
        } else if (pick == 7 && snap.driver_alive && rng() % 3 == 0) {
            const bool itself = rng() % 2 == 0;
            end_turn();
            snap.child_count = 0;
            snap.driver_alive = false;
            if (itself) {
                ++snap.driver_ends;
                snap.last_end = "exited with status 9: it ended by itself, with nobody ending it";
            }
            look(itself ? "crash\"" : "ended\"");
        } else if (pick == 8 && !snap.driver_alive) {
            snap.driver_alive = true;
            ++snap.last_driver_pid;
            look("start\"");
        } else if (pick >= 9 && pick <= 11 && now < last_tick) {
            now += engine::kTurnStallMs / 2;
            look("tick\"");
        } else if (now >= last_tick && pick >= 9) {
            break;  // the day is over: enough of it was walked
        }
    }
    if (!deaf && (stalls == 0 || held == 0 || restarts == 0)) return kShowsNothing;
    std::ofstream out(path);
    out << "---- MODULE EngineFriendFactsTraceData ----\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << (i ? ",\n" : "") << records[i];
    out << "\n>>\n====\n";
    std::printf("records %zu, stalled in %zu, restarts %zu\n", records.size(), stalls, restarts);
    return out ? 0 : 2;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_engine_friend_facts_walk <seed> <steps> <out.tla> [--faulty-deaf]\n");
        return 2;
    }
    const bool deaf = argc > 4 && std::strcmp(argv[4], "--faulty-deaf") == 0;
    // A walk with no stall of each kind or no restart at its end shows nothing: the seed's next attempts are tried.
    for (unsigned attempt = 0; attempt < 200; ++attempt) {
        const int done = walk(static_cast<unsigned>(std::stoul(argv[1])) * 1000 + attempt, std::stoul(argv[2]), argv[3], deaf);
        if (done != kShowsNothing) return done;
    }
    std::fprintf(stderr, "app_engine_friend_facts_walk: no attempt from seed %s shows anything\n", argv[1]);
    return 1;
}
