// Seeded C++17 trace walker binding nexus::app::migration::HandoverEngine to V1ToV2HandoverTrace.tla.
#include "../handover.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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
        r.a2_committed = eng_->a2_committed();
        r.l3_last_good = eng_->l3_last_good();
        r.l3_probation = eng_->l3_probation();
        r.cutover_marker = marker_tla_name(eng_->cutover_marker());
        r.v2_fenced = eng_->v2_fenced();
        r.v1_epoch_writes = eng_->v1_epoch_writes();
        r.v2_live_writes = eng_->v2_live_writes();
        records.push_back(std::move(r));
    }

    std::vector<TraceRecord> records;

private:
    const HandoverEngine* eng_ = nullptr;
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

    // Emit initial state at cursor = 1
    TraceRecord init_rec;
    init_rec.op = "init";
    init_rec.phase = "V1Running";
    init_rec.active_engine = "v1";
    init_rec.service_owner = "v1";
    all_records.push_back(init_rec);

    std::size_t run_idx = 0;
    while (all_records.size() <= target_steps) {
        const std::string work = (fs::current_path() / ("walk_env_" + std::to_string(run_idx++))).string();
        std::error_code ec;
        fs::remove_all(work, ec);

        HandoverOptions opts;
        seed_minimal_v1(work, opts);

        WalkObserver obs;
        HandoverEngine eng(&obs);
        obs.attach(&eng);

        // Reset trace state requires single continuous trajectory!
        // Wait: in V1ToV2HandoverTrace.tla, Trace is ONE continuous execution from Init!
        break;
    }

    // Generate a continuous multi-attempt trace on one HandoverEngine instance!
    all_records.clear();
    all_records.push_back(init_rec);

    const std::string work = (fs::current_path() / "walk_single").string();
    std::error_code ec;
    fs::remove_all(work, ec);
    HandoverOptions opts;
    seed_minimal_v1(work, opts);

    WalkObserver obs;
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
    } else {
        while (obs.records.size() + 20 < target_steps) {
            (void)eng.dry_run(opts);
        }
        // Attempt 1: fail health probe -> automatic rollback to v1 + v1 live writes
        (void)eng.execute_cutover(opts, [](const std::string&, std::string& why) {
            why = "simulated probe timeout";
            return false;
        });
        const std::size_t w1 = 1 + (rng() % 3);
        for (std::size_t i = 0; i < w1; ++i) (void)eng.accept_v1_live_write();

        // Attempt 2: crash mid-import -> automatic rollback to v1 + v1 live writes
        opts.crash_at = CrashPoint::MidImport;
        (void)eng.execute_cutover(opts, [](const std::string&, std::string&) { return true; });
        opts.crash_at = CrashPoint::None;
        (void)eng.accept_v1_live_write();

        // Attempt 3: either commit v2 + v2 live writes, or enter L9 Rescue on seed % 3 == 0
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

    // Pad with dry_run or writes before terminal if needed, or ensure >= target_steps:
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
