// A seeded walk over the real AppKeeper (app_keeper.h), for app/engine/models/EngineAppKeeperTrace.tla. The walk is the
// children, the person and the clock; it writes the keeper's state and its orders after every step. When a run has quit,
// another begins.
//
//   app_engine_app_keeper_walk <seed> <steps> <out.tla> [--faulty-serverfirst]
#include "app/engine/app_keeper.h"
#include "core/tests/walk.h"

#include <set>
#include <string>
#include <vector>

namespace {

using nexus::app::engine::AppKeeper;
using Child = AppKeeper::Child;
using Life = AppKeeper::Life;
using Act = AppKeeper::Act;
using Turn = AppKeeper::Turn;

const char* name(Child c) {
    switch (c) {
        case Child::server: return "server";
        case Child::window: return "window";
        case Child::next: return "next";
        case Child::old: return "old";
    }
    return "?";
}
const char* name(Life l) {
    switch (l) {
        case Life::none: return "none";
        case Life::starting: return "starting";
        case Life::up: return "up";
        case Life::leaving: return "leaving";
    }
    return "?";
}
const char* name(Act a) {
    switch (a) {
        case Act::start: return "start";
        case Act::recover: return "recover";
        case Act::ask_handover: return "ask_handover";
        case Act::give_handover: return "give_handover";
        case Act::end_link: return "end_link";
        case Act::let_go: return "let_go";
        case Act::kill: return "kill";
        case Act::failed: return "failed";
        case Act::refused: return "refused";
    }
    return "?";
}
const char* name(Turn t) {
    switch (t) {
        case Turn::nothing: return "nothing";
        case Turn::server_late: return "server_late";
        case Turn::window_late: return "window_late";
        case Turn::next_late: return "next_late";
        case Turn::old_late: return "old_late";
        case Turn::server_starts: return "server_starts";
        case Turn::window_starts: return "window_starts";
        case Turn::server_let_go: return "server_let_go";
    }
    return "?";
}
const char* name(AppKeeper::Goal g) {
    switch (g) {
        case AppKeeper::Goal::run: return "run";
        case AppKeeper::Goal::no_window: return "no_window";
        case AppKeeper::Goal::quit: return "quit";
    }
    return "?";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rng(args.seed);
    double now = 1000;
    AppKeeper keeper;
    std::vector<std::string> records;
    std::set<std::string> seen;
    const auto record = [&](const std::string& op) {
        std::string did;
        for (AppKeeper::Order order{}; keeper.take(order);) {
            did += (did.empty() ? "\"" : ", \"") + std::string(name(order.act)) + " " + name(order.child) + "\"";
            seen.insert(name(order.act));
        }
        seen.insert(op);
        records.push_back("[op |-> \"" + op + "\", server |-> \"" + name(keeper.life(Child::server)) + "\", window |-> \"" +
                          name(keeper.life(Child::window)) + "\", next |-> \"" + name(keeper.life(Child::next)) +
                          "\", old |-> \"" + name(keeper.life(Child::old)) + "\", goal |-> \"" + name(keeper.goal()) +
                          "\", asked |-> " + walk::boolean(keeper.asked()) + ", linked |-> " +
                          walk::boolean(keeper.linked()) + ", did |-> <<" + did + ">>]");
    };
    const auto begin = [&] {
        keeper = AppKeeper();
        keeper.plant_fault(args.faulty == "serverfirst");
        keeper.begin(now);
        record("begin");
    };
    begin();
    while (records.size() < static_cast<std::size_t>(args.steps) + 1) {
        if (keeper.done()) {
            begin();
            continue;
        }
        now += rng.below(40) == 0 ? 70.0 : 0.05 * rng.below(20);
        // What is due comes first, as in application_pair.cpp carry_out.
        if (const auto turn = keeper.turn(now); turn != Turn::nothing) {
            record(name(turn));
            continue;
        }
        const Child child = static_cast<Child>(rng.below(4));
        const Life life = keeper.life(child);
        switch (rng.below(12)) {
            case 0: case 1: case 2: case 3:
                if (child != Child::server && child != Child::window) break;
                if (life != Life::starting && rng.below(8) != 0) break;     // out of turn, now and then
                keeper.ready(child, now);
                record(std::string("ready_") + name(child));
                break;
            case 4: case 5:
                if ((keeper.life(Child::next) != Life::starting || keeper.asked()) && rng.below(8) != 0) break;
                keeper.hello(Child::next, now);
                record("hello");
                break;
            case 6: case 7:
                if (!keeper.asked() && rng.below(8) != 0) break;
                if (rng.below(4) == 0) {
                    keeper.handover_refused(now);
                    record("handover_refused");
                    break;
                }
                keeper.handed_over(now);
                record("handed_over");
                break;
            case 8:
                // One that is up seldom ends by itself; one that is leaving does.
                if (life == Life::none || (life != Life::leaving && rng.below(6) != 0)) break;
                keeper.lost(child, now);
                record(std::string("lost_") + name(child));
                break;
            case 9:
                if (keeper.restart_window(now)) record("restart");
                break;
            case 10:
                if (rng.below(5) != 0) break;
                if (keeper.goal() == AppKeeper::Goal::run) {
                    keeper.quit_window(now);
                    record("quit_window");
                } else if (keeper.goal() == AppKeeper::Goal::no_window) {
                    keeper.open_window(now);
                    record("open_window");
                }
                break;
            default:
                if (rng.below(15) != 0 || keeper.goal() == AppKeeper::Goal::quit) break;
                keeper.quit(now);
                record("quit");
                break;
        }
    }
    for (const char* op : {"handed_over", "lost_server", "lost_window", "window_starts", "server_starts", "server_let_go",
                           "restart", "handover_refused", "server_late", "window_late", "next_late", "old_late",
                           "lost_next", "lost_old", "quit_window", "open_window", "quit", "give_handover", "refused", "end_link"}) {
        if (args.steps >= 5000 && args.faulty.empty() && seen.count(op) == 0) {
            std::fprintf(stderr, "app_keeper_walk: seed %u never came to %s\n", args.seed, op);
            return 1;
        }
    }
    return walk::write(args.out, "EngineAppKeeperTraceData", records, "") ? 0 : 1;
}
