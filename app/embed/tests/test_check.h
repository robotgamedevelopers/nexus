#pragma once

#include <cstdio>

inline int g_test_failed = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_test_failed;                                                              \
        }                                                                                 \
    } while (0)

inline int test_check_report(const char* name) {
    if (g_test_failed) {
        std::fprintf(stderr, "%s: %d check(s) failed\n", name, g_test_failed);
        return 1;
    }
    std::printf("%s: ok\n", name);
    return 0;
}
