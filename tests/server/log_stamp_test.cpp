// Unit tests of server.log's times (src/server/log_stamp.h): the stamp's form, east and west of UTC and at UTC; one
// stamp per line, at its first byte, however its bytes come; a line still open is written as it is. Pure: the time is
// an argument; no clock, no files, no processes (the stamper's fork is nexus-server's, run by the functional tests that
// read server.log).
#include <cstdio>
#include <string>

#include "server/log_stamp.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::tm at(int year, int month, int day, int hour, int minute, int second) {
    std::tm t{};
    t.tm_year = year - 1900;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = minute;
    t.tm_sec = second;
    return t;
}

} // namespace

int main() {
    using nexus::server::LogStamper;
    using nexus::server::logStamp;
    CHECK(logStamp(at(2026, 11, 30, 23, 12, 5), 123, -5 * 3600) == "2026-11-30T23:12:05.123-05:00 ");
    CHECK(logStamp(at(2026, 1, 2, 3, 4, 5), 7, 0) == "2026-01-02T03:04:05.007+00:00 ");
    CHECK(logStamp(at(2026, 7, 1, 0, 0, 0), 999, 5 * 3600 + 30 * 60) == "2026-07-01T00:00:00.999+05:30 ");
    CHECK(logStamp(at(2026, 7, 1, 0, 0, 0), 0, -(9 * 3600 + 30 * 60)) == "2026-07-01T00:00:00.000-09:30 ");

    // Whole lines, one stamp each.
    {
        LogStamper s;
        CHECK(s.feed("nexus-server: serving on x\nsession 3: driver started\n", "T ") ==
              "T nexus-server: serving on x\nT session 3: driver started\n");
    }
    // A line in pieces is stamped once, with the time of its first piece; the next line takes the time it began.
    {
        LogStamper s;
        CHECK(s.feed("session 3: dri", "A ") == "A session 3: dri");
        CHECK(s.feed("ver exited\nnexus-mcp: ", "B ") == "ver exited\nB nexus-mcp: ");
        CHECK(s.feed("ok\n", "C ") == "ok\n");
        CHECK(s.feed("", "D ").empty());
        CHECK(s.feed("\n", "E ") == "E \n");
    }
    // Nothing is lost or added but the stamps.
    {
        LogStamper s;
        const std::string bytes = "a\n\nb\xc3\xa9\n";
        CHECK(s.feed(bytes, "") == bytes);
    }
    if (failures != 0) {
        std::fprintf(stderr, "log_stamp_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("log_stamp_test: ok\n");
    return 0;
}
