// A small check harness for core's tests: plain C++, no framework. Each check prints on failure; finish() fails a
// program that ran no check at all, so a test that does nothing cannot pass.
#pragma once

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "platform/platform.h"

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

inline void refused(const nexus::core::platform::Status& s, nexus::core::platform::Code want, const char* expression,
                    const char* file, int line) {
    std::string detail = std::string("got ") + nexus::core::platform::code_name(s.code) + " (" + s.what + "), wanted " +
                         nexus::core::platform::code_name(want);
    report(!s.ok() && s.code == want && !s.what.empty(), expression, file, line, detail);
}

inline int finish(const char* name) {
    if (passes() + failures() == 0) {
        std::fprintf(stderr, "%s: no check ran\n", name);
        return 1;
    }
    std::printf("%s: %d checks, %d failed\n", name, passes() + failures(), failures());
    return failures() == 0 ? 0 : 1;
}

// Isolates a test process into a unique per-process subdirectory of its current working directory,
// restoring the original working directory and removing the scratch directory on scope exit.
class ScopedWorkDir {
public:
    ScopedWorkDir() {
        namespace fs = std::filesystem;
        orig_ = fs::current_path();
#if defined(_WIN32)
        const auto pid = static_cast<unsigned long>(::_getpid());
#else
        const auto pid = static_cast<unsigned long>(::getpid());
#endif
        const auto tick = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        dir_ = orig_ / ("run-" + std::to_string(pid) + "-" + std::to_string(tick));
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::create_directories(dir_);
        fs::current_path(dir_);
    }
    ~ScopedWorkDir() {
        namespace fs = std::filesystem;
        std::error_code ec;
        if (!orig_.empty()) fs::current_path(orig_, ec);
        if (!dir_.empty()) fs::remove_all(dir_, ec);
    }
    ScopedWorkDir(const ScopedWorkDir&) = delete;
    ScopedWorkDir& operator=(const ScopedWorkDir&) = delete;

private:
    std::filesystem::path orig_;
    std::filesystem::path dir_;
};

}  // namespace check

#define CHECK(condition) check::report((condition), #condition, __FILE__, __LINE__)
#define CHECK_OK(status)                                                          \
    do {                                                                          \
        const nexus::core::platform::Status check_status_ = (status);              \
        check::report(check_status_.ok(), #status, __FILE__, __LINE__, check_status_.what); \
    } while (0)
#define CHECK_REFUSED(status, want) check::refused((status), (want), #status, __FILE__, __LINE__)
