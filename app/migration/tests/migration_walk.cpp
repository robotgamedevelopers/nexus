// Seeded C++17 trace walker binding nexus::app::migration::HandoverEngine to V1ToV2HandoverTrace.tla.
#include "../handover.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace nexus::app::migration;

namespace {

struct TraceRecord {
    std::string op;
    std::string domain;
    bool observed = true;
    std::string phase;
    std::string active_engine;
    std::string service_owner;
    int v1_disk_hash = 1;
    int v1_baseline_hash = 0;
    bool v1_bootable = true;
    bool v1_concurrent_dirty = false;
    bool a2_committed = false;
    std::string l3_last_good = "v1";
    std::string l3_probation = "none";
    std::string cutover_marker = "absent";
    bool v2_fenced = true;
    std::uint64_t v1_epoch_writes = 0;
    std::uint64_t v2_live_writes = 0;
};

class WalkObserver final : public HandoverObserver {
public:
    void attach(const HandoverEngine* eng) { eng_ = eng; }

    void on_step(std::string_view op, std::string_view domain) override {
        TraceRecord r;
        r.op = std::string(op);
        r.domain = std::string(domain);
        r.observed = true;
        r.phase = phase_tla_name(eng_->phase());
        r.active_engine = engine_tla_name(eng_->active_engine());
        r.service_owner = service_owner_tla_name(eng_->service_owner());
        r.v1_disk_hash = eng_->v1_disk_hash();
        r.v1_baseline_hash = eng_->v1_baseline_hash();
        r.v1_bootable = eng_->v1_bootable();
        r.v1_concurrent_dirty = eng_->v1_concurrent_dirty();
        r.a2_committed = eng_->a2_committed();
        r.l3_last_good = eng_->l3_last_good();
        r.l3_probation = eng_->l3_probation();
        r.cutover_marker = marker_tla_name(eng_->cutover_marker());
        r.v2_fenced = eng_->v2_fenced();
        r.v1_epoch_writes = eng_->v1_epoch_writes();
        r.v2_live_writes = eng_->v2_live_writes();
        records.push_back(std::move(r));
        if (after_step) after_step(op);
    }

