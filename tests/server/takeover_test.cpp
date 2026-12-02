// Unit tests for cross-layer takeover composition (layer 6, `takeover-binding`):
//   - A served 5/5 build that crashes after SERVING is started again after each exit, and `current` never moves to
//     the 3/3 previous build (Glenn, 2026-12-01: "i never asked for rollback").
//   - Old-layout migration guard in MemFs refusing a live old server cleanly before supervision starts, then migrating
//     once and preserving sessions across Store::open.

#include "server/builds.h"
#include "server/handover.h"
#include "server/migration.h"
#include "server/supervision.h"
#include "store/fs.h"
#include "store/store.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace store = nexus::store;
using namespace nexus::server;

namespace {

int gChecks = 0;

#define CHECK(cond)                                                                                      \
    do {                                                                                                 \
        ++gChecks;                                                                                       \
        if (!(cond)) {                                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                         \
            std::exit(1);                                                                                \
        }                                                                                                \
    } while (0)

const std::string kB1(64, '1'); // 3/3 base build
const std::string kB2(64, '2'); // 5/3 build (build 1 still reads its store)
const std::string kB3(64, '3'); // 5/5 breaking-reader build

struct BuildSpec {
    std::uint32_t writes = 3;
    std::uint32_t reader = 3;
    bool tested = true;
};

// Models Layer 2 (`Builds`) in memory: `checkSwitch` / `makeCurrent` enforce `Writes(target) >= Reader(cur)` (so
// 5/5 -> 3/3 is refused).
class FormatAwarePlacement final : public handover::PlacementPort {
public:
    std::string cur = kB1;
    std::string prev;
    int switches = 0;
    std::map<std::string, BuildSpec> specs{
        {kB1, {3, 3, true}},
        {kB2, {5, 3, true}},
        {kB3, {5, 5, true}},
    };

    int active(std::string* current, std::string* previous, builds::Result& r) override {
        r = {};
        *current = cur;
        *previous = prev;
        return builds::kExitOk;
    }

    int checkSwitch(const std::string& hash, builds::Result& r, bool allowUntested) override {
        r = {};
        const auto it = specs.find(hash);
        if (it == specs.end()) {
            r.err.push_back("build " + hash + " is not placed");
            return r.exit = builds::kExitRefused;
        }
        if (!allowUntested && !it->second.tested) {
            r.err.push_back("build " + hash + " is untested");
            return r.exit = builds::kExitRefused;
        }
        if (!cur.empty()) {
            const auto cit = specs.find(cur);
            if (cit != specs.end() && it->second.writes < cit->second.reader) {
                r.err.push_back("forward switch refuses downgrading below current build's reader version");
                return r.exit = builds::kExitRefused;
            }
        }
        return r.exit = builds::kExitOk;
    }

    int makeCurrent(const std::string& hash, builds::Result& r, bool allowUntested) override {
        const int rc = checkSwitch(hash, r, allowUntested);
        if (rc != builds::kExitOk) {
            return rc;
        }
        if (hash != cur) {
            prev = cur;
            cur = hash;
            ++switches;
        }
        return r.exit = builds::kExitOk;
    }
};

class FakeGate final : public supervision::HandoverGate {
public:
    bool isLockedByOther() override { return false; }
    store::Status resumeIfNeeded(bool) override { return store::Status::ok(); }
};

class FakeSupChild final : public supervision::ChildPort {
public:
    supervision::ChildObs current;
    std::map<std::string, int> spawnsOf;

    store::Status inspect(supervision::ChildObs* out) override {
        *out = current;
        return store::Status::ok();
    }

    store::Status spawn(const std::string& expectedBuild, std::uint64_t, supervision::ChildObs* out) override {
        ++spawnsOf[expectedBuild];
        current.state = supervision::ChildState::Serving;
        current.build = expectedBuild;
        current.exitCode = 0;
        *out = current;
        return store::Status::ok();
    }

    store::Status drainToExit() override {
        current.state = supervision::ChildState::Exited;
        current.exitCode = kDrainExit;
        return store::Status::ok();
    }

    store::Status stopToExit() override {
        current.state = supervision::ChildState::Exited;
        current.exitCode = 0;
        return store::Status::ok();
    }

