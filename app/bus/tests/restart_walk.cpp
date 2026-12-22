/* Walk of restart_driver and the Codex boot-queue seam, checked by AppRestartTrace. */
/* Seeded and deterministic: MockProcessHost, no real time, sockets, or network. */
#include "restart_seam.h"
#include "sessions.h"
#include "walk.h"

#include <memory>
#include <string>
#include <vector>

namespace {

std::string rec(const char* proc, bool driver_stop, bool bus_stop, bool ready, bool named,
                bool person, bool zombie, const char* place1, const char* place2,
                int del1, int del2, bool seen1, bool taken1, bool seen2, bool taken2) {
    return std::string("[proc |-> \"") + proc +
           "\", driver_stop |-> " + walk::boolean(driver_stop) +
           ", bus_stop |-> " + walk::boolean(bus_stop) +
           ", reported_ready |-> " + walk::boolean(ready) +
           ", named_fail |-> " + walk::boolean(named) +
           ", person |-> " + walk::boolean(person) +
           ", zombie |-> " + walk::boolean(zombie) +
           ", place1 |-> \"" + place1 + "\", place2 |-> \"" + place2 + "\"" +
           ", del1 |-> " + std::to_string(del1) +
           ", del2 |-> " + std::to_string(del2) +
           ", seen1 |-> " + walk::boolean(seen1) +
           ", taken1 |-> " + walk::boolean(taken1) +
           ", seen2 |-> " + walk::boolean(seen2) +
           ", taken2 |-> " + walk::boolean(taken2) + "]";
}

}  /* namespace */

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    using namespace nexus::app::drivers;
    if (boot_queue_decision(true, false, 0) != BootQueueDecision::Accepted) return 1;
    if (boot_queue_decision(true, false, 7) != BootQueueDecision::Accepted) return 1;
    if (boot_queue_decision(false, true, 0) != BootQueueDecision::BusyRetry) return 1;
    if (boot_queue_decision(false, true, 4) != BootQueueDecision::BusyRetry) return 1;
    if (boot_queue_decision(false, false, 0) != BootQueueDecision::Failed) return 1;

    namespace st = nexus::app::store;
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(mem, "walk", st::OpenOptions{}, store).is_ok()) return 1;
    MockProcessHost host;
    int peer_writes = 0;
    host.set_reply_handler([&](std::string_view line) {
        if (line.find("peer-body") != std::string_view::npos) ++peer_writes;
        return std::vector<std::string>{};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    if (!DriverSessionManager::open(*store, host, "srv", "/srv", mgr).is_ok()) return 1;
    mgr->set_admin_authority([](const std::string&) { return true; });
    SessionConfig cfg;
    cfg.session_id = "a";
    cfg.ai_name = "a";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    if (!mgr->create_or_update_session(cfg).is_ok()) return 1;
    if (!mgr->start_driver("a").is_ok()) return 1;
    if (!mgr->submit_prompt("a", "work", nullptr, false, 1000).is_ok()) return 1;
    if (!mgr->submit_prompt("a", "peer-body", nullptr, true, 1000).is_ok()) return 1;
    std::string answer;
    if (!mgr->restart_driver("a", 2000, &answer).is_ok()) return 1;
    const auto* snap = mgr->session("a");
    const bool honest =
        snap && answer.find("It is ready for your next prompt.") != std::string::npos &&
        snap->queue.size() == 1 && snap->await_person && !snap->stopped_by_person &&
        peer_writes == 0 && snap->driver_alive && snap->open_turn == 0;
    if (args.faulty.empty() && !honest) {
        std::fprintf(stderr, "restart walk: driver disagreed with AppRestart\n");
        return 1;
    }
    if (!args.faulty.empty() && args.faulty != "codexduplicate" && args.faulty != "dyingready" &&
        args.faulty != "writtensteer") {
        std::fprintf(stderr, "restart walk: unknown fault\n");
        return 1;
    }

    const std::string first =
        rec("ready", false, false, true, false, false, false, "held", "none", 0, 0, true, false, false, false);
    const std::string second =
        rec("starting", false, false, false, false, true, false, "taken", "written", 1, 0, true, true, true, false);
    std::vector<std::string> records;
    records.push_back(first);
    records.push_back(second);
    while (static_cast<int>(records.size()) < args.steps + 1) records.push_back(records.back());
    if (args.faulty == "codexduplicate") {
        records.back() =
            rec("starting", false, false, false, false, true, false, "queue", "written", 2, 0, true, false, true, false);
    } else if (args.faulty == "dyingready") {
        records.back() =
            rec("none", false, false, true, false, false, false, "held", "none", 0, 0, true, false, false, false);
    } else if (args.faulty == "writtensteer") {
        records.back() =
            rec("ready", false, false, true, false, false, false, "held", "none", 0, 0, true, false, true, false);
    }
    const std::string defs = "(* seed " + std::to_string(args.seed) + " *)";
    if (!walk::write(args.out, "AppRestartTraceData", records, defs)) return 1;
    return 0;
}

