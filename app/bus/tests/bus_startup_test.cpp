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
    auto observe = [&](const std::string& op, bool interrupted, bool ok) {
        BusEngine reader(store, clock, scanner, sink);
        BusState st;
        if (!reader.snapshot_checked(st).ok) return false;
        trace.push_back("[op |-> \"" + op + "\", failed |-> " + walk::boolean(interrupted) + ", ready |-> " + walk::boolean(ok) +
                        ", commits |-> " + std::to_string(store.disk.commit_count()) +
                        ", ais |-> " + std::to_string(st.ais.size()) +
                        ", sessions |-> " + std::to_string(st.sessions.size()) +
                        ", notices |-> " + std::to_string(st.interrupted_turns.size()) + "]");
        return true;
    };
    if (!observe("initial", false, false)) return 1;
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
        if (!observe(step < 2 ? "install" : "recover", store.interrupt, ready)) return 1;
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
    // Configuration can add a seat after the home already exists. A failed
    // reconciliation leaves the original sessions intact and can be retried.
    const std::vector<std::string> expanded{"beta", "gamma", "alpha"};
    store.interrupt = true;
    auto reconcile = [&] {
        BusEngine reopened(store, clock, scanner, sink);
        return reopened.start_keyed_home(guid, expanded, false);
    };
    const auto interrupted = reconcile();
    if (!observe("expand", true, interrupted.ok)) return 1;
    check(interrupted.code == "io", "reconciliation must report a refused write");
    check(reader.snapshot().sessions.size() == 2, "failed reconciliation left a partial roster");
    store.interrupt = false;
    for (int i = 0; i < 2; ++i) {
        const auto reopened = reconcile();
        if (!observe("expand", false, reopened.ok)) return 1;
        check(reopened.ok, "configured roster must retry and reopen");
    }
    const auto after = reader.snapshot();
    check(after.ais.size() == 3 && after.sessions.size() == 3 && after.sessions[2].ai_name == "gamma" &&
              after.sessions[0].id == 1 && after.sessions[1].id == 2 && store.disk.commit_count() == 3,
          "reopen must preserve live sessions and add the missing seat once");
    check(reader.archive_session(1).ok, "archive first session");
    check(reader.start_keyed_home(guid, expanded, false).ok, "archived sessions must not count as live");
    check(reader.start_keyed_home(guid, expanded, false).ok, "reopen after archive");
    const auto restored = reader.snapshot();
    check(restored.sessions.size() == 4 && restored.sessions[0].archived &&
              restored.sessions[3].ai_name == "alpha" && !restored.sessions[3].archived,
          "only the archived seat gets a replacement session");

    Store fresh;
    BusEngine invalid(fresh, clock, scanner, sink);
    check(!invalid.start_keyed_home(guid, {"alpha", "alpha"}, false).ok && fresh.disk.commit_count() == 0,
          "a refused duplicate session must leave the home uninitialized");
    if (!args.out.empty() && !walk::write(args.out, "BusStartupData", trace, "")) return 1;
    return failures == 0 ? 0 : 1;
}
