// Trace walk binding app/engine/models/ImportHold.tla to the real import, release and server: a seeded walk on a made-up v1
// that owes everything v1 can. After every step it records what is on disk and what the server says; TLC checks the record
// (ImportHoldTrace). A cut import and a cut release are a child process that ends at that step. The server's end between the
// hold's transaction and the removal of the word's file is made here, by putting the file back. What the switch script does
// (clear, the way back) is done here as it does it: the state directory is moved aside.
//
// --faulty-eager records, at one held step, that an AI may start: Matches must be violated.
#include "app/engine/engine.h"
#include "app/engine/import_hold.h"
#include "app/migration/importer.h"
#include "app/migration/homes_check.h"
#include "app/migration/importer_gate.h"
#include "app/migration/tests/importer_homes_fixture.h"
#include "walk.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
namespace mig = nexus::app::migration;
namespace ae = nexus::app::engine;
namespace store = nexus::app::store;

struct EndAtImport final : mig::ImportObserver {
    explicit EndAtImport(unsigned n) : left(n) {}
    void on_step(std::string_view step, std::string_view) override {
        if ((step == "start" || step == "write_kind" || step == "seal") && left-- == 0) ::_exit(9);
    }
    unsigned left;
};
struct EndAtRelease final : mig::GateObserver {
    void on_step(std::string_view step, const store::Store*) override {
        if (step == "locked") ::_exit(9);
    }
};
// Runs it in a child, which is to end at the step it is cut at.
template <class F>
bool cut_in_child(F&& f) {
    std::fflush(nullptr);
    const pid_t pid = ::fork();
    if (pid == 0) {
        f();
        ::_exit(0);
    }
    int st = 0;
    return pid > 0 && ::waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 9;
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    std::error_code ec;
    const fs::path base = fs::absolute("import-hold-walk-" + std::to_string(args.seed) + args.faulty);
    fs::remove_all(base, ec);
    fs::create_directories(base);
    const std::string v1 = base / "v1", to = base / "v2";
    {
        // The five harnesses' conversations, and a prompt of the person's that waits: something to compare and something owed.
        char host[256] = {};
        (void)::gethostname(host, sizeof host - 1);
        auto st = mig::testing::make_v1_with_homes(v1, base / "homes", ae::server_machine("", host));
        st.sessions.at(4).queue.push_back("Water them.");
        mig::testing::put_v1_store(v1, st);
    }
    fs::create_directories(v1 + "-home");
    const auto os = store::make_os_fs();
    nexus::app::bus::ManualClock clock(mig::testing::kT0 + 90'000);
    ae::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.clock_override = &clock;
    std::unique_ptr<ae::UnifiedServerEngine> server;
    walk::Random rnd(args.seed);
    std::vector<std::string> records;
    int asides = 0;
    bool faulted = false, v1_runs = false, saved = false;
    std::string wrong;

    const auto dir_of = [&]() -> std::string {
        mig::ImportState s = mig::ImportState::NotStarted;
        if (!mig::import_state_of(*os, to, s).ok()) return "unreadable";
        return s == mig::ImportState::NotStarted ? "none" : s == mig::ImportState::Complete ? "whole" : "partial";
    };
    const auto record = [&](const char* op, const std::string& arg) {
        const std::string dir = dir_of();
        bool owed = false, hold = false, may = false;
        if (dir == "whole") {
            std::unique_ptr<store::Store> own;
            store::OpenOptions ro;
            ro.create_if_missing = false;
            ro.read_only = true;
            if (!server && !store::Store::open(*os, to + "/store", ro, own).is_ok()) wrong = "the store does not open";
            const store::Store* st = server ? &server->store() : own.get();
            if (st != nullptr) {
                hold = st->get(ae::kImportHoldKind, ae::kImportHoldKey).has_value();
                for (const char* k : {mig::kV1GatedWakeKind, mig::kV1PendingKind, mig::kV1GatedMailKind, mig::kV1GatedEndedWorkKind}) {
                    owed = owed || !st->keys(k).empty();
                }
            }
        }
        if (server) may = server->drivers().start_driver("1").message().find("no AI starts yet") == std::string::npos;
        if (args.faulty == "eager" && !faulted && server && !may) may = faulted = true;
        records.push_back(std::string("[op |-> \"") + op + "\", arg |-> \"" + arg + "\", dir |-> \"" + dir + "\", owed |-> " +
                          walk::boolean(owed) + ", hold |-> " + walk::boolean(hold) + ", waiting |-> " +
                          walk::boolean(dir == "whole" && fs::exists(to + "/" + mig::kHomesToCheck)) + ", go |-> " +
                          walk::boolean(fs::exists(to + "/" + ae::kImportGoFile)) + ", server |-> \"" +
                          (!server ? "down" : server->import_held() ? "held" : "free") + "\", may |-> " + walk::boolean(may) + "]");
    };
    const auto import_ = [&](mig::ImportObserver* seen) {
        mig::ImportOptions o;
        o.from = v1;
        o.home_dir = v1 + "-home";
        o.to = to;
        o.observer = seen;
        mig::ImportReport rep;
        return mig::run_import(o, rep);
    };
    const auto release_ = [&](mig::GateObserver* seen) {
        mig::GateOptions g;
        g.from = v1;
        g.to = to;
        g.observer = seen;
        mig::GateReport rep;
        return mig::release_v1_gate(g, rep);
    };
    const auto expect = [&](bool ok, const std::string& what) {
        if (!ok && wrong.empty()) wrong = what;
    };

    const auto bring = [&](bool cut) {
        if (v1_runs) return;
        if (dir_of() != "none") {
            expect(!import_(nullptr).ok(), "a second import was not refused");
            return record("refused", "import");
        }
        if (cut) {
            const unsigned at = rnd.below(12);
            expect(cut_in_child([&] { EndAtImport end(at); (void)import_(&end); }), "the import did not end where it was cut");
            return record("import", "cut");
        }
        const auto st = import_(nullptr);
        expect(st.ok(), "the import: " + st.message);
        record("import", "end");
    };
    const auto release = [&](bool cut) {
        const std::string dir = dir_of();
        if (dir == "none") return;
        if (dir == "partial" || server) {
            expect(!release_(nullptr).ok(), "a release was not refused");
            return record("refused", "release");
        }
        if (cut) {
            expect(cut_in_child([&] { EndAtRelease end; (void)release_(&end); }), "the release did not end where it was cut");
            return record("release", "cut");
        }
        const auto st = release_(nullptr);
        expect(st.ok(), "the release: " + st.message);
        record("release", "end");
    };
    const auto compare = [&] {
        if (dir_of() != "whole") return;
        mig::HomesCheckReport rep;
        const auto st = mig::check_homes(v1, to, rep);
        expect(st.ok(), "the comparison: " + st.message);
        record("compare", "-");
    };
    // The switch script's: its clone is not made here.
    const auto save = [&] {
        if (dir_of() != "whole") return;
        saved = true;
        record("save", "-");
    };
    const auto word = [&] {
        if (dir_of() != "whole" || !saved) return;
        std::ofstream(to + "/" + ae::kImportGoFile).flush();
        record("word", "-");
    };
    const auto down = [&] {
        server->close();
        server.reset();
    };
    // The server's end after its transaction and before the file is gone.
    const auto cut_after = [&](const char* op, bool was_held) {
        if (!was_held || server->import_held()) return record(op, "end");
        down();
        std::ofstream(to + "/" + ae::kImportGoFile).flush();
        record(op, "cut");
    };
    const auto open = [&](bool cut) {
        if (server || v1_runs || dir_of() == "none") return;
        server = std::make_unique<ae::UnifiedServerEngine>(cfg);
        const bool held = records.back().find("hold |-> TRUE") != std::string::npos;
        const auto st = server->open(false);
        if (dir_of() == "partial") {
            expect(!st.ok(), "a partial import was opened");
            server.reset();
            return record("refused", "open");
        }
        expect(st.ok(), "the open: " + st.what);
        if (cut) return cut_after("open", held);
        record("open", "end");
    };
    const auto tick = [&](bool cut) {
        if (!server || !server->import_held()) return;
        clock.advance(rnd.below(3) * mig::testing::kHourMs);
        (void)server->tick_bus();
        if (cut) return cut_after("tick", true);
        record("tick", "end");
    };
    const auto close = [&] {
        if (!server) return;
        down();
        record("close", "-");
    };
    const auto aside = [&] { fs::rename(to, base / ("aside-" + std::to_string(asides++))); };
    const auto clear = [&] {
        if (dir_of() != "partial") return;
        aside();
        record("clear", "-");
    };
    const auto back = [&] {
        if (server || dir_of() == "none") return;
        aside();
        v1_runs = true;
        saved = false;
        record("back", "-");
    };
    const auto stop_v1 = [&] {
        if (!v1_runs) return;
        v1_runs = false;
        record("stop-v1", "-");
    };

    record("init", "-");
    // By seed, one opening always played: (0) the switch as it is meant; (1) every step cut once; (2) the word before the
    // release; (3) the way back while it is held, and the switch again; (4) the server ends as the hold does.
    switch (args.seed % 5) {
        case 0: bring(false); release(false); open(false); tick(false); save(); word(); tick(false); compare(); tick(false); release(false); close(); open(false); break;
        case 1: bring(true); open(false); release(false); clear(); bring(false); release(true); open(false); close(); release(false); break;
        case 2: bring(false); save(); compare(); word(); open(false); tick(false); release(false); close(); release(false); open(false); break;
        case 3: bring(false); release(false); open(false); close(); back(); stop_v1(); bring(false); bring(false); break;
        default: bring(false); release(false); open(false); compare(); save(); word(); tick(true); open(false); word(); close(); open(true); break;
    }
    for (int tries = 0; static_cast<int>(records.size()) - 1 < args.steps && tries < 400 && wrong.empty(); ++tries) {
        switch (rnd.below(15)) {
            case 0: bring(rnd.below(3) == 0); break;
            case 1: case 2: release(rnd.below(4) == 0); break;
            case 3: word(); break;
            case 4: case 5: open(rnd.below(3) == 0); break;
            case 6: case 7: tick(rnd.below(3) == 0); break;
            case 8: close(); break;
            case 9: clear(); break;
            case 11: case 12: compare(); break;
            case 13: save(); break;
            case 10: if (rnd.below(2) == 0) back(); break;
            default: stop_v1(); break;
        }
    }
    if (server) down();
    fs::remove_all(base, ec);
    if (!wrong.empty()) {
        std::fprintf(stderr, "import_hold_walk: %s (after %zu steps)\n", wrong.c_str(), records.size());
        return 1;
    }
    return walk::write(args.out, "ImportHoldTraceData", records, "") ? 0 : 1;
}
