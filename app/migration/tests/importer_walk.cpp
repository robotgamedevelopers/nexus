// Seeded trace walk binding the real importer (run_import, import_state_of, check_state_dir_openable) to
// app/migration/models/V1ImportTrace.tla. Usage: importer_walk SEED STEPS OUT.tla [--faulty-open-incomplete |
// --faulty-blind-write | --faulty-no-verify]
//
// Each step is one of: an import run (from a good or a bad made-up v1 directory, sometimes cut off at a chosen write
// by a faulting file system), an engine open (through the engine's own gate), an engine close, or the person clearing
// --to. The importer's observer records the code's state after each of its steps; the walk records its own steps.
// Every record carries the directory's state as import_state_of reads it off the disk, the marker and receipt as they
// are on disk, and whether either v1 tree differs from how it began.
//
// The walk also plays a v1 that is still running: during a run's read of v1 it may change a v1 file, as v1 does (a
// whole file written anew and renamed over the old, or a record appended), and records v1_write with hit: whether that
// changed something this read of v1 had already read (ais.json after the roster's read, edges rewritten after the
// house's read), or not (before the read, or a record appended to an append-only house file).
//
// --faulty-open-incomplete opens the engine without its gate: the trace then holds an open of a marked directory,
// which the model does not allow (TLC reports the step as a deadlock).
// --faulty-blind-write changes a file no kind reads and records it as a hit: the code then takes its snapshot where
// the model must read again (TLC reports a deadlock).
// --faulty-no-verify runs an import with the snapshot's check turned off (ImportOptions::test_skip_verify) while v1
// replaces ais.json after the roster read it: the real code takes a stale snapshot, and TLC must report the step.
#include "../importer.h"
#include "../v1_parsers.h"
#include "importer_test_fs.h"
#include "importer_v1_fixture.h"

#include "../../store/fs.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;

namespace {

struct Record {
    std::string op;
    std::string kind;
    std::string dir;
    std::string run;
    std::set<std::string> written;
    bool marker = false;
    bool receipt = false;
    bool engine_open = false;
    bool v1_changed = false;
    bool hit = false;
    int attempt = 0;
};

// When, during a run, the walk's v1 changes one of its files.
enum class V1Plan {
    None,
    BeforeRead,     // at begin: ais.json replaced before anything is read (no hit)
    AfterBuild,     // after the build kind's read: ais.json replaced before the roster reads it (no hit)
    AfterRoster,    // after the roster's read: ais.json replaced (a hit), on the first read of v1 only
    EveryRoster,    // the same on every read of v1: the run gives up (a hit each time)
    AppendHouse,    // after the house's read: a record appended to edges (no hit: v1 only appends there)
    RewriteHouse,   // after the house's read: edges rewritten in place (a hit), on the first read only
    AppendLog,      // after the sessions kind's read: a message appended to store/log, which the bus messages kind reads
                    // next (no hit: v1 only appends there)
    Blind,          // --faulty-blind-write: a file no kind reads replaced, recorded as a hit
};

void put(const std::string& path, const std::string& bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
}

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string tree_hash(const std::string& root) {
    std::vector<std::string> lines;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        struct stat st{};
        const std::string p = it->path().string();
        if (::lstat(p.c_str(), &st) != 0) continue;
        std::string line = p + " " + std::to_string(st.st_mode) + " " + std::to_string(st.st_size);
        if (S_ISREG(st.st_mode)) line += " " + sha256_hex_str(slurp(p));
        if (S_ISLNK(st.st_mode)) line += " " + fs::read_symlink(p, ec).string();
        lines.push_back(line);
    }
    std::sort(lines.begin(), lines.end());
    std::string all;
    for (const auto& l : lines) all += l + "\n";
    return all;
}

