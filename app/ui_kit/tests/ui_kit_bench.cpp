#include "ui_test_harness.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#include <time.h>
#endif

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define NEXUS_BENCH_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define NEXUS_BENCH_SANITIZER 1
#else
#define NEXUS_BENCH_SANITIZER 0
#endif
#else
#define NEXUS_BENCH_SANITIZER 0
#endif

namespace {

bool g_count_cpp_allocs = false;
uint64_t g_cpp_alloc_count = 0;

} // namespace

#if !NEXUS_BENCH_SANITIZER
void* operator new(std::size_t sz) {
    if (g_count_cpp_allocs) {
        ++g_cpp_alloc_count;
    }
    void* p = std::malloc(sz == 0 ? 1 : sz);
    if (!p) {
        throw std::bad_alloc();
    }
    return p;
}

void operator delete(void* p) noexcept {
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}

void* operator new[](std::size_t sz) {
    return ::operator new(sz);
}

void operator delete[](void* p) noexcept {
    ::operator delete(p);
}

void operator delete[](void* p, std::size_t) noexcept {
    ::operator delete(p);
}
#endif

namespace {

// What the machine was doing while the bench timed itself, printed beside the wall-clock figures so a reader can tell
// the pipeline's cost from time its threads spent not running. Each evaluation hands its Starlark work to the eval
// worker thread (app/starlark/rust/src/lib.rs, run_on_eval_stack) and waits on a condition variable, so every run
// includes two thread wake-ups, and a loaded machine delays them. On a bench slot pinned to one CPU (hetzner-3,
// 2026-12-22) the 1,000-run p99 was 0.93 ms against a 0.895 ms median; unpinned on the same slot, 1.0 to 1.7 ms; on
// loaded CI runners the same build read p99 6.0 to 7.3 ms against 3.0 to 3.5 ms medians. The budget is held on
// wall-clock time either way; this only reports.
struct MachineLoad {
#if defined(_WIN32)
    ULARGE_INTEGER idle{}, kernel{}, user{};
#else
    long involuntary_switches = 0;
#endif
};

MachineLoad read_machine_load() {
    MachineLoad m;
#if defined(_WIN32)
    FILETIME idle, kernel, user;
    if (GetSystemTimes(&idle, &kernel, &user)) {
        m.idle.LowPart = idle.dwLowDateTime; m.idle.HighPart = idle.dwHighDateTime;
        m.kernel.LowPart = kernel.dwLowDateTime; m.kernel.HighPart = kernel.dwHighDateTime;
        m.user.LowPart = user.dwLowDateTime; m.user.HighPart = user.dwHighDateTime;
    }
#else
    struct rusage ru {};
    if (getrusage(RUSAGE_SELF, &ru) == 0) m.involuntary_switches = ru.ru_nivcsw;
#endif
    return m;
}

// The process's CPU time in milliseconds (every thread, the eval worker's included: the caller only waits), or a
// negative number where the platform has no fine-grained clock for it (Windows: GetProcessTimes counts in scheduler
// ticks of about 15.6 ms, coarser than one evaluation).
double process_cpu_ms() {
#if defined(_WIN32)
    return -1.0;
#else
    struct timespec ts {};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0) return -1.0;
    return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) / 1.0e6;
#endif
}

