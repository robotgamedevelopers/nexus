// Feed a partial answer, commit it with a queued prompt, then reopen twice.
// The second reopen checks that sealing was durable and did not duplicate the prefix.
#include "sessions.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <string>

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::ofstream out(argv[3]);
    if (!out) return 1;
    out << "---- MODULE DriverRecoveryData ----\nTrace == <<\n";
    st::MemFs mem;
    for (int step = 0; step < 3; ++step) {
        std::unique_ptr<st::Store> store;
        if (!st::Store::open(mem, "recovery", st::OpenOptions{}, store).is_ok()) return 1;
        MockProcessHost host;
        std::unique_ptr<DriverSessionManager> mgr;
        DriverFaultToggles faults;
        faults.skip_recovery_seal = argc == 5 && std::string(argv[4]) == "--faulty-skipseal";
        if (!DriverSessionManager::open(*store, host, "srv", "/srv", mgr, faults).is_ok()) return 1;
        if (step == 0) {
            // The shipped library permits Mock only for a designated admin in this in-memory fixture.
            mgr->set_admin_authority([](const std::string& ai) { return ai == "recovery-test"; });
            SessionConfig cfg;
            cfg.session_id = "s";
            cfg.ai_name = "recovery-test";
            cfg.harness = Harness::Mock;
            cfg.binary = "/bin/mock";
            if (!mgr->create_or_update_session(cfg).is_ok()) return 1;
            if (!mgr->submit_prompt("s", "first").is_ok()) return 1;
            host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{1, "partial reply "}));
            if (!mgr->poll_session("s", 0, 500).is_ok()) return 1;
            if (!mgr->submit_prompt("s", "second").is_ok()) return 1;
        }
        const auto* snap = mgr->session("s");
        if (!snap) return 1;
        if (step) out << ",\n";
        out << "[openTurn |-> " << snap->open_turn << ", growing |-> "
            << (snap->growing_text.empty() ? 0 : snap->growing_text == "partial reply " ? 1 : 2)
            << ", queueSize |-> " << snap->queue.size() << ", owners |-> <<";
        bool first = true;
        for (const auto& item : snap->transcript) {
            if (item.kind != SessionSnapshot::TranscriptItem::Kind::AiText) continue;
            if (!first) out << ", ";
            out << (item.text == "partial reply " ? item.turn : 0);
            first = false;
        }
        out << ">>]";
        store->abandon_lock_for_test();
        mgr.reset();
        store.reset();
        mem.clean_reboot();
    }
    out << "\n>>\n====\n";
    out.close();
    if (!out) return 1;
    std::printf("records 3\n");
    return 0;
}
