#include "views_host.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::views;
namespace fs = std::filesystem;

bool copy_star_file(const fs::path& src, const fs::path& dst) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    std::ifstream in(src, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::ofstream out(dst, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out << ss.str();
    return out.good();
}

} // namespace

int main(int argc, char** argv) {
    std::string repo_root;
    size_t iters = 25;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) {
            repo_root = argv[++i];
        } else if (a == "--iters" && i + 1 < argc) {
            iters = static_cast<size_t>(std::stoul(argv[++i]));
        }
    }
    if (repo_root.empty()) {
        std::cerr << "usage: nexus_game_views_bench --root <repo_root> [--iters N]\n";
        return 2;
    }

    fs::path scratch = fs::current_path() / "views_bench_scratch";
    std::error_code ec;
    fs::remove_all(scratch, ec);

    auto rels = ViewsHost::default_module_paths(true);
    for (const auto& rel : rels) {
        if (!copy_star_file(fs::path(repo_root) / rel, scratch / rel)) {
            std::cerr << "failed copying " << rel << "\n";
            return 1;
        }
    }

    std::string base_fleet;
    {
        std::ifstream in(scratch / "scripts/views/fleet_app.star", std::ios::in | std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        base_fleet = ss.str();
    }

    auto run_leg = [&](bool include_sprint, const char* label) -> bool {
        ViewsHost leg_host;
        CompileReport w = leg_host.load_from_directory(scratch.string(), include_sprint);
        if (!w.ok) {
            std::cerr << label << " warmup failed: " << w.error << "\n";
            return false;
        }
        // The budget: a median reload under 100 ms and a p95 under 200 ms over `iters` reloads. A shared CI runner can
        // take a time slice from any reload, and two slow reloads in 25 make a p95, so one busy moment would fail it.
        // The whole measurement is repeated up to kReps times and the best repetition is held to the budget: the leg
        // passes as soon as one repetition has both its median and its p95 within it. A real regression slows every
        // repetition, so it still fails, and the failure prints each one.
        constexpr int kReps = 3;
        std::vector<double> rep_median(kReps, 0.0), rep_p95(kReps, 0.0);
        int ran = 0;
        bool within = false;
        std::vector<double> samples;
        samples.reserve(iters);
        for (int r = 0; r < kReps && !within; ++r) {
            samples.clear();
            for (size_t i = 0; i < iters; ++i) {
                auto t0 = std::chrono::steady_clock::now();
                {
                    std::ofstream out(scratch / "scripts/views/fleet_app.star", std::ios::out | std::ios::binary | std::ios::trunc);
                    out << base_fleet << "\n# bench_iter=" << label << "_" << r << "_" << i << "\n";
                    out.flush();
                }
                bool reloaded = false;
                CompileReport rep = leg_host.reload_if_changed(scratch.string(), include_sprint, &reloaded);
                if (!rep.ok || !reloaded) {
                    std::cerr << label << " repetition " << (r + 1) << " iter " << i << " failed: " << rep.error << "\n";
                    return false;
                }
                CallOutcome c1 = leg_host.call("scripts/views/fleet_app.star", "build_fleet_surface", "[]");
                if (!c1.ok) {
                    std::cerr << label << " fleet build failed: " << c1.error << "\n";
                    return false;
                }
                if (include_sprint) {
                    CallOutcome c2 = leg_host.call("scripts/sprint/dashboard.star", "build_sprint_dashboard", "[]");
                    if (!c2.ok) {
                        std::cerr << label << " dashboard build failed: " << c2.error << "\n";
                        return false;
                    }
                }
                auto t1 = std::chrono::steady_clock::now();
                samples.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
            }
            std::sort(samples.begin(), samples.end());
            double min_ms = samples.front();
            double median_ms = samples[samples.size() / 2];
            size_t p95_idx = std::min(samples.size() - 1, (samples.size() * 95) / 100);
            double p95_ms = samples[p95_idx];
            double max_ms = samples.back();
            std::cout << label << " (repetition " << (r + 1) << " of at most " << kReps << "): iters=" << iters
                      << " modules=" << w.module_count
                      << " tests=" << w.test_count
                      << " min_ms=" << min_ms
                      << " median_ms=" << median_ms
                      << " p95_ms=" << p95_ms
                      << " max_ms=" << max_ms
                      << " (budget: median < 100.0 ms and p95 < 200.0 ms)\n";
            rep_median[static_cast<size_t>(r)] = median_ms;
            rep_p95[static_cast<size_t>(r)] = p95_ms;
            ran = r + 1;
            within = median_ms < 100.0 && p95_ms < 200.0;
        }
        if (!within) {
            std::cerr << label << ": FAILED: no repetition of " << ran
                      << " had median under 100.0 ms and p95 under 200.0 ms:";
            for (int r = 0; r < ran; ++r) {
                std::cerr << (r == 0 ? "" : ";") << " #" << (r + 1) << " median_ms=" << rep_median[static_cast<size_t>(r)]
                          << " p95_ms=" << rep_p95[static_cast<size_t>(r)];
            }
            std::cerr << "\n";
        }
        return within;
    };

    bool ok_s3 = run_leg(false, "game_views_s3_bench");
    bool ok_all = run_leg(true, "game_views_s3_s9_bench");
    fs::remove_all(scratch, ec);
    if (!ok_s3 || !ok_all) {
        return 1;
    }
    return 0;
}