void print_machine_load(const MachineLoad& before, const MachineLoad& after, std::vector<double>& cpu_ms) {
    const unsigned cpus = std::thread::hardware_concurrency();
#if defined(_WIN32)
    (void)cpu_ms;
    const double idle = static_cast<double>(after.idle.QuadPart - before.idle.QuadPart);
    // GetSystemTimes' kernel time includes idle time.
    const double total = static_cast<double>((after.kernel.QuadPart - before.kernel.QuadPart) +
                                             (after.user.QuadPart - before.user.QuadPart));
    const double busy_pct = total > 0.0 ? 100.0 * (1.0 - idle / total) : -1.0;
    std::printf("[LOAD] cpus=%u system_busy_during_runs=%.1f%% cpu_per_run=unavailable on Windows\n", cpus,
                busy_pct);
#else
    double load1 = -1.0;
    double loads[1];
    if (getloadavg(loads, 1) == 1) load1 = loads[0];
    double cpu_median = -1.0, cpu_p99 = -1.0;
    if (!cpu_ms.empty() && cpu_ms.front() >= 0.0) {
        std::sort(cpu_ms.begin(), cpu_ms.end());
        cpu_median = cpu_ms[cpu_ms.size() / 2u];
        cpu_p99 = cpu_ms[(cpu_ms.size() * 99u) / 100u];
    }
    std::printf("[LOAD] cpus=%u loadavg_1m=%.2f involuntary_switches_during_runs=%ld cpu_median=%.3f ms "
                "cpu_p99=%.3f ms\n",
                cpus, load1, after.involuntary_switches - before.involuntary_switches, cpu_median, cpu_p99);
#endif
}

using namespace nexus::ui_kit;
using namespace nexus::starlark;

std::vector<ModuleSource> load_prelude() {
    std::vector<ModuleSource> mods;
    for (const char* name : {"pins.star", "schema.star", "testing.star", "trace.star", "prelude.star", "ui.star"}) {
        std::string path = std::string(NEXUS_UI_KIT_PRELUDE_DIR) + "/" + name;
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs.is_open()) {
            std::fprintf(stderr, "failed to open prelude %s\n", path.c_str());
            std::abort();
        }
        std::string src((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        mods.push_back(ModuleSource{name, std::move(src)});
    }
    return mods;
}

} // namespace

int main() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);

    // 1,000-node Sprint dashboard surface evaluated via Starlark -> NXUI binary -> decode -> reconcile.
    const std::string bench_mod = R"(
load("ui.star", "ui")

