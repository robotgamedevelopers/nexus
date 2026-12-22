// How long the compile of the real scripts/ tree takes: the work engine/script_reload.h moves off the loop.
// Functional (it reads the repository's scripts/ tree, read only); prints one [BENCH] line.
#include "app/starlark/starlark.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

int main() {
    constexpr int kRuns = 5;
    std::vector<std::uint64_t> us;
    std::size_t modules = 0;
    for (int i = 0; i < kRuns; ++i) {
        nexus::starlark::CapabilityHost caps;
        nexus::starlark::StarlarkHost host(caps);
        // A fresh host has no bundle in force, so every run compiles the whole tree.
        auto prepared = host.prepare_game_tree_reload(NEXUS_REPO_ROOT);
        if (prepared.outcome() != nexus::starlark::PreparedReload::Outcome::compiled) {
            std::fprintf(stderr, "engine_script_compile_bench: the real scripts/ tree did not compile: %s\n",
                         prepared.error().c_str());
            return 1;
        }
        us.push_back(prepared.compile_duration_us());
        const auto rep = host.publish_prepared(std::move(prepared));
        if (!rep.ok) {
            std::fprintf(stderr, "engine_script_compile_bench: publishing failed: %s\n", rep.error.c_str());
            return 1;
        }
        modules = rep.module_count;
    }
    std::sort(us.begin(), us.end());
    std::printf("[BENCH] script compile (real scripts/, %zu modules): runs=%d min=%.1f ms median=%.1f ms max=%.1f ms\n",
                modules, kRuns, static_cast<double>(us.front()) / 1000.0, static_cast<double>(us[kRuns / 2]) / 1000.0,
                static_cast<double>(us.back()) / 1000.0);
    return 0;
}
