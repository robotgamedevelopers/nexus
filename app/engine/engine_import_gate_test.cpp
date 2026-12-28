// Row 5.1: the engine opens what the importer finished, and refuses what it did not.
//
// - a complete import of a made-up v1 roster opens, and the engine seats the imported AIs
// - an import cut off part way (a faulting file system under the real run) leaves the marker; the engine's open
//   refuses it by name and makes nothing in it (no store, no vault, no work directories)
// - removing the half import and importing again opens
#include "app/engine/engine.h"
#include "app/bus/traits.h"
#include "app/migration/importer.h"
#include "app/migration/tests/importer_test_fs.h"

#include "app/store/fs.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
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

void put(const std::string& path, const std::string& bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
}

std::string open_engine(const std::string& dir) {
    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);  // no real time in a unit test
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto st = eng.open(false);
    if (!st.ok()) return st.what.empty() ? "refused" : st.what;
    check(eng.vault().find_seat("alder") != nullptr, "the imported admin AI has a seat");
    check(eng.vault().find_seat("birch") != nullptr, "the imported second AI has a seat");
    check(eng.broker().directory().server_dir.empty(), "v1 was not seen stopped: its grants are still read where they are");
    eng.close();
    return {};
}

}  // namespace

int main() {
    // Inside the test's own working directory.
    std::string base = (fs::current_path() / "engine-import-XXXXXX").string();
    if (::mkdtemp(base.data()) == nullptr) {
        std::fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    char resolved[PATH_MAX];
    if (::realpath(base.c_str(), resolved) != nullptr) base = resolved;
    const std::string v1 = base + "/v1";
    put(v1 + "/nexus-config/accounts.json",
        "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\","
        "\"billing\":\"subscription\"}]}\n");
    put(v1 + "/nexus-config/ais.json",
        "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"],\"admin\":true},"
        "{\"name\":\"birch\",\"accounts\":[\"acct-north\"],\"admin\":false}]}\n");

    {
        mig::ImportOptions o;
        o.from = v1;
        o.to = base + "/whole";
        mig::ImportReport rep;
        const auto st = mig::run_import(o, rep);
        check(st.ok(), "a complete import: " + st.message);
        const std::string err = open_engine(o.to);
        check(err.empty(), "the engine opens a complete import: " + err);
    }
    {
        // Write 4 is the second roster file: the marker and part of the roster are on disk.
        std::optional<nexus::app::migration::testing::FaultFs> fault;
        mig::ImportOptions o;
        o.from = v1;
        o.to = base + "/cut";
        o.wrap_v2_fs = [&fault](nexus::app::store::Fs& pinned) -> nexus::app::store::Fs* {
            fault.emplace(pinned, 4);
            return &*fault;
        };
        mig::ImportReport rep;
        check(!mig::run_import(o, rep).ok() && fault && fault->failed, "the cut-off import fails");
        check(fs::exists(o.to + "/" + mig::kImportMarkerName), "the cut-off import is marked");
        const std::string err = open_engine(o.to);
        check(err.find("did not finish") != std::string::npos, "the engine refuses it by name: " + err);
        check(!fs::exists(o.to + "/store") && !fs::exists(o.to + "/vault") && !fs::exists(o.to + "/work"),
              "the refused open made nothing in the directory");

        std::error_code ec;
        fs::remove_all(o.to, ec);
        mig::ImportOptions again;
        again.from = v1;
        again.to = o.to;
        check(mig::run_import(again, rep).ok(), "importing again after removing the half import succeeds");
        const std::string reopened = open_engine(o.to);
        check(reopened.empty(), "the engine opens it then: " + reopened);
    }

    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures != 0) {
        std::fprintf(stderr, "app_engine_import_gate_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_engine_import_gate_test: all checks passed\n");
    return 0;
}
