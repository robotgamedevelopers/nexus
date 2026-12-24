// The deadline of a script is its own CPU time; the wall clock only stops it from starting another host call, much
// later. Every time here is held: the test's clock moves when the test says so, so no case depends on the machine.
#include "starlark.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace nexus::starlark;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg, const std::string& got = {}) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s (%s)\n", msg, got.c_str());
    }
}

// Moves on by a fixed amount at each reading, and by hand. A thread's CPU time never passes the wall clock.
struct HeldClock {
    uint64_t cpu_us = 7'000'000;   // a thread that has already worked: only what is used from here on may count
    uint64_t wall_us = 9'000'000;
    uint64_t cpu_per_read_us = 0;
    uint64_t wall_per_read_us = 0;

    static void read(void* self, uint64_t* cpu, uint64_t* wall) {
        auto* c = static_cast<HeldClock*>(self);
        c->cpu_us += c->cpu_per_read_us;
        c->wall_us += c->wall_per_read_us;
        *cpu = c->cpu_us;
        *wall = c->wall_us;
    }
    void pass(uint64_t cpu_ms, uint64_t wall_ms) {
        cpu_us += cpu_ms * 1000;
        wall_us += wall_ms * 1000;
    }
    void per_read(uint64_t cpu, uint64_t wall) {
        cpu_per_read_us = cpu;
        wall_per_read_us = wall;
    }
};

constexpr const char* kSource = R"(
def work(n):
    t = 0
    for i in range(n):
        t += 1
    return t

def host_calls(n):
    t = 0
    for i in range(n):
        t += host_clock_now()
    return t

def surface():
    t = work(2000)
    return {"t": "text", "v": "ok"}
)";

constexpr const char* kLoadSource = R"(
def _build():
    t = 0
    for i in range(2000):
        t += 1
    return t

TABLE = _build()

def test_table():
    if _build() != 2000:
        fail("bad table")
)";

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

} // namespace

int main() {
    HeldClock clock;
    CapabilityHost caps;
    int calls = 0;
    uint64_t call_cpu_ms = 0;
    uint64_t call_wall_ms = 0;
    caps.set_custom_dispatcher([&](const std::string& cap, const std::string&, std::string& out, bool& handled) {
        if (cap != "host_clock_now") return false;
        ++calls;
        clock.pass(call_cpu_ms, call_wall_ms);
        out = "1";
        handled = true;
        return true;
    });
    // The product's own limits: 500 ms of CPU time.
    StarlarkHost host(caps, EvalLimits{}, NexusA13EvalClock{&clock, &HeldClock::read});
    const auto load = host.load_modules({ModuleSource{"clock.star", kSource}});
    check(load.ok, "the module loads", load.error);

    // A good script on a busy machine: a minute passes at each reading of the clock, 1 us of it the script's own.
    clock.per_read(1, 60'000'000);
    const auto starved = host.call("clock.star", "work", "[2000]");
    check(starved.ok && starved.result_json == "2000", "a script that waits for a CPU is not refused", starved.error);

    // A runaway: every reading finds 10 ms more used, on both clocks.
    clock.per_read(10'000, 10'000);
    const auto runaway = host.call("clock.star", "work", "[90000]");
    check(!runaway.ok && has(runaway.error, "CPU deadline exceeded: the script used 5"),
          "a runaway is stopped by its CPU time", runaway.error);
    check(has(runaway.error, "limit 500 ms") && has(runaway.error, "on the wall clock"),
          "the error gives the limit and both readings", runaway.error);
    check(runaway.stats.steps > 64 * 20 && runaway.stats.steps < 64 * 60, "stopped at 500 ms, not before and not at its end",
          std::to_string(runaway.stats.steps));

    // The same runaway on a machine that gives it a tenth of a CPU stops after the same work, as far as the clocks go.
    clock.per_read(10'000, 100'000);
    const auto slow_runaway = host.call("clock.star", "work", "[90000]");
    check(!slow_runaway.ok && has(slow_runaway.error, "CPU deadline exceeded"), "a runaway on a busy machine is stopped too",
          slow_runaway.error);

    // Loading runs under the same rule, for a module's own statements and for its tests.
    StarlarkHost loader(caps, EvalLimits{}, NexusA13EvalClock{&clock, &HeldClock::read});
    clock.per_read(1, 60'000'000);
    const auto slow_load = loader.load_modules({ModuleSource{"table.star", kLoadSource}});
    check(slow_load.ok && slow_load.test_count == 1, "modules load on a busy machine", slow_load.error);
    clock.per_read(50'000, 50'000);
    const auto bad_load = loader.load_modules({ModuleSource{"table.star", kLoadSource}});
    check(!bad_load.ok && has(bad_load.error, "CPU deadline exceeded"), "a module that runs away does not load", bad_load.error);
    check(loader.live_generation() == slow_load.generation, "and the last good one stays");

    // The window's surfaces, which have an entry of their own.
    std::vector<uint8_t> bytes;
    clock.per_read(1, 60'000'000);
    const auto slow_ui = host.eval_ui("clock.star", "surface", "[]", bytes);
    check(!has(slow_ui.error, "deadline"), "a surface is not refused for a busy machine", slow_ui.error);
    clock.per_read(50'000, 50'000);
    const auto bad_ui = host.eval_ui("clock.star", "surface", "[]", bytes);
    check(!bad_ui.ok && has(bad_ui.error, "CPU deadline exceeded"), "a surface that runs away is stopped", bad_ui.error);
    clock.per_read(0, 0);

    // Host calls that wait (a commit on a slow disk): 19 of 100 ms fit in the 2 s, and are far over 500 ms.
    call_wall_ms = 100;
    calls = 0;
    const auto waits = host.call("clock.star", "host_calls", "[19]");
    check(waits.ok && waits.result_json == "19", "waiting on the host is not the script's time", waits.error);
    // Past 2 s no further one is started.
    calls = 0;
    const auto held = host.call("clock.star", "host_calls", "[100]");
    check(!held.ok && has(held.error, "wall-clock deadline exceeded: 2100 ms on the wall clock, limit 2000 ms"),
          "a script that holds its caller is stopped", held.error);
    check(has(held.error, "used 0 ms of CPU time, limit 500 ms"), "and the error gives both readings", held.error);
    check(calls == 21, "no host call is started after the limit", std::to_string(calls));
    // One long wait whose work is done keeps its answer: the script is not told that a commit failed.
    call_wall_ms = 60'000;
    calls = 0;
    const auto one_long = host.call("clock.star", "host_calls", "[1]");
    check(one_long.ok && one_long.result_json == "1", "an answer that came late is still the answer", one_long.error);

    // A host call that computes uses the script's time (M10): its answer is not handed on, and no further one starts.
    call_wall_ms = 600;
    call_cpu_ms = 600;
    calls = 0;
    const auto heavy = host.call("clock.star", "host_calls", "[2]");
    check(!heavy.ok && has(heavy.error, "CPU deadline exceeded: the script used 600 ms"), "a host call's CPU time counts",
          heavy.error);
    check(calls == 1, "the second host call is never started", std::to_string(calls));

    std::printf("a13_starlark_eval_clock: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