// The good v1 is the made-up one with everything the kinds carry (importer_v1_fixture.h: the roster, sessions with
// their transcripts and bus mail, notes with the board, a file and timers), and a config with a dashboard, so that
// every kind writes in the walk and a cut can fall inside any of them. The bad one's roster refuses.
void make_v1(const std::string& v1, bool good) {
    if (good) {
        nexus::app::migration::testing::make_v1_with_sessions(v1);
        put(v1 + "/config", "dashboard http://board.example:8080/ Sprint board\n");
        return;
    }
    put(v1 + "/nexus-config/accounts.json",
        "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"}]}\n");
    put(v1 + "/nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"../up\"}]}\n");
    // v1.0.80's layout: current -> builds/active/current -> a pair -> a placed build with its formats; the house.
    put(v1 + "/house/edges", "nexus-house-edges 1\nkind=report\tid=e1\tai=alder\n");
    const std::string build = "b1d0c0ffee000000000000000000000000000000000000000000000000000002";
    put(v1 + "/builds/" + build + "/formats", "format store-record 3 3\nformat store-snapshot 4 4\n");
    std::error_code ec;
    fs::create_directories(v1 + "/builds/pair-" + build + "-none", ec);
    fs::create_symlink("../" + build, v1 + "/builds/pair-" + build + "-none/current", ec);
    fs::create_symlink("pair-" + build + "-none", v1 + "/builds/active", ec);
    fs::create_symlink("builds/active/current", v1 + "/current", ec);
}

class Walk final : public ImportObserver {
public:
    Walk(std::string to, std::string good, std::string bad)
        : to_(std::move(to)), good_(std::move(good)), bad_(std::move(bad)), os_(nexus::app::store::make_os_fs()) {
        good_hash_ = tree_hash(good_);
        bad_hash_ = tree_hash(bad_);
    }

    void on_step(std::string_view step, std::string_view kind) override {
        if (step == "begin") {
            run_ = "reading";
            attempt_ = 1;
        } else if (step == "v1_changed") {
            ++attempt_;
            kind = {};  // the path or the reason: not needed by the model, and kept out of the TLA+ strings
        } else if (step == "verified") run_ = "verified";
        else if (step == "refuse") run_ = "refused";
        else if (step == "start") {
            run_ = "writing";
            written_.clear();
        } else if (step == "write_kind") written_.insert(std::string(kind));
        else if (step == "seal") run_ = "sealed";
        else if (step == "unmark") run_ = "done";
        record(std::string(step), std::string(kind));
        if (run_ == "reading") act_as_v1(step, kind);
    }

    // v1, still running, changes a file at the planned point of the run's read of it.
    void act_as_v1(std::string_view step, std::string_view kind) {
        const std::string v1 = from_;
        const bool first = attempt_ == 1;
        bool hit = false;
        if (plan_ == V1Plan::BeforeRead && step == "begin") {
            replace_file(v1 + "/nexus-config/ais.json");
        } else if (plan_ == V1Plan::AfterBuild && step == "read_kind" && kind == "v1_build" && first) {
            replace_file(v1 + "/nexus-config/ais.json");
        } else if ((plan_ == V1Plan::AfterRoster && first) || plan_ == V1Plan::EveryRoster) {
            if (step != "read_kind" || kind != "roster") return;
            replace_file(v1 + "/nexus-config/ais.json");
            hit = true;
        } else if (plan_ == V1Plan::AppendHouse && step == "read_kind" && kind == "house" && first) {
            std::ofstream(v1 + "/house/edges", std::ios::binary | std::ios::app) << "kind=told\tid=e1\tai=alder\n";
        } else if (plan_ == V1Plan::RewriteHouse && step == "read_kind" && kind == "house" && first) {
            // In place, the same length: the bytes v1 has are no longer what was read (the first record's first
            // letter, its case turned each time).
            std::fstream f(v1 + "/house/edges", std::ios::binary | std::ios::in | std::ios::out);
            f.seekg(20);
            const int was = f.get();
            f.seekp(20);
            f.put(was == 'k' ? 'K' : 'k');
            hit = true;
        } else if (plan_ == V1Plan::AppendLog && v1 == good_ && step == "read_kind" && kind == "sessions" && first) {
            // A message arrives between the two kinds that read v1's log: no change to what was read.
            nexus::app::migration::testing::v1_appends_message(v1, ++log_seq_);
        } else if (plan_ == V1Plan::Blind && step == "read_kind" && kind == "roster" && first) {
            replace_file(v1 + "/credits");  // read by no kind
            hit = true;
        } else {
            return;
        }
        // v1's own change is not the importer's: the "unchanged" baseline moves with it.
        if (v1 == good_) good_hash_ = tree_hash(good_);
        else bad_hash_ = tree_hash(bad_);
        record("v1_write");
        records.back().hit = hit;
    }

    // As v1 writes a file: the same bytes into a new file, renamed over the old (a new inode).
    static void replace_file(const std::string& path) {
        const std::string bytes = slurp(path);
        put(path + ".tmp", bytes);
        std::error_code ec;
        fs::rename(path + ".tmp", path, ec);
    }