    std::vector<TraceRecord> records;
    // Runs after a step is recorded: the uncertain marker fault (row 3.8) is planted at "unfence", after the L3
    // commit and before the committed marker's write.
    std::function<void(std::string_view)> after_step;

private:
    const HandoverEngine* eng_ = nullptr;
};

class FailingActivateController final : public ServiceController {
public:
    Status activate_v2(const HandoverOptions&, std::vector<std::string>& actions_out) override {
        actions_out.push_back("systemctl --user stop nexus-server.service");
        return Status::IoError("simulated systemctl start failure");
    }
    Status restore_v1(const HandoverOptions&, std::vector<std::string>& actions_out) override {
        actions_out.push_back("systemctl --user daemon-reload");
        actions_out.push_back("systemctl --user start nexus-server.service");
        return Status::Ok();
    }
};

// One failed durable write in the commit after activation (row 3.8, JOBS-1), planted the way the after-commit check
// plants it: activate_v2 succeeds and on the way blocks the next write of cutover.marker (a non-empty directory at
// its temporary path, which core::platform::durable_replace refuses) or the removal of v2.fenced (the fence turned
// into a non-empty directory). The fault is one-shot: restore_v1, which the boot's rollback calls before it writes
// the rolled_back marker, takes the blocker away again (and puts the fence file back for the fence fault).
enum class CommitFault { Marker, Fence };

class CommitFaultController final : public ServiceController {
public:
    explicit CommitFaultController(CommitFault fault) : fault_(fault) {}
    Status activate_v2(const HandoverOptions& opts, std::vector<std::string>& actions_out) override {
        actions_out.push_back("walk: activate_v2, planting a " + std::string(name()) + " fault");
        std::error_code ec;
        if (fault_ == CommitFault::Fence) fs::remove(fence(opts), ec);
        fs::create_directories(blocker(opts) / "keep", ec);
        planted = !ec;
        return Status::Ok();
    }
    Status restore_v1(const HandoverOptions& opts, std::vector<std::string>& actions_out) override {
        actions_out.push_back("walk: restore_v1, clearing the fault");
        std::error_code ec;
        fs::remove_all(blocker(opts), ec);
        if (fault_ == CommitFault::Fence) {
            std::ofstream f(fence(opts), std::ios::binary | std::ios::trunc);
            f << "walk: the fence the planted fault blocked\n";
        }
        return Status::Ok();
    }
    const char* name() const { return fault_ == CommitFault::Marker ? "cutover.marker" : "v2.fenced"; }
    bool planted = false;

private:
    static fs::path fence(const HandoverOptions& opts) { return fs::path(opts.v2_root_dir) / "v2.fenced"; }
    fs::path blocker(const HandoverOptions& opts) const {
        return fault_ == CommitFault::Marker ? fs::path(opts.v2_root_dir) / "cutover.marker.tmp" : fence(opts);
    }
    CommitFault fault_;
};

void seed_minimal_v1(const std::string& root, HandoverOptions& opts) {
    const std::string srv = root + "/.nexus/server";
    const std::string cli = root + "/.nexus/client";
    fs::create_directories(srv + "/nexus-config");
    fs::create_directories(srv + "/store");
    fs::create_directories(cli);
    fs::create_directories(root + "/svc");

    {
        std::ofstream f(srv + "/nexus-config/accounts.json");
        f << R"({"version":2,"accounts":[{"name":"work","provider":"claude","billing":"subscription"}]})";
    }
    {
        std::ofstream f(srv + "/nexus-config/ais.json");
        f << R"({"version":2,"ais":[{"name":"emma","admin":true,"limit":false,"accounts":["work"],"default":"work"}]})";
    }
    {
        std::ofstream f(cli + "/config");
        f << "server localhost\n";
    }
    {
        std::ofstream f(root + "/svc/nexus-server.service");
        f << "[Service]\nExecStart=/usr/bin/nexus-server supervise\n";
    }

    opts.v1.host = HostKind::Linux;
    opts.v1.home_dir = root;
    opts.v1.v1_server_dir = srv;
    opts.v1.v1_client_dir = cli;
    opts.v1.server_service_unit_path = root + "/svc/nexus-server.service";
    opts.v2_root_dir = root + "/v2";
    opts.test_faults.allow_dry_run_controller = true;

    // A made-up installed v2 boot tree, as `nexus-core install-boot` and `install` leave it: the boot program, the
    // current link naming a 16-hex build, and that build's core. The cutover C1 check stays on: every attempt below
    // passes it for real (and the cutover leaves the tree in place, so every later attempt passes it too).
    const std::string core_dir = opts.v2_root_dir + "/core";
    const std::string build_id = "00000000000000a5";
    fs::create_directories(core_dir + "/cores/" + build_id);
    {
        std::ofstream f(core_dir + "/boot");
        f << "made-up v2 boot\n";
    }
    {
        std::ofstream f(core_dir + "/current");
        f << build_id << "\n";
    }
    {
#if defined(_WIN32)
        std::ofstream f(core_dir + "/cores/" + build_id + "/core.exe");
#else
        std::ofstream f(core_dir + "/cores/" + build_id + "/core");
#endif
        f << "made-up v2 core\n";
    }
    opts.v2_boot_executable = core_dir + "/boot";
}

// The migration's one clock, fixed: the walk takes no real time.
nexus::app::bus::ManualClock& walk_clock() {
    static nexus::app::bus::ManualClock clock(1'796'600'000'000ull);
    return clock;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-NAME]\n", argv[0]);
        return 2;
    }
    const unsigned long seed = std::strtoul(argv[1], nullptr, 10);
    const std::size_t target_steps = static_cast<std::size_t>(std::strtoul(argv[2], nullptr, 10));
    const std::string out_path = argv[3];
    std::string faulty;
    if (argc >= 5) faulty = argv[4];

    std::mt19937_64 rng(seed);
    std::vector<TraceRecord> all_records;

    TraceRecord init_rec;
    init_rec.op = "init";
    init_rec.phase = "V1Running";
    init_rec.active_engine = "v1";
    init_rec.service_owner = "v1";
    all_records.push_back(init_rec);

    static std::atomic<std::uint64_t> walk_seq{0};
#if defined(_WIN32)
    const unsigned long wpid = static_cast<unsigned long>(_getpid());
#else
    const unsigned long wpid = static_cast<unsigned long>(::getpid());
