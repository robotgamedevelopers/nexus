#include "bus.h"
#include "walk.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace nexus::app::bus;

class Store final : public StoreBackend {
public:
    MemoryStoreBackend disk;
    bool interrupt = false;
    int reads_until_error = 0;
    Status load(StoredState& s) override { return disk.load(s); }
    Status commit(std::uint64_t v, const StoredState& s) override { return disk.commit(v, s); }
    bool supports_keyed() const override { return true; }
    Status load_keyed(KeyedSnapshot& out) override {
        if (reads_until_error > 0 && --reads_until_error == 0) return Status::Refused("io", "read failed");
        return disk.load_keyed(out);
    }
    Status commit_keyed(std::uint64_t v, const KeyedDelta& d) override {
        if (interrupt) return Status::Refused("io", "interrupted commit");
        return disk.commit_keyed(v, d);
    }
};
} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (argc > 1 && !walk::parse(argc, argv, args)) return 1;
    Store store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    const std::string guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    auto start = [&](bool restart) {
        BusEngine bus(store, clock, scanner, sink);
        return bus.start_keyed_home(guid, {"alpha", "beta"}, restart);
    };
    std::vector<std::string> trace;
    auto observe = [&](bool interrupted, bool ok) {
        BusEngine reader(store, clock, scanner, sink);
        BusState st;
        if (!reader.snapshot_checked(st).ok) return false;
        trace.push_back("[failed |-> " + walk::boolean(interrupted) + ", ready |-> " + walk::boolean(ok) +
                        ", commits |-> " + std::to_string(store.disk.commit_count()) +
                        ", ais |-> " + std::to_string(st.ais.size()) +
                        ", sessions |-> " + std::to_string(st.sessions.size()) +
                        ", notices |-> " + std::to_string(st.interrupted_turns.size()) + "]");
        return true;
    };
    if (!observe(false, false)) return 1;
    int failures = 0;
    auto check = [&](bool ok, const char* label) {
        if (!ok) {
            std::fprintf(stderr, "startup: %s\n", label);
            ++failures;
        }
    };
    for (int step = 0; step < 4; ++step) {
        store.interrupt = step % 2 == 0;
        const auto status = start(step >= 2);
        const bool ready = status.ok || (args.faulty == "ignorerecovery" && step == 2);
        if (!observe(store.interrupt, ready)) return 1;
        check(store.interrupt ? !status.ok && status.code == "io" : status.ok, "commit result must reach caller");
        check(store.disk.commit_count() == static_cast<std::uint64_t>((step + 1) / 2), "one commit per success");
    }
    BusEngine reader(store, clock, scanner, sink);
    const auto state = reader.snapshot();
    check(state.sessions.size() == 2 && state.sessions[0].ai_name == "alpha" && state.sessions[1].ai_name == "beta",
          "both default sessions survive recovery");
    check(state.interrupted_turns.size() == 2, "retry persists both interruption notices");
    store.interrupt = false;
    store.reads_until_error = 2; // Post-migration inspection.
    check(start(false).code == "io" && store.disk.commit_count() == 2, "read failure must stop startup");
    check(start(false).ok && store.disk.commit_count() == 2, "ordinary reopen must leave the roster alone");
    Store fresh;
    BusEngine invalid(fresh, clock, scanner, sink);
    check(!invalid.start_keyed_home(guid, {"alpha", "alpha"}, false).ok && fresh.disk.commit_count() == 0,
          "a refused duplicate session must leave the home uninitialized");
    if (!args.out.empty() && !walk::write(args.out, "BusStartupData", trace, "")) return 1;
    return failures == 0 ? 0 : 1;
}
