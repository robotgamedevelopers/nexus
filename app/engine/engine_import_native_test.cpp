// Row 5.3: the engine opens what the importer wrote, and reads v1's sessions from it as its own.
//
// - a made-up v1 with three sessions (app/migration/tests/importer_v1_fixture.h) imports and the engine opens it
// - the driver manager holds every session, each transcript whole with every entry's time
// - the bus holds the three sessions under v1's ids and opens no new one for alder or birch
// - the engine mints its own server id at that first open, keeps v1's as the predecessor, and stamps the imported
//   sessions with its own id; the time of each entry is still in the record it re-wrote
// - a message to <v1 server id>.1 reaches session 1: v1's identities resolve through the predecessor
// - a second open keeps the same server id
#include "app/engine/engine.h"
#include "app/bus/traits.h"
#include "app/drivers/sessions.h"
#include "app/migration/importer.h"
#include "app/migration/importer_v1_state.h"
#include "app/migration/tests/importer_v1_fixture.h"

#include <cstdio>
#include <filesystem>
#include <string>

#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace mig = nexus::app::migration;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

}  // namespace

int main() {
    std::string base = (fs::current_path() / "engine-import-native-XXXXXX").string();
    if (::mkdtemp(base.data()) == nullptr) {
        std::fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    char resolved[PATH_MAX];
    if (::realpath(base.c_str(), resolved) != nullptr) base = resolved;
    const std::string v1 = base + "/v1", to = base + "/v2";
    mig::testing::make_v1_with_sessions(v1);
    const std::string v1_id = mig::v1_server_id(mig::testing::kFixtureEpoch);

    mig::ImportOptions o;
    o.from = v1;
    o.to = to;
    mig::ImportReport rep;
    const auto imported = mig::run_import(o, rep);
    check(imported.ok(), "the import succeeds: " + imported.message);

    std::string first_id;
    {
        nexus::app::bus::ManualClock clock(mig::testing::kT0 + 60'000);  // no real time in a unit test
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = to;
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto st = eng.open(false);
        check(st.ok(), "the engine opens the import: " + st.what);
        if (st.ok()) {
            first_id = eng.server_guid();
            check(!first_id.empty() && first_id != v1_id, "the engine minted its own server id");

            const auto ids = eng.drivers().session_ids();
            check(ids.size() == 3, "the driver manager holds the three sessions (" + std::to_string(ids.size()) + ")");
            const auto* a = eng.drivers().session("1");
            check(a != nullptr && a->transcript.size() == 6, "alder's session has its six entries");
            if (a != nullptr && a->transcript.size() == 6) {
                check(a->transcript[0].at_ms == mig::testing::kT0 + 1000 &&
                          a->transcript[5].at_ms == mig::testing::kT0 + 5000,
                      "each entry has its time");
                check(a->transcript[4].peer, "birch's message is peer talk");
                check(a->global_id == first_id + ".1", "the session is stamped with the engine's id");
            }
            const auto* b = eng.drivers().session("2");
            check(b != nullptr && b->transcript.size() == 2, "birch's session has its two entries");
            check(eng.drivers().session("3") != nullptr, "the archived session is there to load");

            const auto bs = eng.bus().snapshot();
            check(bs.sessions.size() == 3, "the bus has the three sessions and opened none for the roster (" +
                                               std::to_string(bs.sessions.size()) + ")");
            bool pred = false;
            for (const auto& p : bs.predecessors) pred = pred || (p.guid == v1_id && p.next_session == 4);
            check(pred, "v1's server id is the predecessor");

            nexus::app::bus::SendRequest req;
            req.from_session = 2;
            req.to = v1_id + ".1";
            req.subject = "Paint";
            req.body = "The paint is in the shed.";
            const auto sent = eng.bus().send(req);
            check(sent.status.ok && sent.target_session == 1,
                  "a message to v1's identity of session 1 reaches it: " + sent.status.message);

            nexus::app::store::Record rec;
            check(eng.store().get_into(std::string(nexus::app::drivers::DriverSessionManager::kSessionKind), "1", rec),
                  "the session's record is in the store");
            nexus::app::drivers::SessionSnapshot stored;
            check(nexus::app::drivers::decode_session_record(nexus::app::store::ByteSpan(rec.value), stored).is_ok() &&
                      stored.transcript.size() >= 6 && stored.transcript[3].at_ms == mig::testing::kT0 + 3000,
                  "the record the engine keeps still holds the entries' times");
        }
        eng.close();
    }
    {
        nexus::app::bus::ManualClock clock(mig::testing::kT0 + 120'000);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = to;
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto st = eng.open(false);
        check(st.ok(), "the engine opens it again: " + st.what);
        if (st.ok()) check(eng.server_guid() == first_id, "and keeps the server id it minted");
        eng.close();
    }

    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures != 0) {
        std::fprintf(stderr, "app_engine_import_native_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_engine_import_native_test: all checks passed\n");
    return 0;
}