#endif
    const auto wtick = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path work_path = fs::current_path() /
        ("walk_single_" + std::to_string(wpid) + "_" + std::to_string(wtick) + "_" +
         std::to_string(walk_seq.fetch_add(1, std::memory_order_relaxed)));
    struct WalkCleanup { fs::path p; ~WalkCleanup() { std::error_code ec; fs::remove_all(p, ec); } } work_guard{work_path};
    const std::string work = work_path.string();
    std::error_code ec;
    fs::remove_all(work, ec);
    HandoverOptions opts;
    seed_minimal_v1(work, opts);
    opts.v1.clock = &walk_clock();

    WalkObserver obs;
    HandoverEngine eng(&obs);
    obs.attach(&eng);

    // A faulty walk that never reached its fault proves nothing, whatever TLC then says of its trace: each faulty
    // cutover below must leave the mark its fault makes in the records it adds, or the walk exits 1 by name.
    std::size_t fault_from = 0;
    auto fault_reached = [&](const char* name, bool (*marks)(const TraceRecord&)) -> bool {
        for (std::size_t i = fault_from; i < obs.records.size(); ++i) {
            if (marks(obs.records[i])) return true;
        }
        std::fprintf(stderr,
                     "app_migration_walk: seed %lu: --faulty-%s: the fault was never reached (the faulty cutover "
                     "added %zu records, ending in phase %s, marker %s)\n",
                     seed, name, obs.records.size() - fault_from, phase_tla_name(eng.phase()),
                     marker_tla_name(eng.cutover_marker()));
        return false;
    };

    if (faulty == "--faulty-incomplete") {
        while (obs.records.size() < target_steps) {
            (void)eng.dry_run(opts);
        }
        opts.test_faults.trace_bug = TraceBug::IncompleteImport;
        fault_from = obs.records.size();
        (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
        // Reached: probation entered with the import short of every domain.
        if (!fault_reached("incomplete", [](const TraceRecord& r) {
                return r.op == "enter_probation" && !r.a2_committed;
            })) {
            return 1;
        }
    } else if (faulty == "--faulty-unhealthy") {
        while (obs.records.size() < target_steps) {
            (void)eng.dry_run(opts);
        }
        opts.test_faults.trace_bug = TraceBug::PromoteUnhealthy;
        fault_from = obs.records.size();
        (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return false; });
        // Reached: v2 committed without its health probe passing.
        if (!fault_reached("unhealthy", [](const TraceRecord& r) { return r.op == "faulty_unhealthy"; })) return 1;
    } else if (faulty == "--faulty-early_swap") {
        while (obs.records.size() < target_steps) {
            (void)eng.dry_run(opts);
        }
        opts.test_faults.trace_bug = TraceBug::EarlyUnitSwap;
        fault_from = obs.records.size();
        (void)eng.execute_cutover(opts, [](const std::string&, std::string& why) {
            why = "probe failed after early unit swap";
            return false;
        });
        // Reached: probation entered with the live units already handed to v2.
        if (!fault_reached("early_swap", [](const TraceRecord& r) {
                return r.op == "enter_probation" && r.service_owner == "v2_staged";
            })) {
            return 1;
        }
    } else if (!faulty.empty()) {
        std::fprintf(stderr, "app_migration_walk: unknown fault %s (incomplete, unhealthy or early_swap)\n",
                     faulty.c_str());
        return 2;
    } else {
        while (obs.records.size() + 45 < target_steps) {
            (void)eng.dry_run(opts);
        }
        // The commit faults (row 3.8, JOBS-1) come before a seeded attempt (slot 0 to 4, before attempts 1 to 5):
        // the cutover must report the failure by name and fail stop, never committed; the boot after it
        // (recover_interrupted) rolls back to v1.
        const unsigned marker_slot = static_cast<unsigned>(rng() % 5);
        const unsigned fence_slot = static_cast<unsigned>(rng() % 5);
        auto commit_fault = [&](CommitFault fault) -> bool {
            CommitFaultController ctrl(fault);
            opts.service_controller = &ctrl;
            fault_from = obs.records.size();
            const HandoverReport rep =
                eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
            opts.service_controller = nullptr;
            const bool marker = fault == CommitFault::Marker;
            if (!fault_reached(marker ? "marker" : "fence", marker
                    ? +[](const TraceRecord& r) { return r.op == "marker_write_failed"; }
                    : +[](const TraceRecord& r) { return r.op == "fence_remove_failed"; })) {
                return false;
            }
            if (rep.status.ok() || rep.status.message.find(ctrl.name()) == std::string::npos ||
                eng.phase() != HandoverPhase::CutoverProbation) {
                std::fprintf(stderr,
                             "app_migration_walk: seed %lu: the %s fault was reported as %s (%s), phase %s; want a "
                             "failure naming %s and a stop in probation\n",
                             seed, ctrl.name(), status_code_name(rep.status.code), rep.status.message.c_str(),
                             phase_tla_name(eng.phase()), ctrl.name());
                return false;
            }
            opts.service_controller = &ctrl;
            (void)eng.recover_interrupted(opts);
            opts.service_controller = nullptr;
            if (eng.phase() != HandoverPhase::RolledBackToV1) {
                std::fprintf(stderr, "app_migration_walk: seed %lu: the boot after the %s fault left phase %s\n",
                             seed, ctrl.name(), phase_tla_name(eng.phase()));
                return false;
            }
            (void)eng.accept_v1_live_write();
            return true;
        };
        auto commit_faults_at = [&](unsigned slot) -> bool {
            if (slot == marker_slot && !commit_fault(CommitFault::Marker)) return false;
            if (slot == fence_slot && !commit_fault(CommitFault::Fence)) return false;
            return true;
        };
        if (!commit_faults_at(0)) return 1;
        // Attempt 1: fail health probe -> automatic rollback with live unit untouched
        (void)eng.execute_cutover(opts, [](const std::string&, std::string& why) {
            why = "simulated probe timeout";
            return false;
        });
        const std::size_t w1 = 1 + (rng() % 2);
        for (std::size_t i = 0; i < w1; ++i) (void)eng.accept_v1_live_write();
        if (!commit_faults_at(1)) return 1;

        // Attempt 2: real concurrent v1 draft write during health probe -> fail-closed ConcurrentV1Mutation!
        (void)eng.execute_cutover(opts, [&](const std::string&, std::string&) {
            std::ofstream f(opts.v1.v1_client_dir + "/kept-drafts.txt", std::ios::app);
            f << "concurrent draft line\n";
            return true;
        });
        fs::remove(opts.v1.v1_client_dir + "/kept-drafts.txt", ec);
        (void)eng.accept_v1_live_write();
        if (!commit_faults_at(2)) return 1;

        // Attempt 3: ServiceController activation failure -> rolls back unit bytes + restore_v1!
        {
            FailingActivateController fail_ctrl;
            opts.service_controller = &fail_ctrl;
            (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
            opts.service_controller = nullptr;
        }
        (void)eng.accept_v1_live_write();
        if (!commit_faults_at(3)) return 1;

        // Attempt 4: crash mid-import (after the third domain the staging code staged) -> automatic rollback to v1
        opts.test_faults.crash_at = CrashPoint::MidImport;
        (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
        opts.test_faults.crash_at = CrashPoint::None;
        (void)eng.accept_v1_live_write();
        if (!commit_faults_at(4)) return 1;

        // Attempt 5, by seed: L9 Rescue from a failed probe with v1 unbootable (seed % 3 == 0); L9 Rescue from an
        // abort BEFORE probation with v1 unbootable (seed % 3 == 1: the model allowed no such step until row 5.5);
        // or commit v2 and take v2 live writes.
        if (seed % 3 == 0) {
            opts.test_faults.v1_unbootable = true;
            (void)eng.execute_cutover(opts, [](const std::string&, std::string& why) {
                why = "probe failed and v1 unbootable";
                return false;
            });
            // A boot in L9 Rescue: the marker is not "committed", so recovery rolls back again (and stays in rescue).
            (void)eng.recover_interrupted(opts);
        } else if (seed % 3 == 1) {
            opts.test_faults.v1_unbootable = true;
            opts.test_faults.crash_at = CrashPoint::AfterSnapshot;
            fault_from = obs.records.size();
            (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
            // Reached: an abort before probation, with v1 unbootable, ending in L9 Rescue.
            if (!fault_reached("pre-probation-unbootable", [](const TraceRecord& r) {
                    return r.op == "abort_pre" && !r.v1_bootable && r.phase == "L9Rescue";
                })) {
                return 1;
            }
            // L9 Rescue is where this walk ends (seed % 3 == 0 walks the boot out of it); the dry runs above padded it.
        } else {
            // On seed 2 (seed % 3 == 2 and seed / 3 even) the committed marker's write is uncertain (renamed,
            // directory sync failed): the cutover fails stop, reported uncertain, and the boot reads "committed" and
            // keeps v2 (POSIX only: the fault is a directory mode). Seed 5 commits cleanly.
#if defined(_WIN32)
            const bool uncertain = false;
#else
            const bool uncertain = seed % 3 == 2 && (seed / 3) % 2 == 0;
            if (uncertain && ::geteuid() == 0) {
                std::fprintf(stderr, "app_migration_walk: seed %lu: the uncertain marker fault is a directory mode, "
                                     "which root ignores: run the walk as an unprivileged user\n", seed);
                return 1;
            }
#endif
            if (uncertain) {
                // Once the fence is off, the v2 root is left writable and searchable but not readable (0300): the
                // marker's rename lands and durable_replace's final directory sync (an open of the directory for
                // reading) fails. Root ignores the mode, hence the check above. The mode is put back after.
                obs.after_step = [&](std::string_view op) {
                    if (op != "unfence") return;
                    std::error_code pec;
                    fs::permissions(opts.v2_root_dir, fs::perms::owner_write | fs::perms::owner_exec,
                                    fs::perm_options::replace, pec);
                };
                fault_from = obs.records.size();
                const HandoverReport rep =
                    eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
                obs.after_step = nullptr;
                fs::permissions(opts.v2_root_dir, fs::perms::owner_all, fs::perm_options::replace, ec);
                if (!fault_reached("marker_uncertain",
                                   [](const TraceRecord& r) { return r.op == "marker_write_uncertain"; })) {
                    return 1;
                }
                if (rep.status.code != StatusCode::Uncertain || eng.phase() != HandoverPhase::CutoverProbation) {
                    std::fprintf(stderr,
                                 "app_migration_walk: seed %lu: the uncertain marker write was reported as %s (%s), "
                                 "phase %s; want uncertain and a stop in probation\n",
                                 seed, status_code_name(rep.status.code), rep.status.message.c_str(),
                                 phase_tla_name(eng.phase()));
                    return 1;
                }
            } else {
                (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
            }
            // A boot after a seeded number of v2 writes (at once after the uncertain write): "committed" on disk
            // keeps v2 and every write it took.
            const std::size_t drawn = static_cast<std::size_t>(rng() % 3);
            const std::size_t boot_after = uncertain ? 0 : drawn;
            bool booted = false;
            // A live write v2 refuses records no step: stop by name, never ask again for ever (a cutover that did
            // not commit left this loop spinning, and the model check with no time limit never ended).
            while (obs.records.size() < target_steps || !booted) {
                if (!booted && eng.v2_live_writes() >= boot_after) {
                    booted = true;
                    const HandoverReport rec = eng.recover_interrupted(opts);
                    if (!rec.status.ok() || eng.phase() != HandoverPhase::V2Committed || eng.v2_fenced()) {
                        std::fprintf(stderr,
                                     "app_migration_walk: seed %lu: the boot after a committed cutover left phase %s, "
                                     "marker %s, v2 %s (%s)\n",
                                     seed, phase_tla_name(eng.phase()), marker_tla_name(eng.cutover_marker()),
                                     eng.v2_fenced() ? "fenced" : "unfenced", rec.status.message.c_str());
                        return 1;
                    }
                    continue;
                }
                const Status wst = eng.accept_v2_live_write(opts.v2_root_dir);
                if (!wst.ok()) {
                    std::fprintf(stderr,
                                 "app_migration_walk: seed %lu: v2 refused a live write after the cutover that was to "
                                 "commit (phase %s, marker %s, records %zu of %zu): %s\n",
                                 seed, phase_tla_name(eng.phase()), marker_tla_name(eng.cutover_marker()),
                                 obs.records.size(), target_steps, wst.message.c_str());
                    return 1;
                }
            }
        }
    }

    for (const auto& r : obs.records) all_records.push_back(r);

    std::string module_name = fs::path(out_path).stem().string();
    std::ofstream out(out_path);
    out << "---- MODULE " << module_name << " ----\n";
    out << "Trace == <<\n";
    for (std::size_t i = 0; i < all_records.size(); ++i) {
        const auto& r = all_records[i];
        out << "  [op |-> \"" << r.op << "\""
            << ", domain |-> \"" << r.domain << "\""
            << ", observed |-> " << (r.observed ? "TRUE" : "FALSE")
            << ", phase |-> \"" << r.phase << "\""
            << ", activeEngine |-> \"" << r.active_engine << "\""
            << ", serviceOwner |-> \"" << r.service_owner << "\""
            << ", v1DiskHash |-> " << r.v1_disk_hash
            << ", v1BaselineHash |-> " << r.v1_baseline_hash
            << ", v1Bootable |-> " << (r.v1_bootable ? "TRUE" : "FALSE")
            << ", v1ConcurrentDirty |-> " << (r.v1_concurrent_dirty ? "TRUE" : "FALSE")
            << ", a2Committed |-> " << (r.a2_committed ? "TRUE" : "FALSE")
            << ", l3LastGood |-> \"" << r.l3_last_good << "\""
            << ", l3Probation |-> \"" << r.l3_probation << "\""
            << ", cutoverMarker |-> \"" << r.cutover_marker << "\""
            << ", v2Fenced |-> " << (r.v2_fenced ? "TRUE" : "FALSE")
            << ", v1EpochWrites |-> " << r.v1_epoch_writes
            << ", v2LiveWrites |-> " << r.v2_live_writes
            << "]" << (i + 1 < all_records.size() ? "," : "") << "\n";
    }
    out << ">>\n====\n";
    out.close();

    std::printf("app_migration_walk: seed %lu wrote records %zu\n", seed, all_records.size());
    return 0;
}
