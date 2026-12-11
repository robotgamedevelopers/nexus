// Seeded C++17 trace walker binding nexus::app::migration::HandoverEngine to V1ToV2HandoverTrace.tla.
#include "../handover.h"
#include "fs.h"
#include "platform/platform.h"
#include "record/record.h"
#include "store.h"

#include <algorithm>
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
#include <memory>
#include <random>
#include <set>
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
    bool v1_quiesced = false;
    bool v1_bootable = true;
    bool v1_concurrent_dirty = false;
    std::set<std::string> imported;
    bool a2_committed = false;
    std::string l3_last_good = "v1";
    std::string l3_probation = "none";
    std::set<std::string> l3_shun;
    std::string cutover_marker = "absent";
    std::string v2_health = "none";
    bool v2_fenced = true;
    std::uint64_t v1_epoch_writes = 0;
    std::uint64_t v2_live_writes = 0;
    std::uint64_t attempts = 0;
};

struct WalkGroundTruth {
    HandoverOptions opts;
    std::string initial_v1_unit_bytes;
    std::string initial_accounts_sha;
    std::string initial_ais_sha;
    std::string initial_client_cfg_sha;
    std::string initial_baseline_sha256;
};

std::string file_sha256_or_empty(const std::string& path) {
    std::string bytes;
    if (!nexus::core::platform::read_file(path, 16 * 1024 * 1024, bytes).ok()) return {};
    return sha256_hex_str(bytes);
}

