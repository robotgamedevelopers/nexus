// The outbound tests' checks: each CHECK counts; a failed one prints its line and the run ends non-zero.
#pragma once

#include <cstdio>
#include <string>

namespace check {

inline int& failures() {
    static int n = 0;
    return n;
}
inline int& passes() {
    static int n = 0;
    return n;
}

inline void report(bool ok, const char* expression, const char* file, int line, const std::string& detail = {}) {
    if (ok) {
        ++passes();
        return;
    }
    ++failures();
    std::fprintf(stderr, "%s:%d: FAILED: %s%s%s\n", file, line, expression, detail.empty() ? "" : "\n    ",
                 detail.c_str());
}

inline int finish(const char* name) {
    if (passes() + failures() == 0) {
        std::fprintf(stderr, "%s: no check ran\n", name);
        return 1;
    }
    std::printf("%s: %d checks, %d failed\n", name, passes() + failures(), failures());
    return failures() == 0 ? 0 : 1;
}

}  // namespace check

#define CHECK(expr) check::report((expr), #expr, __FILE__, __LINE__)
#define CHECK_MSG(expr, detail) check::report((expr), #expr, __FILE__, __LINE__, (detail))