def sprint_dashboard(ctx):
    cards = []
    # 170 cards * 6 nodes each (card + row + cursor_pip + badge + text + meter) = 1020 nodes + chrome > 1,000 nodes
    for i in range(170):
        idx_s = str(i)
        cards.append(
            ui.card(
                title = "Card " + idx_s,
                key = "card." + idx_s,
                children = [
                    ui.row([
                        ui.cursor_pip(state = "pulse", label = "Emma"),
                        ui.badge("Ready", tone = "good"),
                        ui.text("Stream " + idx_s),
                        ui.meter(value = 80.0, max_value = 100.0),
                    ]),
                ],
            )
        )
    return ui.surface(
        id = "sprint.bench",
        title = "Sprint 1000-Node Dashboard",
        watches = ["sprint/cards/"],
        local_defaults = {"filter.q": ""},
        root = ui.column([
            ui.toolbar([
                ui.search_input(key = "filter.q"),
                ui.knight_rider(active = 4, lamps = 8),
                ui.button("Land", action = ui.set_local("landed", True)),
            ]),
            ui.scroll(cards, key = "cards.scroll", row_height = 32.0, virtualized = True),
            ui.composer(placeholder = "Next command...", key = "comp.main"),
        ]),
    )
)";

    auto mods = load_prelude();
    mods.push_back(ModuleSource{"bench.star", bench_mod});
    const auto reload = host.load_modules(mods);
    if (!reload.ok) {
        std::fprintf(stderr, "reload failed: %s\n", reload.error.c_str());
        return 1;
    }

    UiPanelRuntime panel("bench", "bench.star", "sprint_dashboard");
    panel.reserve_steady_state(
        512u * 1024u,
        2048u,
        8192u,
        2048u,
        4096u,
        256u * 1024u);

    const LockedUiPolicy policy{};
    const std::string ctx_json = "{\"viewport\":{\"width\":1440,\"height\":900}}";

    // Warmup 10 passes so Rust thread-local buffer, C++ arena, and keyed map stabilize.
    for (int i = 0; i < 10; ++i) {
        const PanelEvalOutcome ev = panel.evaluate(host, ctx_json, policy, 900.0f);
        if (!ev.ok) {
            std::fprintf(stderr, "warmup eval failed: %s\n", ev.error.c_str());
            return 1;
        }
    }

    if (panel.last_good().nodes().size() < 1000u) {
        std::fprintf(stderr, "expected ~1000 nodes, got %zu\n", panel.last_good().nodes().size());
        return 1;
    }

    const ArenaCapacitySnapshot snap_before = panel.staging_capacity();
    const size_t bytes_cap_before = panel.staging_bytes_capacity();
    const size_t rendered_cap_before = panel.reconciler().rendered_capacity();

    // 1,000 evaluations, so p99 is a 99th percentile: of 50, index (50 * 99) / 100 = 49 was the slowest single run,
    // which one lost time slice on a shared runner decides (Windows msvc, 2026-12-22: median 4.416 ms, slowest
    // 8.440 ms). The budget is unchanged: median and p99 under 5.0 ms.
    constexpr int kIters = 1000;
    std::vector<double> durations_ms;
    durations_ms.reserve(kIters);
    std::vector<double> cpu_ms;
    cpu_ms.reserve(kIters);

    const MachineLoad load_before = read_machine_load();
    g_cpp_alloc_count = 0;
    g_count_cpp_allocs = true;

    for (int i = 0; i < kIters; ++i) {
        const double c0 = process_cpu_ms();
        const auto t0 = std::chrono::steady_clock::now();
        const PanelEvalOutcome ev = panel.evaluate(host, ctx_json, policy, 900.0f);
        const auto t1 = std::chrono::steady_clock::now();
        const double c1 = process_cpu_ms();
        cpu_ms.push_back(c0 >= 0.0 && c1 >= 0.0 ? c1 - c0 : -1.0);
        if (!ev.ok) {
            g_count_cpp_allocs = false;
            std::fprintf(stderr, "bench eval failed: %s\n", ev.error.c_str());
            return 1;
        }
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        durations_ms.push_back(ms);
    }

    g_count_cpp_allocs = false;
    const MachineLoad load_after = read_machine_load();

    const ArenaCapacitySnapshot snap_after = panel.staging_capacity();
    if (snap_before != snap_after ||
        bytes_cap_before != panel.staging_bytes_capacity() ||
        rendered_cap_before != panel.reconciler().rendered_capacity()) {
        std::fprintf(stderr, "FAIL: arena/reconciler capacities grew in steady state\n");
        return 1;
    }

#if !NEXUS_BENCH_SANITIZER
    if (g_cpp_alloc_count != 0) {
        std::fprintf(stderr, "FAIL: expected 0 steady-state C++ heap allocs, saw %llu\n",
                     static_cast<unsigned long long>(g_cpp_alloc_count));
        return 1;
    }
#endif

    std::sort(durations_ms.begin(), durations_ms.end());
    const double median_ms = durations_ms[durations_ms.size() / 2u];
    const double p99_ms = durations_ms[(durations_ms.size() * 99u) / 100u];
    const double max_ms = durations_ms.back();
    double sum_ms = 0.0;
    for (double d : durations_ms) sum_ms += d;
    const double avg_ms = sum_ms / static_cast<double>(durations_ms.size());

    std::printf(
        "[BENCH] nodes=%zu runs=%zu median=%.3f ms avg=%.3f ms p99=%.3f ms max=%.3f ms steady_state_cpp_allocs=%llu\n",
        panel.last_good().nodes().size(),
        durations_ms.size(),
        median_ms,
        avg_ms,
        p99_ms,
        max_ms,
        static_cast<unsigned long long>(g_cpp_alloc_count));
    print_machine_load(load_before, load_after, cpu_ms);
    std::fflush(stdout);

#if !NEXUS_BENCH_SANITIZER
    if (median_ms >= 5.0 || p99_ms >= 5.0) {
        std::fprintf(stderr, "FAIL: 1,000-widget pipeline exceeded 5.0 ms budget (median=%.3f p99=%.3f)\n",
                     median_ms, p99_ms);
        return 1;
    }
#endif

    return 0;
}
