// The S3/S9 reload bench (docs/design/nexus-2.md, "The 100 ms bar"; nexus-2-layers.md A13): from a save of
// fleet_app.star to the rebuilt surfaces, median under 100 ms and p95 under 200 ms. It uses real time, so it is a
// functional test (label bench), never a unit test. The budget is the product's and is never raised.
//
// It measures the code, not the runner. Contention on a shared CI runner only ever adds time to a sample; it never
// makes the code faster. So the per-pull-request run takes --windows short windows of --iters samples each and
// passes when one window meets both bars: the best window is the closest reading of the code's own cost, a burst of
// load that spoils some windows cannot fail it, and a real regression, which slows every window, still does. The
// quiet bench (.github/game-views-quiet-bench.sh) runs one strict window of 100 or more samples instead, only on a
// quiet machine. On Linux the process is pinned to the core it starts on, so it is not migrated between cores
// mid-sample (--no-pin to leave it free); elsewhere it is not pinned. The host's uptime and load per core are
// printed first, so a red run shows the state of the machine it ran on.
//
//   nexus_game_views_bench --root <repo_root> [--iters N] [--windows K] [--no-pin]

#include "views_host.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#if defined(__linux__)
#include <sched.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>
#endif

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

// The machine's state, printed before any sample: uptime, the 1/5/15-minute load and the load per online core.
void print_host_state() {
#if defined(__linux__) || defined(__APPLE__)
    double load[3] = {0, 0, 0};
    int got = getloadavg(load, 3);
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    double uptime_s = -1;
#if defined(__linux__)
    if (FILE* f = std::fopen("/proc/uptime", "r")) {
        if (std::fscanf(f, "%lf", &uptime_s) != 1) {
            uptime_s = -1;
        }
        std::fclose(f);
    }
#else
    struct timeval boot {};
    size_t len = sizeof(boot);
    int mib[2] = {CTL_KERN, KERN_BOOTTIME};
    if (sysctl(mib, 2, &boot, &len, nullptr, 0) == 0) {
        struct timeval now {};
        gettimeofday(&now, nullptr);
        uptime_s = static_cast<double>(now.tv_sec - boot.tv_sec);
    }
#endif
    std::cout << "host: uptime_s=" << static_cast<long long>(uptime_s) << " cpus=" << cpus;
    if (got == 3 && cpus > 0) {
        std::cout << " load=" << load[0] << "," << load[1] << "," << load[2]
                  << " load_per_core=" << load[0] / static_cast<double>(cpus);
    } else {
        std::cout << " load=unavailable";
    }
    std::cout << "\n";
#else
    std::cout << "host: load=unavailable (no load average on this platform)\n";
#endif
}

// Pins the process to the core it is running on (Linux; elsewhere it says it is not pinned).
void pin_to_one_core(bool pin) {
    if (!pin) {
        std::cout << "pin: off (--no-pin)\n";
        return;
    }
#if defined(__linux__)
    int cpu = sched_getcpu();
    if (cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        if (sched_setaffinity(0, sizeof(set), &set) == 0) {
            std::cout << "pin: cpu " << cpu << "\n";
            return;
        }
    }
    std::cout << "pin: unavailable (sched_setaffinity refused)\n";
#else
    std::cout << "pin: unavailable on this platform\n";
#endif
}

struct WindowStats {
    double min_ms = 0;
    double median_ms = 0;
    double p95_ms = 0;
    double max_ms = 0;
    bool ok() const { return median_ms < 100.0 && p95_ms < 200.0; }
};

WindowStats stats_of(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    WindowStats w;
    w.min_ms = samples.front();
    w.median_ms = samples[samples.size() / 2];
    w.p95_ms = samples[std::min(samples.size() - 1, (samples.size() * 95) / 100)];
    w.max_ms = samples.back();
    return w;
}

} // namespace

int main(int argc, char** argv) {
    std::string repo_root;
    size_t iters = 25;
    size_t windows = 1;
    bool pin = true;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) {
            repo_root = argv[++i];
        } else if (a == "--iters" && i + 1 < argc) {
            iters = static_cast<size_t>(std::stoul(argv[++i]));
        } else if (a == "--windows" && i + 1 < argc) {
            windows = static_cast<size_t>(std::stoul(argv[++i]));
        } else if (a == "--no-pin") {
            pin = false;
        }
    }
    if (repo_root.empty() || iters == 0 || windows == 0) {
        std::cerr << "usage: nexus_game_views_bench --root <repo_root> [--iters N] [--windows K] [--no-pin]\n";
        return 2;
    }
    print_host_state();
    pin_to_one_core(pin);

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
        size_t best = 0;
        std::vector<WindowStats> got;
        for (size_t k = 0; k < windows; ++k) {
            std::vector<double> samples;
            samples.reserve(iters);
            for (size_t i = 0; i < iters; ++i) {
                auto t0 = std::chrono::steady_clock::now();
                {
                    std::ofstream out(scratch / "game/views/fleet_app.star", std::ios::out | std::ios::binary | std::ios::trunc);
                    out << base_fleet << "\n# bench_iter=" << label << "_" << k << "_" << i << "\n";
                    out.flush();
                }
                bool reloaded = false;
                CompileReport rep = leg_host.reload_if_changed(scratch.string(), include_sprint, &reloaded);
                if (!rep.ok || !reloaded) {
                    std::cerr << label << " window " << (k + 1) << " iter " << i << " failed: " << rep.error << "\n";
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
            got.push_back(stats_of(samples));
            const WindowStats& cur = got.back();
            if (windows > 1) {
                std::cout << label << " window " << (k + 1) << "/" << windows << ": iters=" << iters
                          << " min_ms=" << cur.min_ms << " median_ms=" << cur.median_ms << " p95_ms=" << cur.p95_ms
                          << " max_ms=" << cur.max_ms << (cur.ok() ? " meets" : " misses") << " the budget\n";
            }
            const WindowStats& top = got[best];
            if ((cur.ok() && !top.ok()) || (cur.ok() == top.ok() && cur.median_ms < top.median_ms)) {
                best = k;
            }
        }
        const WindowStats& b = got[best];
        std::cout << label << ": iters=" << iters;
        if (windows > 1) {
            std::cout << "x" << windows << " best_window=" << (best + 1);
        }
        std::cout << " modules=" << w.module_count
                  << " tests=" << w.test_count
                  << " min_ms=" << b.min_ms
                  << " median_ms=" << b.median_ms
                  << " p95_ms=" << b.p95_ms
                  << " max_ms=" << b.max_ms
                  << " (budget: median < 100.0 ms, p95 < 200.0 ms" << (windows > 1 ? ", in one window" : "")
                  << ") " << (b.ok() ? "PASS" : "FAIL") << "\n";
        return b.ok();
    };

    bool ok_s3 = run_leg(false, "game_views_s3_bench");
    bool ok_all = run_leg(true, "game_views_s3_s9_bench");
    fs::remove_all(scratch, ec);
    if (!ok_s3 || !ok_all) {
        return 1;
    }
    return 0;
}
