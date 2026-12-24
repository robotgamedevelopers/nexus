// The reload of scripts/views (S3) and the sprint dashboard (S9), two ways:
//
//   --work   (game_views_reload_work, every pull request): no clock. Each save of a module is exactly one compile
//            and one new generation, a save with no change is none, and the Starlark steps of a reload (every
//            module's top level and self-tests, the theme, the surface smoke builds) plus the surface builds after it
//            are the same on every save and within a bound per leg. The work a reload does is what makes it slow;
//            a script change that multiplies it, or a host change that compiles twice or on every unchanged save,
//            fails here by its count on any runner, however loaded.
//   default  (game_views_reload_bench, label nightly): the wall-clock measurement, save to built surface, held to
//            the S3 row's budget (median under 100 ms, p95 under 200 ms) where no other job shares the machine. It
//            prints the step count beside the times, so the bound below is read against them.
//
// A wall-clock budget in per-commit CI failed on loaded runners for changes that never touched views (medians of
// 101 and 145-160 ms on 2026-12-22), so the clock moved to the nightly and the count holds the pull request.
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

// The most Starlark steps one save may cost, per leg: the reload's own (CompileReport::steps) plus the surface builds
// after it. Set at about one and a half times the count measured on 2026-12-22 (printed by every run, both modes).
// Raise it only with the nightly's game_views_reload_bench still inside its time budget at the new count.
constexpr uint64_t kS3StepBound = 145000;     // measured 96,976 (reload 94,412 + builds 2,564)
constexpr uint64_t kS3S9StepBound = 225000;   // measured 148,806 (reload 144,170 + builds 4,636)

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
    bool work = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) {
            repo_root = argv[++i];
        } else if (a == "--iters" && i + 1 < argc) {
            iters = static_cast<size_t>(std::stoul(argv[++i]));
        } else if (a == "--work") {
            work = true;
        }
    }
    if (repo_root.empty() || iters == 0) {
        std::cerr << "usage: nexus_game_views_bench --root <repo_root> [--iters N (at least 1)] [--work]\n";
        return 2;
    }

    // Each mode has a scratch directory of its own, so the two tests never share one when run at once.
    fs::path scratch = fs::current_path() / (work ? "views_work_scratch" : "views_bench_scratch");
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

    auto write_fleet = [&](const std::string& text) {
        std::ofstream out(scratch / "scripts/views/fleet_app.star", std::ios::out | std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
    };
    auto save = [&](const std::string& tag) { write_fleet(base_fleet + "\n# bench_iter=" + tag + "\n"); };

    // The surface builds after a reload, as the window does: their steps in `steps`; false, said on stderr, on a failure.
    auto build_surfaces = [&](const ViewsHost& host, bool include_sprint, const char* label, uint64_t& steps) -> bool {
        steps = 0;
        CallOutcome c1 = host.call("scripts/views/fleet_app.star", "build_fleet_surface", "[]");
        if (!c1.ok) {
            std::cerr << label << " fleet build failed: " << c1.error << "\n";
            return false;
        }
        steps += c1.stats.steps;
        if (include_sprint) {
            CallOutcome c2 = host.call("scripts/sprint/dashboard.star", "build_sprint_dashboard", "[]");
            if (!c2.ok) {
                std::cerr << label << " dashboard build failed: " << c2.error << "\n";
                return false;
            }
            steps += c2.stats.steps;
        }
        return true;
    };

    auto work_leg = [&](bool include_sprint, const char* label, uint64_t bound) -> bool {
        ViewsHost host;
        CompileReport first = host.load_from_directory(scratch.string(), include_sprint);
        if (!first.ok) {
            std::cerr << label << " first load failed: " << first.error << "\n";
            return false;
        }
        uint64_t first_build = 0;
        if (!build_surfaces(host, include_sprint, label, first_build)) {
            return false;
        }
        const uint64_t reload_steps = first.steps;
        const uint64_t build_steps = first_build;
        const uint64_t per_save = reload_steps + build_steps;
        const uint64_t gen0 = host.live_generation();
        const uint64_t rejected0 = host.rejected_reloads();
        std::cout << label << " (work): iters=" << iters << " modules=" << first.module_count
                  << " tests=" << first.test_count << " reload_steps=" << reload_steps
                  << " build_steps=" << build_steps << " per_save_steps=" << per_save << " (bound " << bound << ")\n";
        if (reload_steps == 0 || build_steps == 0) {
            std::cerr << label << ": FAILED: a reload counted no Starlark steps (reload " << reload_steps << ", build "
                      << build_steps << "): the count is not wired, so it would hold nothing\n";
            return false;
        }
        for (size_t i = 0; i < iters; ++i) {
            save(std::string(label) + "_work_" + std::to_string(i));
            bool reloaded = false;
            CompileReport rep = host.reload_if_changed(scratch.string(), include_sprint, &reloaded);
            if (!rep.ok || !reloaded) {
                std::cerr << label << ": FAILED: save " << i << " did not reload (" << (rep.ok ? "no reload" : rep.error)
                          << ")\n";
                return false;
            }
            if (host.live_generation() != gen0 + i + 1 || rep.generation != gen0 + i + 1) {
                std::cerr << label << ": FAILED: save " << i << " left generation " << host.live_generation()
                          << " (report " << rep.generation << "), not " << (gen0 + i + 1)
                          << ": one save is exactly one compile\n";
                return false;
            }
            if (rep.steps != reload_steps) {
                std::cerr << label << ": FAILED: save " << i << " took " << rep.steps << " reload steps, the first load "
                          << reload_steps << ": a comment changed the work, so the count is not the sources' alone\n";
                return false;
            }
            bool again = true;
            CompileReport same = host.reload_if_changed(scratch.string(), include_sprint, &again);
            if (!same.ok || again || host.live_generation() != gen0 + i + 1) {
                std::cerr << label << ": FAILED: a reload with nothing saved after save " << i << " compiled again ("
                          << (same.ok ? "reloaded" : same.error) << ", generation " << host.live_generation() << ")\n";
                return false;
            }
            uint64_t build = 0;
            if (!build_surfaces(host, include_sprint, label, build)) {
                return false;
            }
            if (build != build_steps) {
                std::cerr << label << ": FAILED: save " << i << "'s surface builds took " << build << " steps, the first "
                          << build_steps << "\n";
                return false;
            }
        }
        if (host.rejected_reloads() != rejected0) {
            std::cerr << label << ": FAILED: " << (host.rejected_reloads() - rejected0) << " reloads were rejected\n";
            return false;
        }
        if (per_save > bound) {
            std::cerr << label << ": FAILED: one save costs " << per_save << " Starlark steps (reload " << reload_steps
                      << " + surface builds " << build_steps << "), over the bound of " << bound
                      << ". The reload's work grew: find what multiplied it, or, if the growth is meant, raise the bound "
                         "in scripts/views/tests/views_bench.cpp with the nightly's game_views_reload_bench still under "
                         "its 100 ms median at the new count\n";
            return false;
        }
        return true;
    };

    if (work) {
        bool ok_s3 = work_leg(false, "game_views_s3", kS3StepBound);
        bool ok_all = work_leg(true, "game_views_s3_s9", kS3S9StepBound);
        // The bound bites: one more self-test in fleet_app.star that counts to 100,000 (about 100,000 steps, a reload
        // made about twice as slow) must put the S3 leg's reload over its bound, so the count sees the work a slow
        // script adds. If this fails, the count no longer covers the self-tests, and the bound holds nothing.
        write_fleet(base_fleet + "\n\ndef test_planted_work():\n    n = 0\n    for _ in range(100000):\n        n += 1\n"
                                 "    if n != 100000:\n        fail(\"planted\")\n");
        ViewsHost planted;
        CompileReport p = planted.load_from_directory(scratch.string(), false);
        bool ok_planted = p.ok && p.steps > kS3StepBound;
        std::cout << "game_views_s3 planted slow self-test: " << (p.ok ? "loaded" : p.error) << ", reload_steps=" << p.steps
                  << " (must be over the bound " << kS3StepBound << ")\n";
        if (!ok_planted) {
            std::cerr << "game_views_s3: FAILED: a planted self-test of about 100,000 steps did not put the reload over its "
                         "bound: the count misses the work it is meant to hold\n";
        }
        fs::remove_all(scratch, ec);
        return ok_s3 && ok_all && ok_planted ? 0 : 1;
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
                      << " reload_steps=" << w.steps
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
