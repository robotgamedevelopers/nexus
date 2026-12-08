#pragma once

#include <cstdio>
#include <string>

#include "nexus/vault/types.h"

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
    std::fprintf(stderr, "%s:%d: FAILED: %s%s%s\n", file, line, expression, detail.empty() ? "" : "\n    ", detail.c_str());
}

inline void refused(const nexus::app::vault::Status& s, nexus::app::vault::ErrorCode want,
                    const char* expression, const char* file, int line) {
    std::string detail = std::string("got ") + nexus::app::vault::error_name(s.code) + " (" + s.format() +
                         "), wanted " + nexus::app::vault::error_name(want);
    report(!s.ok() && s.code == want && !s.message.empty(), expression, file, line, detail);
}

inline int finish(const char* name) {
    if (passes() + failures() == 0) {
        std::fprintf(stderr, "%s: no check ran\n", name);
        return 1;
    }
    std::printf("%s: %d checks, %d failed\n", name, passes() + failures(), failures());
    return failures() == 0 ? 0 : 1;
}

} // namespace check

#define CHECK(expr) check::report((expr), #expr, __FILE__, __LINE__)
#define CHECK_OK(status)                                                                                   \
    do {                                                                                                   \
        const nexus::app::vault::Status _s = (status);                                                     \
        check::report(_s.ok(), #status, __FILE__, __LINE__, _s.ok() ? std::string() : _s.format());        \
    } while (0)
#define CHECK_REFUSED(status, want) check::refused((status), (want), #status, __FILE__, __LINE__)
