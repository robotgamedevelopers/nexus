// Game M10 (re-read 2026-12-22): a Starlark call's wall-clock deadline also bounds the host calls it makes.
// The deadline was checked only on every 64th step, so a script that waited on the host went on past its
// deadline and kept starting host calls until its next 64th step or its end. Now a host call that returns after
// the deadline fails the call, and no further host call starts.
//
// Functional: the host capability here waits real time (bounded: 120 ms, against a 20 ms deadline), because the
// evaluator's deadline is a wall clock with no seam for a test clock.
#include "starlark.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace {

using namespace nexus::starlark;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg);
    }
}

constexpr const char* kSource = R"(
def slow_host_once():
    t = host_clock_now()
    return t

def slow_host_twice():
    a = host_clock_now()
    b = host_clock_now()
    return a + b
)";

} // namespace

int main() {
    CapabilityHost caps;
    std::atomic<int> calls{0};
    caps.set_custom_dispatcher([&](const std::string& cap, const std::string&, std::string& out, bool& handled) {
        if (cap != "host_clock_now") return false;
        ++calls;
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        out = "1796000000000";
        handled = true;
        return true;
    });
    StarlarkHost host(caps);
    const auto load = host.load_modules({ModuleSource{"deadline.star", kSource}});
    check(load.ok, "the module loads");
    if (!load.ok) std::fprintf(stderr, "load error: %s\n", load.error.c_str());

    EvalLimits lim{};
    lim.max_steps = 100000;
    lim.max_duration_ms = 20;

    // A host call that returns after the deadline fails the call; its answer is not handed on.
    calls = 0;
    const auto once = host.call("deadline.star", "slow_host_once", "[]", lim);
    check(!once.ok, "a host call that outlasts the deadline fails the call");
    check(once.error.find("deadline exceeded") != std::string::npos, "the error names the deadline");
    check(calls.load() == 1, "the host was called once");

    // After the deadline has passed, no further host call starts.
    calls = 0;
    const auto twice = host.call("deadline.star", "slow_host_twice", "[]", lim);
    check(!twice.ok, "a script waiting on the host twice fails at the deadline");
    check(calls.load() == 1, "the second host call is never started");

    // Within the deadline the same call answers as before.
    EvalLimits roomy = lim;
    roomy.max_duration_ms = 5000;
    calls = 0;
    const auto in_time = host.call("deadline.star", "slow_host_once", "[]", roomy);
    check(in_time.ok && in_time.result_json == "1796000000000", "within the deadline the host's answer is returned");

    std::printf("app_starlark_host_deadline_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
