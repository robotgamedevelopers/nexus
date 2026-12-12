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

    // Concurrent CTest invocations can share a working directory. Claim a fresh
    // directory atomically and only clean up the one this process created.
    fs::path scratch;
    for (size_t slot = 0;; ++slot) {
        scratch = fs::current_path() / ("views_bench_scratch_" + std::to_string(slot));
        std::error_code ec;
        if (fs::create_directory(scratch, ec)) {
            break;
        }
        if (ec) {
            std::cerr << "cannot create " << scratch << ": " << ec.message() << "\n";
            return 1;
        }
    }
    struct DirCleanup {
        const fs::path& path;
        ~DirCleanup() { std::error_code ec; fs::remove_all(path, ec); }
    } cleanup{scratch};

    auto rels = ViewsHost::default_module_paths(true);
    for (const auto& rel : rels) {
        if (!copy_star_file(fs::path(repo_root) / rel, scratch / rel)) {
            std::cerr << "failed copying " << rel << "\n";
            return 1;
        }
    }

    std::string base_fleet;
    {
        std::ifstream in(scratch / "game/views/fleet_app.star", std::ios::in | std::ios::binary);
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
        std::vector<double> samples;
        samples.reserve(iters);
        for (size_t i = 0; i < iters; ++i) {
            auto t0 = std::chrono::steady_clock::now();
            {
                std::ofstream out(scratch / "game/views/fleet_app.star", std::ios::out | std::ios::binary | std::ios::trunc);
                out << base_fleet << "\n# bench_iter=" << label << "_" << i << "\n";
                out.flush();
            }
            bool reloaded = false;
            CompileReport rep = leg_host.reload_if_changed(scratch.string(), include_sprint, &reloaded);
            if (!rep.ok || !reloaded) {
                std::cerr << label << " iter " << i << " failed: " << rep.error << "\n";
                return false;
            }
            CallOutcome c1 = leg_host.call("game/views/fleet_app.star", "build_fleet_surface", "[]");
            if (!c1.ok) {
                std::cerr << label << " fleet build failed: " << c1.error << "\n";
                return false;
            }
            if (include_sprint) {
                CallOutcome c2 = leg_host.call("game/sprint/dashboard.star", "build_sprint_dashboard", "[]");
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
        std::cout << label << ": iters=" << iters
                  << " modules=" << w.module_count
                  << " tests=" << w.test_count
                  << " min_ms=" << min_ms
                  << " median_ms=" << median_ms
                  << " p95_ms=" << p95_ms
                  << " max_ms=" << max_ms
                  << " (median budget < 100.0 ms)\n";
        return median_ms < 100.0 && p95_ms < 200.0;
    };

    bool ok_s3 = run_leg(false, "game_views_s3_bench");
    bool ok_all = run_leg(true, "game_views_s3_s9_bench");
    if (!ok_s3 || !ok_all) {
        return 1;
    }
    return 0;
}