    void record(const std::string& op, const std::string& kind = {}) {
        Record r;
        r.op = op;
        r.kind = kind;
        ImportState s = ImportState::Foreign;
        if (!import_state_of(*os_, to_, s).ok()) {
            std::fprintf(stderr, "importer_walk: import_state_of failed on %s\n", to_.c_str());
            std::exit(3);
        }
        r.dir = import_state_tla_name(s);
        r.run = run_;
        r.written = written_;
        struct stat st{};
        r.marker = ::lstat((to_ + "/" + kImportMarkerName).c_str(), &st) == 0;
        r.receipt = ::lstat((to_ + "/" + kImportReceiptName).c_str(), &st) == 0;
        r.engine_open = engine_open_;
        r.v1_changed = tree_hash(good_) != good_hash_ || tree_hash(bad_) != bad_hash_;
        r.attempt = attempt_;
        records.push_back(std::move(r));
    }

    void import(bool good, std::uint64_t fail_at, V1Plan plan = V1Plan::None, bool skip_verify = false) {
        std::optional<nexus::app::migration::testing::FaultFs> fault;
        plan_ = plan;
        from_ = good ? good_ : bad_;
        ImportOptions o;
        o.from = from_;
        o.to = to_;
        o.wrap_v2_fs = [&fault, fail_at](nexus::app::store::Fs& pinned) -> nexus::app::store::Fs* {
            fault.emplace(pinned, fail_at);
            return &*fault;
        };
        o.observer = this;
        o.test_skip_verify = skip_verify;
        ImportReport rep;
        const Status st = run_import(o, rep);
        if (!st.ok() && run_ != "refused") {
            if (!fault || !fault->failed) {
                std::fprintf(stderr, "importer_walk: a run failed without a fault: %s\n", st.message.c_str());
                std::exit(3);
            }
            run_ = "failed";
            record("crash");
        }
        plan_ = V1Plan::None;
    }

    // The writes a whole good run makes (a run never cut off, into a directory of its own): a cut is drawn from 1 to
    // past this, so it can fall at any write of any kind.
    std::uint64_t good_run_writes(const std::string& scratch) {
        std::optional<nexus::app::migration::testing::FaultFs> fault;
        ImportOptions o;
        o.from = good_;
        o.to = scratch;
        o.wrap_v2_fs = [&fault](nexus::app::store::Fs& pinned) -> nexus::app::store::Fs* {
            fault.emplace(pinned, 0);
            return &*fault;
        };
        ImportReport rep;
        const Status st = run_import(o, rep);
        if (!st.ok() || !fault) {
            std::fprintf(stderr, "importer_walk: the counting run failed: %s\n", st.message.c_str());
            std::exit(3);
        }
        std::error_code ec;
        fs::remove_all(scratch, ec);
        return fault->mutating_seen;
    }

    void engine_open(bool faulty) {
        if (engine_open_) return;
        if (!faulty && !check_state_dir_openable(to_).ok()) {
            record("engine_refused");
            return;
        }
        // What an engine's open leaves: its own state in the directory (the store), made if absent.
        std::error_code ec;
        fs::create_directories(to_ + "/store", ec);
        engine_open_ = true;
        record("engine_open");
    }

    void engine_close() {
        if (!engine_open_) return;
        engine_open_ = false;
        record("engine_close");
    }

    void clear() {
        if (engine_open_) return;
        std::error_code ec;
        fs::remove_all(to_, ec);
        written_.clear();
        record("clear");
    }

    std::vector<Record> records;

private:
    std::string to_, good_, bad_;
    std::unique_ptr<nexus::app::store::Fs> os_;
    std::string good_hash_, bad_hash_;
    std::string run_ = "idle";
    std::set<std::string> written_;
    bool engine_open_ = false;
    int attempt_ = 0;
    V1Plan plan_ = V1Plan::None;
    std::string from_;
    std::uint64_t log_seq_ = 2;  // the last record of the good v1's log
};