    int consumeExit() override {
        const int c = current.exitCode;
        current = {};
        return c;
    }
};

void testCrashedBuildStartsAgain() {
    // B3 (5/5) is current with B1 (3/3) as previous; B3 crashes each time it serves. The supervisor starts B3 again
    // after each exit (Takeover.tla SupReap), and nothing puts B1 back: `current` stays B3 and B1 is never spawned.
    store::MemFs fs;
    FormatAwarePlacement placement;
    placement.cur = kB3;
    placement.prev = kB1;
    FakeGate gate;
    FakeSupChild child;

    std::uint64_t clockMs = 1000;
    bool stopSig = false;
    int steps = 0;
    int backoffs = 0;

    supervision::Options opts;
    opts.now_ms = [&] { return clockMs; };
    opts.sleep_ms = [&](std::uint64_t d) { clockMs += d; };
    opts.stop_requested = [&] { return stopSig; };
    opts.hook = [&](const std::string& step) {
        if (++steps > 200) {
            std::fprintf(stderr, "FAIL: SupervisorLoop ran past 200 hook steps\n");
            std::exit(1);
        }
        if (step == "backoff") {
            ++backoffs;
        }
        if (step == "watch" && child.current.state == supervision::ChildState::Serving) {
            if (child.spawnsOf[kB3] >= 5) {
                stopSig = true;
            } else {
                child.current.state = supervision::ChildState::Exited;
                child.current.exitCode = 1;
            }
        }
    };

    bool refused = false;
    opts.service_refused = &refused;
    supervision::SupervisorLoop sup(fs, placement, gate, child, "/supervise", opts);
    supervision::Result r;
    const int rc = sup.run(r);
    CHECK(rc == supervision::kExitOk);
    CHECK(!refused);
    CHECK(child.spawnsOf[kB3] == 5);
    CHECK(child.spawnsOf.count(kB1) == 0);
    CHECK(backoffs == 4);
    CHECK(placement.cur == kB3);
    CHECK(placement.prev == kB1);
    CHECK(placement.switches == 0);
    std::uint64_t sz = 0;
    CHECK(fs.size("/supervise/state", sz).code() == store::Status::Code::NotFound);
}

void testMigrationGuardsInMemory() {
    store::MemFs fs;
    {
        std::unique_ptr<store::Store> oldSt;
        CHECK(store::Store::open(fs, "/home/.nexus/store", {}, oldSt).is_ok());
        store::Change mk;
        mk.kind = store::Change::Kind::SetInfo;
        mk.info.ai_name = "alice";
        mk.info.harness = "claude";
        store::Change app;
        app.kind = store::Change::Kind::Append;
        app.entry = store::Entry{1, "hello-from-old-layout", true};
        const store::Change batch[] = {mk, app};
        CHECK(oldSt->commit(oldSt->next_session(), batch).is_ok());
    }
    const std::string drv = "{\"drivers\":[]}\n";
    CHECK(fs.write_new("/home/.nexus/drivers", store::Bytes(drv.begin(), drv.end())).is_ok());

    // Live old server answers on ~/.nexus/server.sock -> Failed (without conflict), nothing moved.
    {
        migration::Options mopts;
        mopts.old_server_live = [] { return true; };
        migration::Report rep;
        const store::Status s = migration::migrateOldLayout(fs, "/home/.nexus", "/home/.nexus/server", mopts, &rep);
        CHECK(!s.is_ok() && !rep.conflict && !rep.migrated);
        std::uint64_t sz = 0;
        CHECK(fs.size("/home/.nexus/drivers", sz).is_ok());
        CHECK(fs.size("/home/.nexus/server/drivers", sz).code() == store::Status::Code::NotFound);
    }

    // Old server stops -> migrates once cleanly and preserves session in /home/.nexus/server/store.
    {
        migration::Options mopts;
        mopts.old_server_live = [] { return false; };
        migration::Report rep;
        CHECK(migration::migrateOldLayout(fs, "/home/.nexus", "/home/.nexus/server", mopts, &rep).is_ok());
        CHECK(rep.migrated);

        std::unique_ptr<store::Store> newSt;
        CHECK(store::Store::open(fs, "/home/.nexus/server/store", {}, newSt).is_ok());
        CHECK(newSt->sessions().size() == 1);
        CHECK(newSt->sessions().begin()->second.transcript.size() == 1);
        CHECK(newSt->sessions().begin()->second.transcript[0].text == "hello-from-old-layout");
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "all";
    if (group == "all" || group == "crashed_build_starts_again") {
        testCrashedBuildStartsAgain();
    }
    if (group == "all" || group == "migration_guards") {
        testMigrationGuardsInMemory();
    }
    std::printf("takeover_test (%s): %d checks passed\n", group.c_str(), gChecks);
    return 0;
}
