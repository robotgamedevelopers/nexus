// Minimal plain C++ check harness for app/guards tests.
#pragma once

#include <cstdio>
#include <string>

namespace guards_check {

inline int& failures() {
    static int n = 0;
    return n;
}
inline int& passes() {
    static int n = 0;
    return n;
}

inline void report(bool ok, const char* expr, const char* file, int line, const std::string& detail = {}) {
    if (ok) {
        ++passes();
        return;
    }
    ++failures();
    std::fprintf(stderr, "%s:%d: FAILED: %s%s%s\n", file, line, expr, detail.empty() ? "" : "\n    ", detail.c_str());
}

inline int finish(const char* name) {
    if (passes() + failures() == 0) {
        std::fprintf(stderr, "%s: no checks ran\n", name);
        return 1;
    }
    std::printf("%s: %d checks, %d failed\n", name, passes() + failures(), failures());
    return failures() == 0 ? 0 : 1;
}

}  // namespace guards_check

#define CHECK(cond) guards_check::report((cond), #cond, __FILE__, __LINE__)
#define CHECK_DETAIL(cond, detail) guards_check::report((cond), #cond, __FILE__, __LINE__, (detail))