std::string trim_eol(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

std::string format_tla_str_set(const std::set<std::string>& items) {
    std::string out = "{";
    bool first = true;
    for (const auto& item : items) {
        if (!first) out += ", ";
        out += "\"" + item + "\"";
        first = false;
    }
    out += "}";
    return out;
}

bool lock_held_by_engine(const std::string& lock_path) {
    std::error_code ec;
    if (!fs::exists(lock_path, ec)) return false;
    AdvisoryFileLock probe;
    Status st = AdvisoryFileLock::try_acquire_exclusive(lock_path, probe);
    if (st.ok()) {
        probe.release();
        return false;
    }
    return st.code == StatusCode::Busy;
}

class WalkObserver final : public HandoverObserver {
public:
    explicit WalkObserver(const WalkGroundTruth& gt) : gt_(gt) {}
    void attach(const HandoverEngine* eng) { eng_ = eng; }

    void on_step(std::string_view op, std::string_view domain) override {
        const HandoverPhase p = eng_->phase();
        TraceRecord r;
        r.op = std::string(op);
        r.domain = std::string(domain);
        r.observed = true;
        r.phase = phase_tla_name(p);
        r.active_engine = engine_tla_name(eng_->active_engine());

        // 1. Real v1 data tree SHA-256 on disk.
        const std::string acc_sha = file_sha256_or_empty(gt_.opts.v1.v1_server_dir + "/nexus-config/accounts.json");
        const std::string ais_sha = file_sha256_or_empty(gt_.opts.v1.v1_server_dir + "/nexus-config/ais.json");
        const std::string cfg_sha = file_sha256_or_empty(gt_.opts.v1.v1_client_dir + "/config");
        r.v1_disk_hash = (acc_sha == gt_.initial_accounts_sha &&
                          ais_sha == gt_.initial_ais_sha &&
                          cfg_sha == gt_.initial_client_cfg_sha)
                             ? 1
                             : 2;

        // 2. Real <v2_root_dir>/v1-baseline.sha256 on disk.
        auto disk_baseline_ok = [&]() -> bool {
            std::string txt;
            if (!nexus::core::platform::read_file(gt_.opts.v2_root_dir + "/v1-baseline.sha256", 256, txt).ok())
                return false;
            return trim_eol(std::move(txt)) == gt_.initial_baseline_sha256;
        };
        if (p == HandoverPhase::V1Running || p == HandoverPhase::DryRunOk || p == HandoverPhase::Quiesced) {
            r.v1_baseline_hash = 0;
        } else if (p == HandoverPhase::Snapshotted || p == HandoverPhase::Importing ||
                   p == HandoverPhase::CutoverProbation || p == HandoverPhase::V2Committed) {
            r.v1_baseline_hash = disk_baseline_ok() ? 1 : 0;
        } else {
            r.v1_baseline_hash = (eng_->v1_baseline_hash() == 0) ? 0 : (disk_baseline_ok() ? 1 : 0);
        }

        // 3. Real OS advisory locks (.cutover.lock, kept-drafts.lock, composers.lock).
        r.v1_quiesced = lock_held_by_engine(gt_.opts.v1.v1_server_dir + "/.cutover.lock") &&
                        lock_held_by_engine(gt_.opts.v1.v1_client_dir + "/kept-drafts.lock") &&
                        lock_held_by_engine(gt_.opts.v1.v1_client_dir + "/composers.lock");

        r.v1_bootable = eng_->v1_bootable();

        // 4. Real concurrent v1 draft file on disk.
        std::error_code ec;
        const bool disk_dirty_draft = fs::exists(gt_.opts.v1.v1_client_dir + "/kept-drafts.txt", ec);
        const bool active_cutover = (p == HandoverPhase::Importing || p == HandoverPhase::CutoverProbation ||
                                     p == HandoverPhase::V2Committed);
        r.v1_concurrent_dirty = eng_->v1_concurrent_dirty() || (active_cutover && disk_dirty_draft);

        // 5. Real live service unit file vs v1 initial & v2 staged bytes on disk.
        std::string disk_unit, staged_unit;
        const bool have_disk_unit =
            nexus::core::platform::read_file(gt_.opts.v1.server_service_unit_path, 1024 * 1024, disk_unit).ok();
        const bool have_staged_unit =
            nexus::core::platform::read_file(gt_.opts.v2_root_dir + "/service-staged/v2-server.unit",
                                             1024 * 1024, staged_unit)
                .ok();
        if (p == HandoverPhase::L9Rescue) {
            r.service_owner = "rescue";
        } else if (p == HandoverPhase::V2Committed) {
            r.service_owner = (have_disk_unit && have_staged_unit &&
                               disk_unit == staged_unit && disk_unit != gt_.initial_v1_unit_bytes)
                                  ? "v2"
                                  : "v1";
        } else if (!have_disk_unit || disk_unit != gt_.initial_v1_unit_bytes) {
            r.service_owner = "v2_staged";
        } else if (op == "stage_units" && have_staged_unit &&
                   eng_->service_owner() == ServiceOwner::V2Staged) {
            r.service_owner = "v2_staged";
        } else {
            r.service_owner = "v1";
        }

        // 6. Imported domains & real A2 Store + A3 Vault on disk.
        r.imported = eng_->imported_domains();
        auto disk_a2_ready = [&]() -> bool {
            std::error_code aec;
            if (!fs::exists(gt_.opts.v2_root_dir + "/store", aec) ||
                !fs::exists(gt_.opts.v2_root_dir + "/vault", aec))
                return false;
            auto disk_fs = nexus::app::store::make_os_fs();
            nexus::app::store::OpenOptions store_opts;
            store_opts.read_only = true;
            store_opts.create_if_missing = false;
            std::unique_ptr<nexus::app::store::Store> store;
            if (!nexus::app::store::Store::open(*disk_fs, gt_.opts.v2_root_dir + "/store", store_opts, store).is_ok())
                return false;
            const bool ok = !store->list("account").empty() && !store->list("ai").empty();
            (void)store->close();
            return ok;
        };
        if (p == HandoverPhase::CutoverProbation || p == HandoverPhase::V2Committed ||
            ((p == HandoverPhase::RolledBackToV1 || p == HandoverPhase::L9Rescue) && eng_->a2_committed())) {
            r.a2_committed = disk_a2_ready();
        } else {
            r.a2_committed = false;
        }

        // 7. Real L3 CoreRecord on disk (<v2_root_dir>/core).
        const std::string l3_dir = gt_.opts.v2_root_dir + "/core";
        std::error_code lec;
        const bool l3_exists = fs::exists(l3_dir, lec);
        if (p == HandoverPhase::V1Running || p == HandoverPhase::DryRunOk ||
            p == HandoverPhase::Quiesced || p == HandoverPhase::Snapshotted) {
            r.l3_last_good = "v1";
            r.l3_probation = "none";
            r.l3_shun.clear();
        } else if (!l3_exists) {
            r.l3_last_good = (eng_->v1_baseline_hash() == 0) ? "v1" : "missing_l3";
            r.l3_probation = "none";
            r.l3_shun.clear();
        } else {
            nexus::core::record::CoreRecord rec;
            if (!nexus::core::record::load(l3_dir, rec).ok()) {
                r.l3_last_good = "corrupt_l3";
                r.l3_probation = "corrupt_l3";
                r.l3_shun.clear();
            } else {
                r.l3_last_good = (rec.last_good.id == gt_.opts.v2_build_id) ? "v2" : "v1";
                r.l3_probation = rec.probation.active ? "v2" : "none";
                const bool disk_shun_v2 = std::any_of(
                    rec.shun.begin(), rec.shun.end(),
                    [&](const auto& s) { return s.id == gt_.opts.v2_build_id; });
                if ((eng_->v2_shunned() && disk_shun_v2) ||
                    (p == HandoverPhase::V2Committed && disk_shun_v2)) {
                    r.l3_shun.insert("v2");
                }
            }
        }

        // 8. Real <v2_root_dir>/cutover.marker on disk.
        std::string marker_txt;
        const bool have_marker =
            nexus::core::platform::read_file(gt_.opts.v2_root_dir + "/cutover.marker", 256, marker_txt).ok();
        marker_txt = trim_eol(std::move(marker_txt));
        if (p == HandoverPhase::V1Running || p == HandoverPhase::DryRunOk ||
            p == HandoverPhase::Quiesced || p == HandoverPhase::Snapshotted) {
            if (have_marker && (marker_txt == "staged" || marker_txt == "probation" || marker_txt == "committed")) {
                r.cutover_marker = marker_txt;
            } else {
                r.cutover_marker = "absent";
            }
        } else {
            r.cutover_marker = have_marker ? marker_txt : "absent";
        }

        // 9. Real <v2_root_dir>/v2.fenced on disk.
        std::error_code fec;
        if (p == HandoverPhase::V1Running || p == HandoverPhase::DryRunOk || p == HandoverPhase::Quiesced) {
            r.v2_fenced = !fs::exists(gt_.opts.v2_root_dir, fec) ||
                          fs::exists(gt_.opts.v2_root_dir + "/v2.fenced", fec);
        } else {
            r.v2_fenced = fs::exists(gt_.opts.v2_root_dir + "/v2.fenced", fec);
        }

        r.v2_health = eng_->v2_health();
        r.v1_epoch_writes = eng_->v1_epoch_writes();
        r.v2_live_writes = eng_->v2_live_writes();
        r.attempts = eng_->attempts();
        records.push_back(std::move(r));
    }

    std::vector<TraceRecord> records;

private:
    const HandoverEngine* eng_ = nullptr;
    const WalkGroundTruth& gt_;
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
    opts.allow_dry_run_controller = true;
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

    WalkGroundTruth gt;
    gt.opts = opts;
    if (!nexus::core::platform::read_file(opts.v1.server_service_unit_path, 1024 * 1024, gt.initial_v1_unit_bytes).ok()) {
        std::fprintf(stderr, "app_migration_walk: failed reading seeded v1 unit\n");
        return 2;
    }
    gt.initial_accounts_sha = file_sha256_or_empty(opts.v1.v1_server_dir + "/nexus-config/accounts.json");
    gt.initial_ais_sha = file_sha256_or_empty(opts.v1.v1_server_dir + "/nexus-config/ais.json");
    gt.initial_client_cfg_sha = file_sha256_or_empty(opts.v1.v1_client_dir + "/config");
    V1World init_world;
    if (!load_v1_world(opts.v1, init_world).ok()) {
        std::fprintf(stderr, "app_migration_walk: failed loading initial v1 world\n");
        return 2;
    }
    gt.initial_baseline_sha256 = init_world.baseline_manifest.combined_sha256;

    WalkObserver obs(gt);
    HandoverEngine eng(&obs);
    obs.attach(&eng);

    if (faulty == "--faulty-incomplete") {
        while (obs.records.size() < target_steps) {
            (void)eng.dry_run(opts);
        }
        opts.trace_bug = TraceBug::IncompleteImport;
        (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
    } else if (faulty == "--faulty-unhealthy") {
        while (obs.records.size() < target_steps) {
            (void)eng.dry_run(opts);
        }
        opts.trace_bug = TraceBug::PromoteUnhealthy;
        (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return false; });
    } else if (faulty == "--faulty-early_swap") {
        while (obs.records.size() < target_steps) {
            (void)eng.dry_run(opts);
        }
        opts.trace_bug = TraceBug::EarlyUnitSwap;
        (void)eng.execute_cutover(opts, [](const std::string&, std::string& why) {
            why = "probe failed after early unit swap";
            return false;
        });
    } else {
        while (obs.records.size() + 45 < target_steps) {
            (void)eng.dry_run(opts);
        }
        // Attempt 1: fail health probe -> automatic rollback with live unit untouched
        (void)eng.execute_cutover(opts, [](const std::string&, std::string& why) {
            why = "simulated probe timeout";
            return false;
        });
        const std::size_t w1 = 1 + (rng() % 2);
        for (std::size_t i = 0; i < w1; ++i) (void)eng.accept_v1_live_write();

        // Attempt 2: real concurrent v1 draft write during health probe -> fail-closed ConcurrentV1Mutation!
        (void)eng.execute_cutover(opts, [&](const std::string&, std::string&) {
            std::ofstream f(opts.v1.v1_client_dir + "/kept-drafts.txt", std::ios::app);
            f << "concurrent draft line\n";
            return true;
        });
        fs::remove(opts.v1.v1_client_dir + "/kept-drafts.txt", ec);
        (void)eng.accept_v1_live_write();

        // Attempt 3: ServiceController activation failure -> rolls back unit bytes + restore_v1!
        {
            FailingActivateController fail_ctrl;
            opts.service_controller = &fail_ctrl;
            (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
            opts.service_controller = nullptr;
        }
        (void)eng.accept_v1_live_write();

        // Attempt 4: crash mid-import -> automatic rollback to v1
        opts.crash_at = CrashPoint::MidImport;
        (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
        opts.crash_at = CrashPoint::None;
        (void)eng.accept_v1_live_write();

        // Attempt 5: either commit v2 + v2 live writes, or enter L9 Rescue on seed % 3 == 0
        if (seed % 3 == 0) {
            opts.v1_bootable_on_rollback = false;
            (void)eng.execute_cutover(opts, [](const std::string&, std::string& why) {
                why = "probe failed and v1 unbootable";
                return false;
            });
        } else {
            (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
            while (obs.records.size() < target_steps) {
                (void)eng.accept_v2_live_write(opts.v2_root_dir);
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
            << ", v1Quiesced |-> " << (r.v1_quiesced ? "TRUE" : "FALSE")
            << ", v1Bootable |-> " << (r.v1_bootable ? "TRUE" : "FALSE")
            << ", v1ConcurrentDirty |-> " << (r.v1_concurrent_dirty ? "TRUE" : "FALSE")
            << ", imported |-> " << format_tla_str_set(r.imported)
            << ", a2Committed |-> " << (r.a2_committed ? "TRUE" : "FALSE")
            << ", l3LastGood |-> \"" << r.l3_last_good << "\""
            << ", l3Probation |-> \"" << r.l3_probation << "\""
            << ", l3Shun |-> " << format_tla_str_set(r.l3_shun)
            << ", cutoverMarker |-> \"" << r.cutover_marker << "\""
            << ", v2Health |-> \"" << r.v2_health << "\""
            << ", v2Fenced |-> " << (r.v2_fenced ? "TRUE" : "FALSE")
            << ", v1EpochWrites |-> " << r.v1_epoch_writes
            << ", v2LiveWrites |-> " << r.v2_live_writes
            << ", attempts |-> " << r.attempts
            << "]" << (i + 1 < all_records.size() ? "," : "") << "\n";
    }
    out << ">>\n====\n";
    out.close();

    std::printf("app_migration_walk: seed %lu wrote records %zu\n", seed, all_records.size());
    return 0;
}
