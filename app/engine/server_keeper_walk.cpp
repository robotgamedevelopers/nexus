// A seeded walk over the real ServerKeeper (server_keeper.h), for app/engine/models/EngineServerKeeperTrace.tla. The walk
// is the app, the server, the person and the clock; it writes the keeper's state and its orders after every step.
//
//   app_engine_server_keeper_walk <seed> <steps> <out.tla> [--faulty-forgets]
#include "app/engine/server_keeper.h"
#include "core/tests/walk.h"

#include <set>
#include <string>
#include <vector>

namespace {

using nexus::app::engine::ServerKeeper;
using Act = ServerKeeper::Act;

const char* name(ServerKeeper::Server s) {
    static constexpr const char* names[] = {"none", "starting", "greeted", "up", "leaving"};
    return names[static_cast<int>(s)];
}
const char* name(ServerKeeper::App a) {
    static constexpr const char* names[] = {"none", "waiting", "greeted", "ready"};
    return names[static_cast<int>(a)];
}
const char* name(Act a) {
    static constexpr const char* names[] = {"start", "recover", "greet", "say_ready", "end_link", "let_go", "kill", "drop_app"};
    return names[static_cast<int>(a)];
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rng(args.seed);
    double now = 1000;
    ServerKeeper keeper;
    std::vector<std::string> records;
    std::set<std::string> seen;
    std::uint32_t unread = 0;   // ends of links the server has still to read
    const auto record = [&](const std::string& op, const char* passed = nullptr) {
        std::string did = passed != nullptr ? "\"" + std::string(passed) + "\"" : "";
        for (Act act{}; keeper.take(act);) {
            did += (did.empty() ? "\"" : ", \"") + std::string(name(act)) + "\"";
            seen.insert(name(act));
            if (act == Act::end_link) ++unread;
        }
        if (keeper.server() == ServerKeeper::Server::none) unread = 0;
        seen.insert(op);
        records.push_back("[op |-> \"" + op + "\", server |-> \"" + name(keeper.server()) + "\", app |-> \"" + name(keeper.app()) +
                          "\", linked |-> " + walk::boolean(keeper.linked()) + ", mine |-> " + std::to_string(keeper.mine()) +
                          ", gone |-> " + std::to_string(keeper.gone()) + ", stopping |-> " + walk::boolean(keeper.stopping()) +
                          ", did |-> <<" + did + ">>]");
    };
    const auto begin = [&] {
        keeper = ServerKeeper();
        keeper.plant_fault(args.faulty == "forgets");
        keeper.begin(now);
        record("begin");
    };
    begin();
    while (records.size() < static_cast<std::size_t>(args.steps) + 1) {
        if (keeper.done()) {
            begin();
            continue;
        }
        now += rng.below(60) == 0 ? 70.0 : 0.05 * rng.below(20);
        // What is due comes first, as in keeper_process.cpp.
        if (const auto turn = keeper.turn(now); turn != ServerKeeper::Turn::nothing) {
            record(turn == ServerKeeper::Turn::late ? "late" : "starts");
            continue;
        }
        const bool may_talk = keeper.talks() && keeper.takes();
        switch (rng.below(14)) {
            case 0: case 1:
                if (keeper.app() != ServerKeeper::App::none && rng.below(6) != 0) break;
                record("app_comes", keeper.app_comes() ? nullptr : "refuse");
                break;
            case 2:
                if (keeper.app() == ServerKeeper::App::none || rng.below(2) != 0) break;
                keeper.app_gone();
                record("app_gone");
                break;
            case 3: case 4:
                if (!may_talk) break;
                keeper.window_spoke();
                record("window_speaks", "to_server");
                break;
            case 5:
                if (!may_talk || keeper.mine() >= 2) break;
                keeper.link_ended();
                ++unread;
                record("link_ends", "to_server");
                break;
            case 6:
                if (keeper.server() != ServerKeeper::Server::starting) break;
                keeper.hello();
                record("hello");
                break;
            case 7:
                if (keeper.server() != ServerKeeper::Server::greeted) break;
                keeper.ready(now);
                record("ready");
                break;
            case 8:
                if (!keeper.takes() || unread == 0) break;
                --unread;
                record("answers", keeper.answered() ? "to_app" : nullptr);
                break;
            case 9: case 10:
                if (keeper.takes()) record("server_speaks", keeper.passes() ? "to_app" : nullptr);
                break;
            case 11:
                if (keeper.server() == ServerKeeper::Server::none || rng.below(keeper.server() == ServerKeeper::Server::leaving ? 2 : 12) != 0) break;
                keeper.lost(now);
                record("lost");
                break;
            case 12:
                if (!keeper.takes() || rng.below(20) != 0) break;
                keeper.give_up(now);    // it stopped answering
                record("late");
                break;
            default:
                if (keeper.stopping() || rng.below(25) != 0) break;
                keeper.stop(now);
                record("stop");
                break;
        }
    }
    for (const char* op : {"app_comes", "app_gone", "window_speaks", "link_ends", "hello", "ready", "answers", "server_speaks",
                           "lost", "late", "starts", "stop", "greet", "say_ready", "end_link", "let_go", "kill", "drop_app", "recover"}) {
        if (args.steps >= 5000 && args.faulty.empty() && seen.count(op) == 0) {
            std::fprintf(stderr, "server_keeper_walk: seed %u never came to %s\n", args.seed, op);
            return 1;
        }
    }
    return walk::write(args.out, "EngineServerKeeperTraceData", records, "") ? 0 : 1;
}
