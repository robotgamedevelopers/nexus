// Build this small reader with v1.0.80's own Store, never linked with v2.
// Inspect before and after, then on rollback also exercise the old writer's open.
#include "store/store.h"

#include <iostream>
#include <stdexcept>

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    using namespace nexus::store;
    auto fs = make_posix_fs();
    MemFs copy;
    std::unique_ptr<Store> store;
    const auto status = std::string(argv[2]) != "inspect" ? Store::open(*fs, argv[1], {}, store)
                                                       : Store::inspect(*fs, argv[1], copy, store);
    if (!status.is_ok()) {
        std::cerr << "V1 ERROR " << status.message() << '\n';
        return 1;
    }
    if (store->next_session() != 16) return 1;
    unsigned closed = 0, waiting = 0, queued = 0, work = 0, cut = 0;
    for (unsigned id = 1; id < 16; ++id) {
        const auto *session = store->session(id);
        if (!session) return 1;
        const auto &i = session->info;
        // src/sync/tab_sessions.cpp sessionLabel. Every specimen has one of the first two.
        const auto &title = i.name.empty() ? i.harness_name : i.name;
        if (title != (id <= 5 ? "Garden " : id <= 10 ? "Field " : "Winter ") + std::to_string(id))
            return 1;
        std::cout << id << " " << title << "|" << i.ai_name << "|" << i.account << "|" << i.model << "|" << i.effort
                  << "|" << i.goal << "|" << i.archived << "|" << session->transcript.size() << '\n';
        closed += i.archived;
        waiting += session->driver.waiting.size();
        queued += session->queue.size();
        work += session->driver.working;
        cut += session->driver.open_turn != 0;
    }
    return closed == 5 && waiting == 3 && queued == 1 && work == 2 && cut == 1 ? 0 : 1;
}
