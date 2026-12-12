// The window's error log on Windows (src/platform_win.cpp, appendStderrTo): stderr appended to the file, which another
// program can open and read while the window still holds it. A file in the test's working directory; no time, no
// sockets, nothing outside the test. Failures go to stdout, since the test moves its own stderr.

// platform.h first: it reaches Prax's pr/surface.h, whose members named near and far windows.h defines away.
#include "platform.h"
#include "client_log_cases.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::printf("FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

// The file's bytes, read as another program would while the log is open: shared for reading and writing, as a reader
// must share with a writer that still holds the file. Empty with `opened` false when the open is refused.
std::string readWhileHeld(const char* path, bool& opened) {
    const HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    opened = file != INVALID_HANDLE_VALUE;
    if (!opened) return {};
    std::string bytes;
    char buffer[4096];
    DWORD got = 0;
    while (ReadFile(file, buffer, sizeof buffer, &got, nullptr) && got > 0) bytes.append(buffer, got);
    CloseHandle(file);
    return bytes;
}

} // namespace

int main() {
    const char* path = "error_log_win_test.log";
    DeleteFileA(path);
    {
        // A line there before: the log is appended to, never truncated.
        FILE* before = nullptr;
        CHECK(fopen_s(&before, path, "wb") == 0 && before != nullptr);
        if (before) {
            std::fputs("from before\r\n", before);
            std::fclose(before);
        }
    }

    CHECK(nexus::appendStderrTo(path));
    std::fprintf(stderr, "first line\n");
    std::fprintf(stderr, "second line\n");

    bool opened = false;
    const std::string held = readWhileHeld(path, opened);
    CHECK(opened);   // the bug of 2026-12-01: _wfreopen_s opened it shared with nobody, so this open was refused
    CHECK(held == "from before\r\nfirst line\r\nsecond line\r\n");

    // A file that cannot be made is refused, and stderr is left where it was (still the log).
    CHECK(!nexus::appendStderrTo("no-such-directory\\error.log"));
    std::fprintf(stderr, "after the refusal\n");
    const std::string after = readWhileHeld(path, opened);
    CHECK(opened && after.find("after the refusal\r\n") != std::string::npos);

    CHECK(clientLogCases(path));

    // A reader such as Get-Content -Wait may allow concurrent writing but deny rename. One report while held,
    // then a successful retry as soon as that reader lets go.
    std::filesystem::resize_file(path, nexus::kClientLogBytes);
    const HANDLE reader = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(reader != INVALID_HANDLE_VALUE);
    if (reader != INVALID_HANDLE_VALUE) {
        nexus::ClientLog log;
        log.path = path;
        CHECK(!log.check(true).empty());
        CHECK(log.check(true).empty());
        CloseHandle(reader);
        CHECK(log.check(true).empty());
        CHECK(std::filesystem::file_size(path) == 0);
    }
    if (failures == 0) std::printf("error_log_win: all passed\n");
    return failures == 0 ? 0 : 1;
}
