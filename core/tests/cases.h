// A test program whose cases can be run apart, so that ctest runs a long one's parts side by side
// (core/cmake/test_parts.cmake).
//
//   <program>                      every case, in order
//   <program> <case> [<case> ...]  those
//   <program> --parts <case> ...   runs nothing: fails unless the names are every case, each once
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace cases {

struct Case {
    const char* name;
    void (*run)();
};

// 0, or the program's exit status when it was asked for a case it does not have.
inline int run(int argc, char** argv, const std::vector<Case>& all) {
    std::vector<std::string> asked(argv + 1, argv + argc);
    const auto known = [&](const std::string& name) {
        return std::find_if(all.begin(), all.end(), [&](const Case& c) { return name == c.name; });
    };
    if (!asked.empty() && asked.front() == "--parts") {
        asked.erase(asked.begin());
        int wrong = 0;
        for (const Case& c : all) {
            const auto n = std::count(asked.begin(), asked.end(), c.name);
            if (n == 1) continue;
            std::fprintf(stderr, "the case %s is in %d parts, not in one\n", c.name, static_cast<int>(n));
            ++wrong;
        }
        for (const auto& name : asked) {
            if (known(name) != all.end()) continue;
            std::fprintf(stderr, "a part names %s, which is no case\n", name.c_str());
            ++wrong;
        }
        std::printf("%d cases in parts, %d wrong\n", static_cast<int>(all.size()), wrong);
        std::exit(wrong == 0 ? 0 : 1);
    }
    std::vector<Case> chosen;
    for (const auto& name : asked) {
        const auto found = known(name);
        if (found == all.end()) {
            std::fprintf(stderr, "no case %s\n", name.c_str());
            return 2;
        }
        chosen.push_back(*found);
    }
    for (const Case& c : asked.empty() ? all : chosen) {
        const auto begun = std::chrono::steady_clock::now();
        c.run();
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begun);
        std::printf("case %s: %lld ms\n", c.name, static_cast<long long>(took.count()));
        std::fflush(stdout);
    }
    return 0;
}

}  // namespace cases