std::string tla_bool(bool b) { return b ? "TRUE" : "FALSE"; }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-open-incomplete]\n", argv[0]);
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
    const std::string out_path = argv[3];
    const bool faulty = argc > 4 && std::strcmp(argv[4], "--faulty-open-incomplete") == 0;
    const bool blind = argc > 4 && std::strcmp(argv[4], "--faulty-blind-write") == 0;
    const bool no_verify = argc > 4 && std::strcmp(argv[4], "--faulty-no-verify") == 0;
    if (argc > 4 && !faulty && !blind && !no_verify) {
        std::fprintf(stderr, "importer_walk: unknown fault %s\n", argv[4]);
        return 2;
    }

    // tlc.cmake runs the walk in a directory of its own.
    const std::string base = fs::absolute("importer-walk").string();
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    char resolved[PATH_MAX];
    const std::string root = ::realpath(base.c_str(), resolved) != nullptr ? std::string(resolved) : base;
    make_v1(root + "/v1-good", true);
    make_v1(root + "/v1-bad", false);

    Walk walk(root + "/v2", root + "/v1-good", root + "/v1-bad");
    const std::uint64_t writes = walk.good_run_writes(root + "/count");
    walk.record("init");
    nexus::app::store::Rng rng(seed);
    bool forced_open = false;
    bool forced_blind = false;
    bool forced_stale = false;
    while (walk.records.size() < steps || (faulty && !forced_open) || (blind && !forced_blind) ||
           (no_verify && !forced_stale)) {
        const std::uint64_t pick = rng.below(100);
        if (no_verify && !forced_stale && walk.records.size() > 4) {
            walk.engine_close();
            walk.clear();
            walk.import(true, 0, V1Plan::AfterRoster, true);
            forced_stale = true;
        } else if (blind && !forced_blind && walk.records.size() > 4) {
            walk.engine_close();
            walk.clear();
            walk.import(true, 0, V1Plan::Blind);
            forced_blind = true;
        } else if (faulty && !forced_open && walk.records.size() > 4) {
            // Leave a marked directory behind, then open it without the gate.
            walk.engine_close();
            walk.clear();
            walk.import(true, 3);
            walk.engine_open(true);
            forced_open = true;
        } else if (pick < 45) {
            const bool good = rng.below(10) < 7;
            const std::uint64_t fail_at = rng.below(2) == 0 ? 0 : 1 + rng.below(writes + 2);
            // Half the runs meet a v1 that is still running.
            const V1Plan plans[] = {V1Plan::BeforeRead, V1Plan::AfterBuild, V1Plan::AfterRoster, V1Plan::EveryRoster,
                                    V1Plan::AppendHouse, V1Plan::RewriteHouse, V1Plan::AppendLog};
            const V1Plan plan = rng.below(2) == 0 ? V1Plan::None : plans[rng.below(7)];
            walk.import(good, fail_at, plan);
        } else if (pick < 65) {
            walk.engine_open(false);
        } else if (pick < 80) {
            walk.engine_close();
        } else {
            walk.engine_close();
            walk.clear();
        }
    }

    std::ofstream out(out_path);
    out << "--------------------------- MODULE V1ImportTraceData ---------------------------\n";
    out << "EXTENDS Sequences\n";
    // The kinds the importer carries, from the code: V1ImportTrace.cfg binds the model's Kinds to these.
    out << "TraceKinds == {";
    {
        bool first_kind = true;
        for (const auto& k : default_import_kinds()) {
            out << (first_kind ? "" : ", ") << "\"" << k->name() << "\"";
            first_kind = false;
        }
    }
    out << "}\n";
    // The reads of v1 a run makes before it gives up on a v1 that keeps changing: V1ImportTrace.cfg binds MaxAttempts.
    out << "TraceAttempts == " << kImportSnapshotAttempts << "\n";
    out << "Trace == <<\n";
    for (std::size_t i = 0; i < walk.records.size(); ++i) {
        const auto& r = walk.records[i];
        std::string written = "{";
        bool first = true;
        for (const auto& k : r.written) {
            written += std::string(first ? "" : ", ") + "\"" + k + "\"";
            first = false;
        }
        written += "}";
        out << "  [op |-> \"" << r.op << "\", kind |-> \"" << r.kind << "\", dir |-> \"" << r.dir
            << "\", run |-> \"" << r.run << "\", written |-> " << written << ", marker |-> " << tla_bool(r.marker)
            << ", receipt |-> " << tla_bool(r.receipt) << ", engineOpen |-> " << tla_bool(r.engine_open)
            << ", v1Changed |-> " << tla_bool(r.v1_changed) << ", hit |-> " << tla_bool(r.hit)
            << ", attempt |-> " << r.attempt << "]" << (i + 1 < walk.records.size() ? "," : "")
            << "\n";
    }
    out << ">>\n";
    out << "=============================================================================\n";
    out.close();
    fs::remove_all(base, ec);
    std::printf("app_migration_importer_walk: seed %llu wrote records %zu\n", static_cast<unsigned long long>(seed),
                walk.records.size());
    return 0;
}
