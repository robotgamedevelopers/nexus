// The deadline of a script on the machine's own clocks (eval_clock_test.cpp holds the rule, on a held clock): the
// thread's CPU time is really what is read on this system. A wait costs nothing, a loop is stopped.
//
// Functional: the host capability waits real time (300 ms), and the loop runs until its CPU time is used. One
// call only: before a second one the wall clock counts, and a busy machine may sleep longer than it was asked to.
#include "starlark.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace {

using namespace nexus::starlark;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg, const std::string& got) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s (%s)\n", msg, got.c_str());
    }
}

constexpr const char* kSource = R"(
def slow_host():
    return host_clock_now()

def spin(n):
    t = 0
    for i in range(n):
        for j in range(n):
            t += 1
    return t
)";

} // namespace

int main() {
    CapabilityHost caps;
    caps.set_custom_dispatcher([](const std::string& cap, const std::string&, std::string& out, bool& handled) {
        if (cap != "host_clock_now") return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        out = "1";
        handled = true;
        return true;
    });
    StarlarkHost host(caps);
    const auto load = host.load_modules({ModuleSource{"deadline.star", kSource}});
    check(load.ok, "the module loads", load.error);

    EvalLimits lim{};
    lim.max_steps = 1'000'000'000'000;
    lim.max_ticks = 1'000'000'000'000;
    lim.max_duration_ms = 200;

    const auto waited = host.call("deadline.star", "slow_host", "[]", lim);
    check(waited.ok && waited.result_json == "1", "300 ms of waiting is not 200 ms of work", waited.error);

    const auto spun = host.call("deadline.star", "spin", "[1000000]", lim);
    check(!spun.ok && spun.error.find("CPU deadline exceeded") != std::string::npos, "a loop is stopped by its CPU time",
          spun.error);
    std::printf("spin: %s\n", spun.error.c_str());

    std::printf("a13_starlark_host_deadline: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
